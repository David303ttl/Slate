/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_RUNTIME_APPLICATION_H
#define SLATE_RUNTIME_APPLICATION_H
#include "audio_producer.h"
#include "bounded_queue.h"
#include "synthesis_runtime.h"
#include "display_service.h"
#include "instrument_limits.h"
#include "midi_edit_dispatcher.h"
#include "midi_service.h"
#include "public_catalog.h"
#include "public_editor.h"
#include "public_midi.h"
#include "public_object_transfer.h"
#include "public_pattern_selector.h"
#include "public_sysex_service.h"
#include "panel_service.h"
#include "sound_panel.h"
#include "status.h"
#include "storage_activity_sources.h"
#include "storage_arbiter.h"
#include "preset_lifecycle.h"
#include "preset_morph.h"
#include "preset_operation.h"
#include "preset_storage_workspace.h"
#include "program_randomizer.h"
#include "timebase.h"
#include "wavetable_residency.h"
#include "wavetable_storage.h"
#include "wave_bank_work.h"
#if defined(SLATE_TIMING)
#include "diagnostic_controls.h"
#include "diagnostic_midi.h"
#include "stack_usage.h"
#include "storage_fixture.h"
#include "utility_filter.h"
#endif
namespace slate {
struct ApplicationRuntimeTestAccess;
class UtilityFilterPrepared;
class ApplicationRuntime {
public:

    explicit ApplicationRuntime(SynthesisRuntime& synthesis, MorphStore& morph_store, preset::Candidate& candidate)
        : synthesis_(synthesis), morph_store_(morph_store), morph_(morph_store_), presets_(candidate) {}
    bool initialize();
    [[noreturn]] void run();
    FatStatus save_preset(preset::Kind kind, uint8_t timbre, preset::CatalogAddress address) {
        return presets_.save(kind, timbre, address, preset_admit_context());
    }
    FatStatus recall_musical_preset(preset::Kind kind, uint8_t timbre, preset::CatalogAddress address,
                                    uint32_t now_us, bool confirmed) {
        const auto res = presets_.recall_musical(kind, timbre, address, now_us, confirmed,
                                                 preset_admit_context(), preset_finish_context());
        sync_panel_feedback();
        return res;
    }
    FatStatus musical_preset_status() const { return presets_.result(); }
    bool musical_preset_dirty(preset::Kind kind, uint8_t timbre = 0) const {
        return (kind == preset::Kind::program && preset_operation_.category_dirty(timbre)) ||
               presets_.musical_dirty(synthesis_, kind, timbre);
    }
    FatStatus confirm_pattern_operation(bool accepted, uint32_t now_us) {
        const auto res = presets_.confirm_pattern_operation(accepted, now_us, preset_finish_context());
        sync_panel_feedback();
        return res;
    }
    void clear_pattern_source_relation(preset::Kind kind, uint8_t timbre, uint8_t resident_slot) {
        presets_.clear_pattern_source_relation(kind, timbre, resident_slot);
    }
    bool read_config_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value);
    bool set_config_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value value, uint32_t now_us);
    MidiBankSelection bank_selection(slate_midi_port port, uint8_t channel) const;

private:
    friend struct ApplicationRuntimeTestAccess;
    SynthesisRuntime& synthesis_;
    EuclideanStaging euclidean_staging_{};
    GeneratedMidi generated_midi_{};
    MorphStore& morph_store_;
    PresetMorph morph_;
    ProgramRandomizer randomizer_{};
    RuntimeStatus readings_{};
    ApplicationStatus display_status_{};
    DisplayService display_{};
    PanelService panel_{};
#if defined(SLATE_TIMING)
    SoundPanel sound_panel_{true};
#else
    SoundPanel sound_panel_{};
