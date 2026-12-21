/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PRESET_OPERATION_H
#define SLATE_PRESET_OPERATION_H
#include "instrument_limits.h"
#include "midi_service.h"
#include "preset_storage.h"
#include "public_midi.h"

namespace slate {
struct SynthesisRuntime;
class WavetableResidency;

enum class ConfirmOrigin : uint8_t {
    none,
    public_import,
    engine_switch,
    library_program,
    library_project,
    library_pattern,
    device_maintenance
};

enum class LibraryPresetAction : uint8_t {
    none,
    recall,
    save_overwrite,
    project_init
};

enum class LibraryJobKind : uint8_t {
    standard,
    program_rename,
    project_init,
    morph_load_b
};

struct ConfirmState {
    public_sysex::Source source{};
    uint32_t session_generation{}, token{}, issued_us{}, observed_revision{}, media_epoch{};
    uint32_t expected_capture_revision{};
    uint64_t expected_sound_revision{};
    int32_t engine_choice{};
    uint16_t permission_group{};
    public_sysex::ConfirmReason reason{};
    public_sysex::Target target{};
    uint8_t kind{}, bank{}, slot_or_project{};
    ConfirmOrigin origin{};
    LibraryPresetAction library_action{};
    bool active{};
};

struct AuditionState {
    preset::Sound original{};
    preset::ProgramName original_name{};
    preset::ProgramName heard_name{};
    preset::CatalogAddress heard_address{};
    public_sysex::Source editor_source{};
    uint32_t editor_session{};
    uint64_t heard_generation{};
    uint32_t session{}, epoch{};
    uint8_t timbre{timbre_count};
    bool editor{}, program_clean{}, project_sound_clean{};
};

struct PublicLibraryJob {
    public_sysex::Source source{};
    PublicMidi::Mutation mutation{};
    preset::ProgramName program_name{};
    uint32_t session_generation{};
    uint16_t permission_group{};
    LibraryJobKind kind{};
    bool active{};
};

struct ConfirmContext {
    uint32_t media_epoch{};
    uint32_t sound_incarnation{};
    uint64_t sound_generation{};
    uint32_t capture_revision{};
    bool job_phase_confirm{};
    bool job_portable{};
    bool job_revision_current_recall{};
    bool job_revision_current_save{};
    bool job_phrase_draft_current{};
    bool job_pattern_active{};
    bool job_pattern_resident{};
    bool job_pattern_revision_current{};
    bool session_allowed{};
};

struct ConfirmCancel {
    ConfirmOrigin origin{};
    FatStatus library_status{FatStatus::ready};
    bool active() const { return origin != ConfirmOrigin::none; }
};

enum class PresetRequest : uint8_t { none, preview, edit_name, submit, confirmed };
enum class PresetMode : uint8_t { audition, load, save, bank_name };

enum class PatternPanelAction : uint8_t { preview, load, save, save_as, rename, erase, working, cancel };
struct PatternPanelRequest {
    PatternPanelAction action{};
    preset::Kind kind{preset::Kind::acid_pattern};
    uint8_t timbre{};
    uint8_t resident_slot{};
    preset::CatalogAddress catalog{};
    char name[preset::pattern_name_bytes + 1]{};
    bool confirmed{};
};
struct PatternPanelStatus {
    preset::CatalogAddress catalog{};
    preset::CatalogAddress preview{};
    FatStatus status{FatStatus::ready};
    preset::PatternName catalog_name{};
    bool linked{};
    bool dirty{};
    bool media_current{};
    bool playback_active{};
    bool playback_queued{};
};

struct ProgramFilter {
    uint8_t choice{}; // Zero selects all, the last position selects uncategorized.
    EngineId engine{EngineId::unbound};

