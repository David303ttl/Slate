/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SOUND_PANEL_H
#define SLATE_SOUND_PANEL_H

#include "wavetable_control_values.h"
#include "wavetable_storage.h"
#include "wave_bank_work.h"
#include "config_settings.h"
#include "panel_controls.h"
#include "parameters.h"
#include "preset_operation.h"
#include "status.h"
#include "sequencer_runtime.h"
#include "preset_codec.h"
#include "storage_status.h"

namespace slate {
class PresetMorph;
class ProgramRandomizer;
struct SynthesisRuntime;
enum class PanelAction : uint8_t { none, redraw, panic, maintenance, usb_audio_apply, reset_audio_load_peak };
struct PanelEditObserver {
    void* context{};
    void (*notify)(void*){};
    void operator()() const { if (notify != nullptr) notify(context); }
};

struct PanelUsbAudioStatus {
    bool enabled{};
    bool reconnecting{};
    bool failed{};
};

struct PanelConfig {
    void* context{};
    ConfigSettings settings{};
    bool write_busy{};
    PanelUsbAudioStatus usb_audio{};
    FatStatus (*pattern_action)(void*, const PatternPanelRequest&, uint32_t){};
    bool (*pattern_status)(void*, preset::Kind, uint8_t, uint8_t, PatternPanelStatus&){};
    uint8_t project{};
    preset::CatalogAddress programs[direct_midi_timbre_count]{preset::initial_program_address,
                                                              preset::initial_program_address};
    BankPanelStatus banks{};
    FatStatus (*load_banks)(void*, uint8_t timbre, uint32_t parameter, slate_parameter_value, int8_t direction){};
    void (*cancel_banks)(void*){};
    PresetOperation* operation{};
    PresetMorph* morph{};
    bool defer_edits{};
    bool config_dirty{};
    ProgramRandomizer* randomizer{};
    bool preset_job_active{};
};

enum class RenderPreparation : uint8_t { none, filled, checked };

struct SequencePageFilter {
    bool active{};
    bool euclidean{};
    bool linear_authoring{};
    bool acid{};
    bool operator==(const SequencePageFilter& other) const {
        return active == other.active && euclidean == other.euclidean &&
               linear_authoring == other.linear_authoring && acid == other.acid;
    }
};

class SoundPanel {
public:
    explicit SoundPanel(bool diagnostics = false) : view_(diagnostics ? View::status : View::editor) {}
    PanelAction accept(const slate_panel_event& event, SynthesisRuntime& synthesis, PanelEditObserver edit = {},
                       PanelConfig config = {});
    void cancel_menu(PresetOperation* operation = nullptr);
    bool edit_pending() const { return pending_edit_.parameter < SLATE_PARAMETER_COUNT; }
    void apply_pending_edit(SynthesisRuntime& synthesis, PanelConfig config);
    bool show_status() const { return view_ == View::status; }
    bool show_usb_audio() const { return view_ == View::usb_audio; }
    bool usb_audio_choice() const { return usb_audio_choice_; }
    bool show_performance() const;
    static constexpr uint8_t shown_banks_maximum = wavetable_oscillator_count;
    uint8_t shown_banks(const SynthesisRuntime& synthesis, PanelConfig config,
                        uint8_t (&numbers)[shown_banks_maximum]) const;
    bool browsing_presets() const { return view_ == View::preset || view_ == View::program_name; }
    preset::Kind preset_kind() const { return preset_kind_; }
    uint8_t preset_timbre() const { return timbre_; }
    preset::CatalogAddress highlighted() const { return selection_; }
    uint32_t preset_session() const { return browsing_presets() ? preset_session_ : 0; }
    bool preset_load_available() const { return slot_status_ == FatStatus::located || slot_status_ == FatStatus::loaded; }
    bool auditioning(const PresetOperation* operation) const {
        return browsing_presets() && operation != nullptr && operation->audition_mode();
    }
    bool requesting_preset_load(const PresetOperation& operation) const {
        return browsing_presets() && operation.preset_mode() == PresetMode::load &&
            (preset_request_ == PresetRequest::submit || preset_request_ == PresetRequest::confirmed);
    }
    PanelBrowserState browser_state() const {
        return {selection_, preset_kind_, preset_request_, preset_session(), timbre_,
                browsing_presets(), preset_load_available(), confirming(), program_known(),
                morph_b_browser_, program_name_, filter_,
                preset_kind_ == preset::Kind::program && view_ == View::preset && !bank_name_known_};
    }
    bool program_known() const { return program_engine_ != EngineId::unbound; }
    const preset::ProgramName& program_name() const { return program_name_; }
    void edit_program_name(PresetOperation& operation, const preset::ProgramName& working_name);
    void keep_program(PresetOperation& operation);
    PresetRequest preset_request() const { return preset_request_; }
    void begin_preset_request() { preset_request_ = PresetRequest::none; }
    void refresh_preset(PresetOperation* operation = nullptr);
    void report_bank_name(const preset::ProgramName* name);
    void report_preset(FatStatus status, const preset::Candidate* candidate = nullptr,
                       PresetOperation* operation = nullptr);
    void report_program_change(FatStatus status, preset::Kind kind, uint16_t slot, uint8_t mask, uint8_t bank = 0);
    void render_program_change(ApplicationStatus& display, const SynthesisRuntime& synthesis) const;
    bool clear_program_result();
    FatStatus program_change_status() const { return program_change_.status; }
    bool confirming() const {
        return view_ == View::confirm_maintenance || discard_owner_ != SequencerRuntime::no_capture_owner ||
               program_change_.confirming;
    }
    uint64_t control_generation(const SynthesisRuntime& synthesis) const;
    void render(ApplicationStatus& display, const SynthesisRuntime& synthesis, PanelConfig config = {}) const;
    RenderPreparation prepare_render(const SynthesisRuntime& synthesis, PanelConfig config = {}) const;
    void discard_phrase_draft(PresetOperation* operation = nullptr) {
        if (operation != nullptr) operation->clear_phrase_draft_dirty();
        discard_owner_ = SequencerRuntime::no_capture_owner;
    }

private:
    enum class View : uint8_t { editor, tools, confirm_maintenance, status, midi, loop, preset, program_name, usb_audio,
                                setup };
    enum class Tool : uint8_t { panic, recovery, status, program, projects, loop, setup, count };
    enum class SetupSection : uint8_t { general, usb_audio, midi, save, count };
    struct NumericDisplayCache {
        uint32_t parameter_index{SLATE_PARAMETER_COUNT};
        float native_value{};
        char text[SLATE_DISPLAY_COLUMNS + 1]{};
    };
    struct PendingEdit {
        uint32_t parameter{SLATE_PARAMETER_COUNT};
        slate_parameter_value value{};
        int8_t direction{};
        UtilityFilterPrepared utility{};
    };
    PendingEdit pending_edit_{};
    struct PagePosition {
        uint16_t page{SLATE_PARAMETER_PAGE_COUNT};
        uint8_t engine_mask{};
        SequencePageFilter sequence_pages{};
        uint8_t ordinal{};
        uint8_t count{};
    };
    View view_;
    Tool tool_{};
    enum class EditorSectionSlot : uint8_t { sound, env, mod, perf, seq, count };
    static constexpr uint8_t editor_section_count = static_cast<uint8_t>(EditorSectionSlot::count);
    static constexpr uint8_t invalid_editor_section_slot = editor_section_count;
    mutable uint16_t editor_pages_[direct_midi_timbre_count][editor_section_count]{
        {SLATE_PARAMETER_PAGE_SOUND_SUB_MIX, SLATE_PARAMETER_PAGE_ENV_AMP_AD,
         SLATE_PARAMETER_PAGE_MOD_LFO_1, SLATE_PARAMETER_PAGE_PERF_DYNAMICS, SLATE_PARAMETER_PAGE_SEQ_MODE},
        {SLATE_PARAMETER_PAGE_SOUND_SUB_MIX, SLATE_PARAMETER_PAGE_ENV_AMP_AD,
         SLATE_PARAMETER_PAGE_MOD_LFO_1, SLATE_PARAMETER_PAGE_PERF_DYNAMICS, SLATE_PARAMETER_PAGE_SEQ_MODE}
    };
    mutable uint8_t editor_engine_layout_[direct_midi_timbre_count]{};
    mutable SequencePageFilter editor_sequence_layout_[direct_midi_timbre_count]{};
    mutable bool editor_layout_initialized_[direct_midi_timbre_count]{};
    uint8_t active_editor_section_{SLATE_PARAMETER_SECTION_SOUND};
    static constexpr uint8_t editor_history_capacity = 8;
    uint16_t editor_history_[editor_history_capacity]{};
    uint8_t editor_history_size_{};
    uint16_t midi_page_{SLATE_PARAMETER_PAGE_MIDI_RECEIVE};
    uint8_t midi_direction_{}, midi_group_{};
    preset::CatalogAddress selection_{preset::initial_program_address};
    uint8_t project_choice_{1};
    preset::Kind preset_kind_{preset::Kind::program};
    bool morph_b_browser_{};
    preset::CatalogAddress b_browser_selection_[direct_midi_timbre_count]{preset::initial_program_address,
                                                                         preset::initial_program_address};
    PresetRequest preset_request_{};
    FatStatus preset_status_{}, slot_status_{};
    uint32_t preset_session_{};
    bool preset_submitted_{};
    struct {
        preset::Kind kind{preset::Kind::program};
        uint16_t slot{};
        uint8_t mask{};
        uint8_t bank{};
        FatStatus status{FatStatus::ready};
        bool confirming{}, busy{};
    } program_change_{};
    preset::ProgramName program_name_{};
    preset::ProgramName bank_name_{""};
    bool bank_name_known_{}, bank_turned_{};
    ProgramFilter filter_{};
    bool morph_clear_armed_{};
    EngineId morph_browser_engine_{EngineId::unbound};
    int8_t scan_direction_{1};
    struct SlotMetadata {
        EngineId engine{EngineId::unbound};
        uint8_t category{preset::program_category_count};
        bool unknown() const { return category == preset::program_category_count; }
    };
    SlotMetadata slot_index_[preset::slot_max]{};
    void preview_selection(PresetOperation* operation);
    bool no_matches_{};
    void advance_filtered_slot();
    uint8_t name_cursor_{};
    EngineId program_engine_{EngineId::unbound};
    uint8_t timbre_{};
    bool perf_held_{};
    bool perf_modified_{};
    bool rejected_{};
    mutable NumericDisplayCache numeric_display_cache_[SLATE_PANEL_ENCODERS]{};
    mutable PagePosition page_position_{};
    bool silenced_{};
    bool usb_audio_choice_{};
    SetupSection setup_section_{};
    bool setup_exit_prompt_{};
    TransportCommand command_{static_cast<TransportCommand>(SLATE_PARAMETER_TRANSPORT_COMMAND_DEFAULT_STARTUP)};
    CaptureAction record_action_{CaptureAction::arm};
    uint8_t structure_action_{SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DEFAULT_A};
    uint8_t discard_owner_{SequencerRuntime::no_capture_owner};
    uint8_t edit_index_[direct_midi_timbre_count]{};
    uint8_t euclidean_step_[direct_midi_timbre_count]{};
    uint8_t euclidean_step(const EuclideanSettings& settings) const {
        return euclidean_step_[timbre_] < settings.steps ? euclidean_step_[timbre_] :
                                                          static_cast<uint8_t>(settings.steps - 1u);
    }
    uint32_t edit_phrase_identity_{};
    uint8_t edit_step_index_{};
    LinearStep edit_original_{};
    LinearStep edit_draft_{};
    uint8_t family_cursor_[direct_midi_timbre_count][SLATE_PARAMETER_FAMILY_COUNT]{};
    static constexpr int32_t no_engine_choice = -1;
    int32_t engine_choice_{no_engine_choice};
    uint32_t engine_choice_generation_{};
    bool engine_choice_submitted_{};
    struct BankChoice {
        uint32_t binding_generation;
        uint16_t parameter;
        uint8_t original, highlighted;
        bool active;
    } bank_choice_{};
    bool bank_busy_{}, bank_failed_{};
    static constexpr uint16_t no_view_page = SLATE_PARAMETER_PAGE_COUNT;
    static constexpr uint8_t no_graph_encoder = SLATE_PANEL_ENCODERS;
    uint16_t view_page_{no_view_page};
    uint8_t graph_encoder_{no_graph_encoder};
    uint8_t fm_route_part_[direct_midi_timbre_count]{};
    struct EncoderTurn {
        uint32_t capture_us;
        uint32_t binding_generation;
        uint16_t parameter;
        uint8_t control;
        int8_t direction;
    } last_turn_{}, previous_turn_{};
    enum class AcidSetupAction : uint8_t { queue, requeue, cancel, clear };
    struct PatternLibraryState {
        uint8_t bank{}, slot{1};
        PatternPanelAction action{PatternPanelAction::load};
        preset::PatternName name{};
        PatternPanelRequest confirmation{};
        FatStatus status{FatStatus::ready};
        uint8_t name_cursor{};
        bool confirming{};
    };
    static constexpr uint8_t library_kind_count = sizeof(preset::pattern_kinds) / sizeof(preset::pattern_kinds[0]);
    PatternLibraryState pattern_libraries_[library_kind_count][direct_midi_timbre_count]{};
    static uint8_t library_index(preset::Kind kind) {
        for (uint8_t index = 0; index < library_kind_count; ++index)
            if (preset::pattern_kinds[index].kind == static_cast<uint8_t>(kind)) return index;
        return 0;
    }
    PatternLibraryState& pattern_library(preset::Kind kind) { return pattern_libraries_[library_index(kind)][timbre_]; }
    const PatternLibraryState& pattern_library(preset::Kind kind) const {
        return pattern_libraries_[library_index(kind)][timbre_];
    }
    static preset::Kind library_page_kind(uint16_t page) {
        return page == SLATE_PARAMETER_PAGE_SEQ_ACID_LIBRARY ? preset::Kind::acid_pattern :
            page == SLATE_PARAMETER_PAGE_SEQ_LINEAR_LIBRARY ? preset::Kind::linear_pattern :
            page == SLATE_PARAMETER_PAGE_SEQ_EUCLID_LIBRARY ? preset::Kind::euclidean_pattern : preset::Kind::program;
    }
    static bool library_page(uint16_t page) { return preset::pattern_kind(library_page_kind(page)); }
    bool library_resident(preset::Kind kind, const SynthesisRuntime& synthesis, uint8_t& resident_slot) const;
    uint8_t acid_pitch_position_[direct_midi_timbre_count]{};
    uint8_t acid_time_position_[direct_midi_timbre_count]{};
    AcidSetupAction acid_setup_action_[direct_midi_timbre_count]{};