#endif
    MidiService midi_{};
    MidiTransmit midi_tx_{};
    PublicMidi public_midi_{};
    PublicObjectTransfer public_object_{};
    PublicEditor public_editor_{};
    PublicSysExService public_sysex_{};
    MidiEditDispatcher midi_edits_{};
    AudioProducer producer_{};
    UsbMsc msc_{};
    Fat32 storage_{};
    PresetStorageWorkspace storage_job_{};
    PresetLifecycle presets_;
    WavetableResidency wavetable_residency_{};
    WaveBankWork bank_work_{};
    FatStatus begin_bank_edit(BankEditOwner owner, uint8_t timbre, uint32_t parameter, slate_parameter_value value,
                              uint32_t now_us, int8_t direction = 0, const MidiEditTarget& midi_source = {});
    void service_morph_banks(uint32_t now_us);
    uint8_t morph_bank_timbre_{timbre_count};
    uint64_t morph_bank_gen_{};
    uint8_t stale_bank_lanes() const { return wavetable_residency_.stale_lanes(storage_.epoch()); }
    void service_bank_edit(uint32_t now_us);
    void cancel_bank_edit();
    void service_bank_browse(uint32_t now_us);
    uint32_t config_revision_{};
    PresetOperation preset_operation_{};
    CatalogScan catalog_{};
    PresetContextSources preset_context_sources();
    PresetSourceContext preset_source_context();
    PresetAdmitContext preset_admit_context();
    PresetFinishContext preset_finish_context();
    PresetServiceContext preset_service_context();
    void sync_panel_feedback();
    ConfigSettings config_settings();
    bool transfer_config(bool restore, uint32_t now_us);
    void apply_config_transfer(uint32_t now_us);
    void service_presets(uint32_t now_us);
    bool config_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value, bool write, uint32_t now_us);
    PanelConfig panel_config();
    slate_runtime_panel_sample raw_panel_{};
    uint64_t panel_control_generation_{};
    uint32_t panel_sample_us_{};
    uint32_t status_sample_us_{};
    struct {
        uint32_t activity_us{}, frame_us{};
        uint32_t random{};
        char cells[display_cells]{};
        uint8_t wake_button{SLATE_PANEL_BUTTONS};
        uint8_t timeout{SLATE_PARAMETER_SYSTEM_SCREENSAVER_OFF};
        bool active{};
    } screensaver_{};
    bool status_dirty_{};
    bool status_frame_pending_{};
    bool panel_render_prepared_{};
    static constexpr uint32_t restart_synth_request = UINT32_MAX;
    uint32_t reset_request_{};
#if defined(SLATE_TIMING)
    DiagnosticControls controls_{};
    DiagnosticMidi diagnostic_midi_{};
    slate_stack_usage_scan stack_scan_{};
    uint32_t stack_scan_us_{};
    UtilityFilterPrepared parameter_utility_{};
    uint64_t parameter_generation_{};
    bool parameter_utility_ready_{};
    struct PendingMidiPublication {
        uint64_t generation;
        uint32_t capture_us;
        EngineId engine;
        uint8_t port;
    };
    PendingMidiPublication midi_publications_[voice_allocation_timbre_count]{};
    StorageFixture storage_fixture_{};
#endif

    void refill_audio();
    StorageActivitySources storage_activity_sources() const;
    StorageActivity storage_activity() const;
    void request_recovery(uint32_t command);
    bool musical_preset_active() const { return presets_.active(); }
    void service_usb();
    void service_midi();
    void transmit_generated();
    static void accept_sysex(void* context, slate_midi_port port, uint8_t cable, uint32_t generation,
                             const uint8_t* wire, uint32_t count);
    static void observe_midi_short(void* context, const slate_midi_event& event, uint8_t status,
                                  uint8_t length, uint16_t group, bool allowed, uint32_t completed_us);
    PublicSysExService::Context sysex_context();
    void retire_public_source(slate_midi_port port, uint16_t groups, bool discontinuity = false);
    void service_public_midi(uint32_t now);
    void perform_panic();

    void midi_edit_routes(MidiEditRoute (&routes)[voice_allocation_timbre_count]) const;
    void synchronize_midi_edit_sources();
    static bool accept_midi_control(void* context, const slate_midi_event& event);
    static void observe_midi_action(void* context, const slate_midi_event& event);
    static bool capture_midi_acid_slot(void* context, uint8_t timbre, uint8_t slot,
                                       AcidSlotIdentity& identity);
    static void reset_midi_source(void* context, slate_midi_port port, uint32_t generation);
    void service_midi_edit();
    ControlStageStatus stage_bank_edit(const WavetableSet* banks);
    void record_midi_edit(const MidiEditTarget& target, ControlStageStatus result);
    ControlStageStatus apply_midi_edit(const MidiEditTarget& target, const UtilityFilterPrepared* utility = nullptr,
                                       const PreparedGain* level = nullptr, const WavetableSet* banks = nullptr);
#if defined(SLATE_TIMING)
    void service_diagnostics();
    bool service_diagnostic_parameter(bool write, uint32_t now_us);
    StorageFixture::Media storage_fixture_media();
    void report_storage_fixture(DiagnosticOperation operation, uint32_t now_us);
    void record_midi_publications(uint32_t block_start_us);
#endif
    void sample_panel();
    void service_panel_event();
    void accept_panel_event(const slate_panel_event& event);
    void service_display();
    void submit_display_frame(const char* cells);
    void set_screensaver(uint8_t timeout, uint32_t now_us);
    void wake_display();
    void update_screensaver(uint32_t now_us);
    void service_status();
    void submit_status_frame();
    void sample_synthesis_status();
    void foreground_iteration();
    static void render_audio_block(void* context, slate_audio_frame* output, uint16_t frames, bool& silent);
};
}
#endif