    bool active() const { return choice || engine != EngineId::unbound; }
    uint8_t category() const { return choice == preset::program_category_count ? 0 : choice; }
    bool matches(uint8_t tag, EngineId id) const {
        return (!choice || category() == tag) && (engine == EngineId::unbound || engine == id);
    }
    bool matches(const preset::Candidate& candidate) const {
        return matches(candidate.name.category, candidate.sounds[0].engine);
    }
};

struct PanelBrowserState {
    preset::CatalogAddress selection{};
    preset::Kind kind{preset::Kind::program};
    PresetRequest request{PresetRequest::none};
    uint32_t session{};
    uint8_t timbre{};
    bool browsing{};
    bool load_available{};
    bool confirming{};
    bool program_known{};
    bool morph_b{};
    preset::ProgramName program_name{};
    ProgramFilter filter{};
    bool bank_name_unknown{};
};

struct PanelFeedback {
    struct ProgramChange {
        FatStatus status{FatStatus::ready};
        preset::Kind kind{};
        uint16_t slot{};
        uint8_t mask{};
        uint8_t bank{};
        bool active{};
    } program_change{};
    struct PresetReport {
        FatStatus status{FatStatus::ready};
        bool active{};
        bool named{};
    } preset_report{};
    struct BankName {
        bool active{};
        bool loaded{};
    } bank_name{};
    uint8_t edit_name_timbre{};
    bool status_dirty{};
    bool clear_preset_request{};
    bool refresh_preset{};
    bool edit_program_name{};
    bool keep_program{};
    bool discard_phrase_draft{};
};

class PresetOperation {
public:
    bool confirm_active() const { return confirm_.active; }
    const ConfirmState& confirm() const { return confirm_; }
    void clear_confirm() { confirm_ = {}; }
    bool panel_conflict(bool panel_confirming, bool preset_phase_confirm) const {
        return !confirm_.active && (panel_confirming || preset_phase_confirm);
    }

    void open_public_import_confirm(public_sysex::Source source, uint32_t session_generation,
                                    public_sysex::ConfirmReason reason, public_sysex::Target target,
                                    uint32_t observed_revision, uint32_t media_epoch, uint32_t now);
    void open_engine_switch_confirm(public_sysex::Source source, uint32_t session_generation,
                                    public_sysex::ConfirmReason reason, public_sysex::Target target,
                                    uint32_t observed_revision, uint32_t media_epoch,
                                    uint64_t expected_sound_revision, uint32_t expected_capture_revision,
                                    int32_t engine_choice, uint32_t now);
    void open_library_preset_confirm(public_sysex::Source source, uint32_t session_generation, bool project,
                                     LibraryPresetAction action, public_sysex::ConfirmReason reason,
                                     public_sysex::Target target, uint8_t kind, uint8_t bank,
                                     uint8_t slot_or_project, uint32_t observed_revision, uint32_t media_epoch,
                                     uint32_t now);
    void open_library_pattern_confirm(public_sysex::Source source, uint32_t session_generation,
                                      public_sysex::ConfirmReason reason, uint8_t kind, uint8_t bank, uint8_t slot,
                                      uint32_t observed_revision, uint32_t media_epoch, uint32_t now);
    void open_maintenance_confirm(public_sysex::Source source, uint32_t session_generation,
                                  uint32_t observed_revision, uint32_t media_epoch, uint32_t now);
    void write_confirm_reply(public_sysex::Reply& reply) const;
    bool confirm_matches(public_sysex::Source source, uint32_t session_generation,
                         public_sysex::Target target, uint32_t token) const;
    ConfirmState take_confirm();
    ConfirmCancel invalidate_confirm(bool cancel_job, const ConfirmContext& ctx);
    ConfirmCancel service_confirm(uint32_t now, const ConfirmContext& ctx);
    ConfirmCancel cancel_confirmed(const ConfirmState& pending, const ConfirmContext& ctx);

    bool audition_active() const { return audition_.timbre < timbre_count; }
    uint8_t audition_timbre() const { return audition_.timbre; }
    const AuditionState& audition() const { return audition_; }
    bool hold_audition(uint8_t timbre, const preset::Sound& captured, uint32_t media_epoch,
                       bool program_clean, bool project_sound_clean,
                       WavetableResidency& residency, SynthesisRuntime& synthesis);
    void bind_panel_audition(uint32_t session) { audition_.session = session; }
    void bind_editor_audition(public_sysex::Source source, uint32_t editor_session,
                              const preset::ProgramName& original_name);
    bool editor_audition_matches(uint8_t timbre, public_sysex::Source source, uint32_t editor_session) const;
    void record_heard_audition(uint64_t generation, const preset::ProgramName& name,
                               preset::CatalogAddress address);
    void end_audition(WavetableResidency& residency, SynthesisRuntime& synthesis);
    void keep_audition(uint64_t (&saved_programs)[timbre_count], preset::ProgramName (&sound_names)[timbre_count],
                       preset::CatalogAddress (&program_addresses)[timbre_count],
                       WavetableResidency& residency, SynthesisRuntime& synthesis);
    bool restore_needed(const PublicMidi& midi, uint32_t media_epoch, bool panel_browsing,
                        bool editor_allowed) const;