    void select_page(slate_parameter_section section, uint8_t engine_mask,
                     SequencePageFilter sequence_pages = {});
    void open_editor_page(uint16_t selected, uint16_t current_page);
    bool back_editor_page(uint8_t engine_mask, SequencePageFilter sequence_pages = {});
    uint16_t editor_page(uint8_t engine_mask, SequencePageFilter sequence_pages = {}) const;
    uint16_t remembered_editor_page(uint8_t section, uint8_t engine_mask,
                                    SequencePageFilter sequence_pages = {}) const;
    void synchronize_editor_layout(uint8_t engine_mask, SequencePageFilter sequence_pages) const;
    static uint8_t editor_section_slot(uint8_t section);
    uint8_t page_member(uint16_t page) const;
    uint16_t performance_page(SequencePageFilter sequence_pages = {}) const;
    SequencePageFilter sequence_page_filter(const SequencerRuntime& sequencer) const;
    int32_t accelerated_detents(const slate_panel_event& event, uint16_t parameter, uint32_t generation = 0);
    PanelAction turn(const slate_panel_event& event, SynthesisRuntime& synthesis, PanelEditObserver edit,
                     PanelConfig config);
    PanelAction turn_morph(const slate_panel_event& event, SynthesisRuntime& synthesis, PanelEditObserver edit,
                           PanelConfig config);
    PanelAction turn_random(const slate_panel_event& event, const SynthesisRuntime& synthesis, PanelConfig config,
                            uint16_t page);
    PanelAction press_random(const SynthesisRuntime& synthesis, PanelEditObserver edit, PanelConfig config);
    PanelAction turn_modulation(const slate_panel_event& event, SynthesisRuntime& synthesis, PanelEditObserver edit,
                                PanelConfig config, const ControlSnapshot& snapshot, uint16_t page);
    PanelAction turn_engine_choice(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                   PanelEditObserver edit, uint16_t parameter);
    PanelAction turn_required_bank(const slate_panel_event& event, const SynthesisRuntime& synthesis,
                                   PanelConfig config, const ControlSnapshot& snapshot, uint16_t parameter,
                                   int8_t bank_slot);
    bool accept_button_edge(const slate_panel_event& event);
    bool dismiss_performance_draft(const slate_panel_event& event, SynthesisRuntime& synthesis, PanelConfig config,
                                   PanelAction& action);
    bool dismiss_editor_choice(const slate_panel_event& event, const SynthesisRuntime& synthesis, PanelConfig config,
                               PanelAction& action);
    PanelAction press_program_name(const slate_panel_event& event, PanelConfig config);
    PanelAction jump_perf_shortcut(const slate_panel_event& event, const SynthesisRuntime& synthesis);
    PanelAction press_section(const slate_panel_event& event, SynthesisRuntime& synthesis, PanelConfig config);
    PanelAction press_timbre(const slate_panel_event& event, const SynthesisRuntime& synthesis, PanelConfig config);
    void press_menu(const SynthesisRuntime& synthesis, PanelConfig config);
    PanelAction press_push(const slate_panel_event& event, SynthesisRuntime& synthesis, PanelEditObserver edit,
                           PanelConfig config);
    PanelAction push_editor(SynthesisRuntime& synthesis, PanelEditObserver edit, PanelConfig config);
    void apply_sound_edit(SynthesisRuntime& synthesis, PanelConfig config, uint32_t parameter,
                          slate_parameter_value value, int8_t direction = 0,
                          const UtilityFilterPrepared* utility = nullptr);
    ControlStageStatus apply_timbre_edit(SynthesisRuntime& synthesis, PanelConfig config, uint32_t parameter,
                                         slate_parameter_value value, const UtilityFilterPrepared* utility = nullptr);
    const slate_parameter_value* authored_value(const ControlSnapshot& snapshot, PanelConfig config,
                                                uint32_t parameter, slate_parameter_value& storage) const;
    PreparedControls display_controls(const ControlSnapshot& snapshot, PanelConfig config) const;
    slate_parameter_gesture selected_gesture(const ControlSnapshot& snapshot, PanelConfig config,
                                             uint16_t page) const;
    void render_banks(ApplicationStatus& display, const SynthesisRuntime& synthesis, PanelConfig config) const;
    PanelAction turn_preset(const slate_panel_event& event, PanelConfig config);
    PanelAction turn_midi(const slate_panel_event& event, PanelConfig config);
    PanelAction turn_loop(const slate_panel_event& event, SynthesisRuntime& synthesis, PanelEditObserver edit);
    void render_preset(ApplicationStatus& display, const SynthesisRuntime& synthesis, PanelConfig config) const;
    void render_midi(ApplicationStatus& display, PanelConfig config) const;
    void render_loop(ApplicationStatus& display, const SynthesisRuntime& synthesis) const;
    bool loop_setting(const SynthesisRuntime& synthesis, uint32_t parameter, slate_parameter_value& value) const;
    PanelAction turn_program_name(const slate_panel_event& event, PresetOperation* operation);
    PanelAction turn_performance(const slate_panel_event& event, SynthesisRuntime& synthesis, PanelEditObserver edit,
                                 PanelConfig config);
    PanelAction push_performance(SynthesisRuntime& synthesis, PanelEditObserver edit, PanelConfig config);
    PanelAction turn_acid_performance(const slate_panel_event& event, SynthesisRuntime& synthesis,
                                     PanelEditObserver edit);
    PanelAction push_acid_performance(SynthesisRuntime& synthesis, PanelEditObserver edit);
    bool performance_value(const SynthesisRuntime& synthesis, uint32_t parameter, slate_parameter_value& value,
                           const PresetOperation* operation = nullptr) const;
    FatStatus pattern_action(PanelConfig config, PatternPanelRequest request, uint32_t now_us);
    void cancel_pattern_confirmation(PanelConfig config, preset::Kind kind, uint32_t now_us,
                                     bool job_confirming = false);
    void release_pattern_library(PanelConfig config, preset::Kind kind, uint32_t now_us,
                                 bool job_confirming = false);
    FatStatus preview_pattern(PanelConfig config, uint32_t now_us, preset::Kind kind, uint8_t resident_slot,
                              preset::CatalogAddress catalog);
    PanelAction select_pattern_catalog(PanelConfig config, preset::Kind kind, uint8_t resident_slot,
                                       preset::CatalogAddress catalog, uint32_t now_us);
    PanelAction turn_pattern_library(const slate_panel_event& event, PanelConfig config, preset::Kind kind,
                                     uint8_t resident_slot);
    PanelAction push_pattern_library(PanelConfig config, preset::Kind kind, uint8_t resident_slot, uint32_t now_us);
    bool library_awaits_confirmation(PanelConfig config, preset::Kind kind, uint8_t resident_slot) const;
    void render_pattern_library(ApplicationStatus& display, PanelConfig config, const SynthesisRuntime& synthesis,
                                preset::Kind kind, uint8_t resident_slot, bool have_resident) const;
    void render_performance(ApplicationStatus& display, const SynthesisRuntime& synthesis,
                            PanelConfig config) const;
    void render_performance_fields(ApplicationStatus& display, const SynthesisRuntime& synthesis, PanelConfig config,
                                   SequencePageFilter pages, uint16_t page, uint32_t& note_start,
                                   uint32_t& note_end) const;
    void render_program_name(ApplicationStatus& display, PanelConfig config) const;
    void render_bank_name(ApplicationStatus& display, PanelConfig config) const;
    void render_tools(ApplicationStatus& display, PanelConfig config) const;
    void render_usb_audio(ApplicationStatus& display, PanelConfig config) const;
    void render_setup(ApplicationStatus& display, PanelConfig config) const;
    bool in_setup() const {
        return view_ == View::setup || view_ == View::midi || view_ == View::usb_audio ||
               (view_ == View::preset && preset_kind_ == preset::Kind::config);
    }
    void open_setup_section(PanelConfig config);
    void return_to_setup(PanelConfig config);
    void open_preset(PanelConfig config, preset::Kind kind, preset::CatalogAddress selection);
    void open_config(PanelConfig config, bool submit);
    void render_confirm_maintenance(ApplicationStatus& display) const;
    void render_morph_page(ApplicationStatus& display, uint16_t page, uint8_t engine_mask, bool busy,
                           PanelConfig config) const;
    void render_routes_page(ApplicationStatus& display, const ControlSnapshot& snapshot, uint16_t page, bool busy,
                            PanelConfig config) const;
    void render_random_page(ApplicationStatus& display, uint16_t page, uint8_t engine_mask, bool busy,
                            const SynthesisRuntime& synthesis, PanelConfig config) const;
    void render_steps_page(ApplicationStatus& display, const ControlSnapshot& snapshot, uint16_t page, bool busy,
                           PanelConfig config) const;
    void render_editor_help(ApplicationStatus& display, const SynthesisRuntime& synthesis,
                            const ControlSnapshot& snapshot, uint16_t page, PanelConfig config) const;
    void render_acid_performance(ApplicationStatus& display, const SynthesisRuntime& synthesis, uint16_t page) const;
    void render_heading(char* cells, uint16_t page, uint8_t engine_mask, bool rejected,
                        SequencePageFilter sequence_pages = {}, uint8_t member = 0) const;
    void render_field(char* cells, uint32_t previous_end, const slate_parameter_ui& binding,
                      const slate_parameter_value* value, bool fixed_columns, NumericDisplayCache& cache) const;
    const char* field_text(const slate_parameter_ui& binding, const slate_parameter_value* value,
                           NumericDisplayCache& cache, bool* formatted = nullptr) const;
    struct EditorField {
        const slate_parameter_ui* binding{};
        slate_parameter_ui route_binding{};
        slate_parameter_value authored{};
        slate_parameter_value choice{};
        const slate_parameter_value* value{};
        bool failed{};
        bool draft{};
    };
    const slate_parameter_ui* editor_binding(const ControlSnapshot& snapshot, PanelConfig config, uint16_t page,
                                             slate_parameter_gesture alternate, uint8_t encoder,
                                             slate_parameter_ui& route_binding) const;
    bool editor_field(EditorField& field, const SynthesisRuntime& synthesis, const ControlSnapshot& snapshot,
                      PanelConfig config, uint16_t page, slate_parameter_gesture alternate, uint8_t encoder,
                      bool busy) const;
    void submit_edit(SynthesisRuntime& synthesis, PanelConfig config, uint32_t parameter,
                     slate_parameter_value value, int8_t direction);
    enum class EditorPageKind : uint8_t { graph, morph, random, routes, steps, banks, fields };
    EditorPageKind editor_page_kind(uint16_t page) const;
    bool editor_busy(const SynthesisRuntime& synthesis, PanelConfig config) const;
    bool update_page_position(uint16_t page, uint8_t engine_mask, SequencePageFilter sequence_pages) const;
    void render_graph_view(ApplicationStatus& display, const slate::ControlSnapshot& snapshot,
                              const PreparedControls& values, uint16_t page,
                              uint8_t engine_mask) const;
};
}
#endif