    PresetMode preset_mode() const { return panel_preset_mode_; }
    void set_preset_mode(PresetMode mode) { panel_preset_mode_ = mode; }
    bool preset_save_mode() const { return panel_preset_mode_ == PresetMode::save; }
    bool audition_mode() const { return panel_preset_mode_ == PresetMode::audition; }
    bool panel_auditioning(bool browsing) const { return browsing && audition_mode(); }
    uint32_t panel_audition_session() const { return panel_audition_session_; }
    void next_audition_session() { ++panel_audition_session_; }

    const preset::ProgramName& save_name() const { return save_name_; }
    preset::ProgramName& mutable_save_name() { return save_name_; }
    const preset::ProgramName& resolve_save_name(const preset::ProgramName& fallback) const {
        return save_name_.text[0] ? save_name_ : fallback;
    }
    void begin_program_edit(uint8_t timbre, const preset::ProgramName& name) {
        if (save_name_.text[0]) return;
        save_name_ = name;
        edit_timbre_ = timbre;
        original_category_ = name.category;
    }
    bool category_dirty(uint8_t timbre) const {
        return edit_timbre_ == timbre && save_name_.category != original_category_;
    }
    void clear_save_name() {
        save_name_.text[0] = 0;
        edit_timbre_ = timbre_count;
    }

    bool phrase_draft_dirty() const { return phrase_draft_dirty_; }
    uint32_t phrase_draft_revision() const { return phrase_draft_revision_; }
    void update_phrase_draft(bool edited, bool dirty) {
        if (edited) ++phrase_draft_revision_;
        phrase_draft_dirty_ = dirty;
    }
    void clear_phrase_draft_dirty() { phrase_draft_dirty_ = false; }

    void mark_status_dirty() { feedback_flags_ |= feedback_status_dirty_bit; }
    void request_clear_preset_request() { feedback_flags_ |= feedback_clear_request_bit; }
    void request_refresh_preset() {
        feedback_flags_ |= feedback_refresh_preset_bit | feedback_status_dirty_bit;
    }
    void request_edit_program_name(uint8_t timbre) {
        feedback_flags_ |= feedback_edit_name_bit | feedback_status_dirty_bit;
        feedback_edit_name_timbre_ = timbre;
    }
    void request_keep_program() {
        feedback_flags_ |= feedback_keep_program_bit | feedback_status_dirty_bit;
    }
    void request_discard_phrase_draft() {
        phrase_draft_dirty_ = false;
        feedback_flags_ |= feedback_discard_draft_bit;
    }
    void report_preset(FatStatus status, bool named = false) {
        feedback_preset_status_ = status;
        feedback_flags_ = static_cast<uint16_t>(
            (feedback_flags_ & ~feedback_preset_named_bit) |
            feedback_preset_active_bit | feedback_status_dirty_bit |
            (named ? feedback_preset_named_bit : 0u));
    }
    void report_bank_name(bool loaded) {
        feedback_flags_ = static_cast<uint16_t>(
            (feedback_flags_ & ~feedback_bank_name_loaded_bit) |
            feedback_bank_name_bit | feedback_status_dirty_bit |
            (loaded ? feedback_bank_name_loaded_bit : 0u));
    }
    void report_program_change(FatStatus status, preset::Kind kind, uint16_t slot, uint8_t mask, uint8_t bank = 0) {
        feedback_program_change_ = {status, kind, slot, mask, bank};
        feedback_flags_ |= feedback_program_change_active_bit | feedback_status_dirty_bit;
    }
    PanelFeedback take_feedback() {
        const auto flags = feedback_flags_;
        PanelFeedback out{};
        if (flags == 0) return out;
        out.program_change = {feedback_program_change_.status, feedback_program_change_.kind,
                              feedback_program_change_.slot, feedback_program_change_.mask,
                              feedback_program_change_.bank,
                              (flags & feedback_program_change_active_bit) != 0};
        out.preset_report = {feedback_preset_status_, (flags & feedback_preset_active_bit) != 0,
                             (flags & feedback_preset_named_bit) != 0};
        out.bank_name = {(flags & feedback_bank_name_bit) != 0, (flags & feedback_bank_name_loaded_bit) != 0};
        out.edit_name_timbre = feedback_edit_name_timbre_;
        out.status_dirty = (flags & feedback_status_dirty_bit) != 0;
        out.clear_preset_request = (flags & feedback_clear_request_bit) != 0;
        out.refresh_preset = (flags & feedback_refresh_preset_bit) != 0;
        out.edit_program_name = (flags & feedback_edit_name_bit) != 0;
        out.keep_program = (flags & feedback_keep_program_bit) != 0;
        out.discard_phrase_draft = (flags & feedback_discard_draft_bit) != 0;
        feedback_flags_ = 0;
        feedback_program_change_ = {};
        feedback_preset_status_ = FatStatus::ready;
        feedback_edit_name_timbre_ = 0;
        return out;
    }

    bool library_active() const { return library_.active; }
    const PublicLibraryJob& library() const { return library_; }
    void begin_library(public_sysex::Source source, const PublicMidi::Mutation& mutation,
                       const preset::ProgramName& program_name, uint32_t session_generation,
                       uint16_t permission_group, LibraryJobKind kind = LibraryJobKind::standard);
    void set_library_mutation(const PublicMidi::Mutation& mutation) { library_.mutation = mutation; }
    void finish_library(FatStatus result, bool restore_audition, PublicMidi& midi, uint32_t now);

    void renew_sources(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                       const MidiInputBoundary& boundary);

private:
    static constexpr uint16_t feedback_status_dirty_bit = 1u << 0;
    static constexpr uint16_t feedback_clear_request_bit = 1u << 1;
    static constexpr uint16_t feedback_refresh_preset_bit = 1u << 2;
    static constexpr uint16_t feedback_edit_name_bit = 1u << 3;
    static constexpr uint16_t feedback_keep_program_bit = 1u << 4;
    static constexpr uint16_t feedback_discard_draft_bit = 1u << 5;
    static constexpr uint16_t feedback_preset_active_bit = 1u << 6;
    static constexpr uint16_t feedback_preset_named_bit = 1u << 7;
    static constexpr uint16_t feedback_program_change_active_bit = 1u << 8;
    static constexpr uint16_t feedback_bank_name_bit = 1u << 9;
    static constexpr uint16_t feedback_bank_name_loaded_bit = 1u << 10;
    struct CompactProgramChangeFeedback {
        FatStatus status{FatStatus::ready};
        preset::Kind kind{};
        uint16_t slot{};
        uint8_t mask{};
        uint8_t bank{};
    };
    void open_confirm(public_sysex::Source source, uint32_t session_generation, uint16_t permission_group,
                      ConfirmOrigin origin, public_sysex::ConfirmReason reason, public_sysex::Target target,
                      uint8_t kind, uint8_t bank, uint8_t slot_or_project, uint32_t observed_revision,
                      uint32_t media_epoch, uint32_t now);
    ConfirmState confirm_{};
    uint32_t last_confirm_token_{};
    AuditionState audition_{};
    PublicLibraryJob library_{};
    uint32_t panel_audition_session_{};
    uint32_t phrase_draft_revision_{};
    preset::ProgramName save_name_{""};
    uint8_t edit_timbre_{timbre_count}, original_category_{};
    PresetMode panel_preset_mode_{PresetMode::load};
    bool phrase_draft_dirty_{};
    CompactProgramChangeFeedback feedback_program_change_{};
    FatStatus feedback_preset_status_{FatStatus::ready};
    uint8_t feedback_edit_name_timbre_{};
    uint16_t feedback_flags_{};
};
}
#endif
