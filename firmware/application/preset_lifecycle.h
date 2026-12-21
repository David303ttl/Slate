/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PRESET_LIFECYCLE_H
#define SLATE_PRESET_LIFECYCLE_H

#include "synthesis_runtime.h"
#include "elapsed_time.h"
#include "instrument_limits.h"
#include "midi_recall.h"
#include "midi_service.h"
#include "midi_transmit.h"
#include "panel_controls.h"
#include "preset_morph.h"
#include "preset_operation.h"
#include "preset_storage_workspace.h"
#include "public_midi.h"
#include "public_object_transfer.h"
#include "storage_arbiter.h"
#include "wave_bank_work.h"
#include "wavetable_residency.h"

namespace slate {
struct StorageActivitySources;

struct PresetSourceContext {
    MidiService& midi;
    const MidiTransmit& midi_tx;
    const PublicMidi& public_midi;
};

struct PresetAdmitContext {
    SynthesisRuntime& synthesis;
    Fat32& storage;
    PresetStorageWorkspace& storage_job;
    PresetOperation& operation;
    WaveBankWork& banks;
    StorageActivity activity{};
    uint32_t config_revision{};
};

struct PresetFinishContext {
    SynthesisRuntime& synthesis;
    Fat32& storage;
    PresetStorageWorkspace& storage_job;
    WavetableResidency& residency;
    PresetOperation& operation;
    PublicMidi& public_midi;
    uint32_t panel_session{};
    bool bank_edit_active{};
};

struct PresetServiceContext {
    SynthesisRuntime& synthesis;
    Fat32& storage;
    PresetStorageWorkspace& storage_job;
    WavetableResidency& residency;
    PresetOperation& operation;
    PublicMidi& public_midi;
    MidiService& midi;
    const MidiTransmit& midi_tx;
    WaveBankWork& banks;
    PanelBrowserState browser{};
    StorageActivity activity{};
    uint32_t config_revision{};

    PresetSourceContext source() const { return {midi, midi_tx, public_midi}; }
    PresetAdmitContext admit() const {
        return {synthesis, storage, storage_job, operation, banks, activity, config_revision};
    }
    PresetFinishContext finish() const {
        return {synthesis, storage, storage_job, residency, operation, public_midi,
                browser.session, banks.edit_active()};
    }
};

class PresetLifecycle {
public:
    enum class Phase : uint8_t {
        idle, mount, config_read, open, preview, check_save, confirm, capture, store, write, read, program_rename_read,
        project_metadata_read, morph_b_read, bank_name_read, bank_name_write, initialize_project, load_banks, prepare_sequence, rollback_sequence, stage_sound,
        prepare_engine, adoption, pattern_check, pattern_read, pattern_capture, pattern_write, pattern_delete
    };
    enum class BankSource : uint8_t { unchanged, candidate, original };
    enum class AuditionAction : uint8_t { none, listen, restore };
    enum class PatternOperation : uint8_t { none, preview, load, save, save_as, rename, erase, midi_launch };
    struct PatternSourceStatus {
        preset::CatalogAddress catalog{};
        bool linked{}, dirty{}, media_current{};
    };

    static constexpr uint32_t startup_duration_us = 3 * SLATE_MICROSECONDS_PER_SECOND;

    explicit PresetLifecycle(preset::Candidate& candidate) : candidate_(candidate) {}

    bool initialize(const SynthesisRuntime& synthesis, uint32_t started_us, PresetMorph* morph = nullptr);
    void service(uint32_t now_us, const PresetServiceContext& ctx);
    void finish(FatStatus result, const PresetFinishContext& ctx);
    void retire_startup(const PresetFinishContext& ctx, FatStatus result = FatStatus::stale);
    void apply_confirm_cancel(ConfirmCancel cancel, uint32_t now_us, const PresetFinishContext& ctx);
    FatStatus begin_bank_edit(WaveBankWork& banks, BankEditOwner owner, uint8_t timbre, uint32_t parameter,
                              slate_parameter_value value, uint32_t now_us, int8_t direction,
                              const MidiEditTarget& midi_source, const StorageActivitySources& activity,
                              const PresetFinishContext& ctx);
    void service_confirmation(uint32_t now_us, uint32_t config_revision, const PresetSourceContext& source,
                              const PresetFinishContext& ctx);
    void invalidate_confirmation(uint32_t now_us, uint32_t config_revision, const PresetSourceContext& source,
                                 const PresetFinishContext& ctx);
    void service_browser(uint32_t now_us, const PresetServiceContext& ctx);
    bool service_audition_restore(const PresetServiceContext& ctx);
    void restore_audition(const PresetFinishContext& ctx);
    void cancel_panel(const PresetFinishContext& ctx, uint32_t config_revision);
    void cancel_program_recall(const PresetFinishContext& ctx);
    void service_program_confirmation(uint32_t now_us, MidiService& midi, uint32_t config_revision,
                                      const PresetFinishContext& ctx);

    FatStatus admit(preset::Kind kind, uint8_t mask, preset::CatalogAddress address,
                    const PresetAdmitContext& ctx, bool wait_for_media = false);
    FatStatus save(preset::Kind kind, uint8_t timbre, preset::CatalogAddress address, const PresetAdmitContext& ctx);
    FatStatus recall_musical(preset::Kind kind, uint8_t timbre, preset::CatalogAddress address,
                             uint32_t now_us, bool confirmed, const PresetAdmitContext& admit_ctx,
                             const PresetFinishContext& finish_ctx);
    FatStatus recall(preset::Kind kind, uint8_t mask, preset::CatalogAddress address, uint32_t now_us,
                     bool confirmed, const MidiProgramSource& source, const PresetAdmitContext& admit_ctx,
                     const PresetFinishContext& finish_ctx);
    FatStatus start_recall(uint32_t now_us, const PresetAdmitContext& ctx);
    FatStatus start_audition_listen(uint32_t now_us, const PresetAdmitContext& ctx);
    FatStatus start_program_rename_read(uint32_t now_us, const PresetAdmitContext& ctx);
    FatStatus start_morph_load_b(uint8_t timbre, preset::CatalogAddress address, uint32_t now_us,
                                 const PresetAdmitContext& ctx);
    FatStatus start_check_save(uint32_t now_us, const PresetAdmitContext& ctx);
    FatStatus start_bank_name_read(uint8_t timbre, uint8_t bank, uint32_t now_us, const PresetAdmitContext& ctx);
    FatStatus start_bank_name_write(uint8_t timbre, uint8_t bank, uint32_t now_us, const PresetAdmitContext& ctx);
    FatStatus capture_snapshot(SynthesisRuntime& synthesis, const PresetOperation& operation,
                               const PanelBrowserState& browser, uint32_t config_revision);
    void begin_project_initialization(uint32_t now_us);
    void begin_bank_load(const PresetFinishContext& ctx);
    void begin_library_save_capture();
    void begin_confirm_wait();
    void begin_object_candidate(preset::Kind kind, uint8_t mask, const SynthesisRuntime& synthesis,
                                uint32_t media_epoch, uint32_t config_revision, uint32_t phrase_draft_revision);
    void prepare_project_init_job(uint8_t project, const SynthesisRuntime& synthesis,
                                  uint32_t media_epoch, uint32_t config_revision, uint32_t phrase_draft_revision);
    void prepare_portable_import(PublicObjectTransfer& object, uint8_t mask, const SynthesisRuntime& synthesis,
                                 uint32_t media_epoch, uint32_t config_revision, uint32_t phrase_draft_revision);
    void confirm_public_import(uint32_t now, uint32_t config_revision, MidiService& midi,
                               const MidiTransmit& midi_tx, const PresetFinishContext& ctx);
    void cancel_public_import(const PresetFinishContext& ctx);
    bool adoption_pending() const { return job_.phase == Phase::prepare_sequence || job_.phase == Phase::adoption; }
    void before_audio_render(uint32_t block_start_us, const PresetServiceContext& ctx);
    void cancel_active_confirm(const PresetFinishContext& ctx);

    FatStatus start_pattern_operation(PatternOperation operation, preset::Kind kind, uint8_t timbre,
                                      uint8_t resident_slot, preset::CatalogAddress catalog, const char* name,
                                      uint32_t now_us, bool confirmed, const StorageActivity& activity,
                                      uint32_t config_revision, const PresetFinishContext& ctx);
    FatStatus confirm_pattern_operation(bool accepted, uint32_t now_us, const PresetFinishContext& ctx);
    void service_pattern_operation(uint32_t now_us, const PresetServiceContext& ctx);
    struct ServiceGuards {
        uint8_t timbre;
        bool is_project, media_changed, phrase_draft_changed, superseded;
    };
    void service_startup(uint32_t now_us, const PresetServiceContext& ctx, const PresetFinishContext& finish_ctx,
                         const ServiceGuards& g);
    void service_save(uint32_t now_us, const PresetServiceContext& ctx, const PresetFinishContext& finish_ctx,
                      const ServiceGuards& g);
    void service_read(const PresetServiceContext& ctx, const PresetFinishContext& finish_ctx, const ServiceGuards& g);
    void service_recall(uint32_t now_us, const PresetServiceContext& ctx, const PresetFinishContext& finish_ctx,
                        const ServiceGuards& g);
    void service_idle(uint32_t now_us, const PresetServiceContext& ctx);
    void mark_saved(bool whole_project, bool programs);
    bool pattern_source_status(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre,
                               uint8_t resident_slot, uint32_t media_epoch, PatternSourceStatus& status) const;
    void clear_pattern_source_relation(preset::Kind kind, uint8_t timbre, uint8_t resident_slot);
    void clear_pattern_source_relations();
    static uint8_t pattern_resident_count(preset::Kind kind);
    static bool valid_pattern_resident(preset::Kind kind, uint8_t timbre, uint8_t resident_slot);
    bool pattern_revision(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre,
                          uint8_t resident_slot, PatternRevision& revision) const;
    bool capture_pattern(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre, uint8_t resident_slot);
    bool pattern_current(const SynthesisRuntime& synthesis, const PublicMidi::PatternTarget& resident) const {
        PatternRevision current{};
        return pattern_revision(synthesis, resident.kind, resident.timbre, resident.slot, current) &&
               current.incarnation == resident.incarnation && current.revision == resident.revision;
    }
    bool current_pattern_revision(const SynthesisRuntime& synthesis, uint8_t timbre, uint8_t resident_slot) const;

    bool accept_program_message(const slate_midi_event& event, const PresetServiceContext& ctx);
    void service_midi_recalls(uint32_t now_us, const PresetServiceContext& ctx);
    void reset_program_source(uint8_t port, uint32_t generation);
    MidiBankSelection bank_selection(const SynthesisRuntime& synthesis, slate_midi_port port, uint8_t channel) const {
        return recalls_.bank_selection(synthesis, port, channel);
    }

    bool config_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value, bool write);
    void keep_audition(PresetOperation& operation, WavetableResidency& residency, SynthesisRuntime& synthesis);
    void restore_original_name(PresetOperation& operation, uint8_t timbre);

    bool active() const { return job_.phase != Phase::idle; }
    bool has_pending_project_reads() const { return pending_project_b_mask_ || pending_metadata_mask_; }
    Phase phase() const { return job_.phase; }
    preset::Kind kind() const { return job_.kind; }
    uint8_t mask() const { return job_.mask; }
    FatStatus result() const { return job_.result; }
    bool startup_active() const { return startup_.active; }
    bool startup_expired(uint32_t now_us) const { return elapsed(now_us, startup_.started_us, startup_duration_us); }
    uint8_t active_project() const { return active_project_; }
    uint32_t program_generation(uint8_t port) const { return recalls_.generation(port); }
    const preset::ProgramName& sound_name(uint8_t timbre) const { return sound_names_[timbre]; }
    preset::CatalogAddress program_address(uint8_t timbre) const { return program_addresses_[timbre]; }
    const preset::Candidate& candidate() const { return candidate_; }
    bool initialize_candidate(preset::Kind kind, EngineId engine = default_engine) {
        return preset::initialize_candidate(candidate_, kind, engine);
    }
    preset::Result begin_candidate_decode(preset::Codec& codec, preset::Kind kind, uint16_t size) {
        return codec.begin_read({kind, preset::Frame::portable, 0}, size, candidate_);
    }
    enum class ConfigTransfer : uint8_t { none, capture, restore };
    ConfigTransfer config_transfer() const { return config_transfer_; }
    void complete_config_transfer() {
        job_.config_transferred = true;
        config_transfer_ = ConfigTransfer::none;
    }
    bool config_dirty(uint32_t config_revision) const { return saved_config_revision_ != config_revision; }
    void mark_config_saved(uint32_t revision) { saved_config_revision_ = revision; }
    template <typename Setting> bool visit_config_step(Setting&& setting) {
        constexpr uint8_t shared_count = sizeof(preset::config_shared) / sizeof(*preset::config_shared);
        constexpr uint8_t timbre_field_count = sizeof(preset::config_timbre) / sizeof(*preset::config_timbre);
        constexpr uint8_t field_count = shared_count + timbre_count * timbre_field_count;
        const uint8_t end = config_transfer_cursor_ + config_transfer_fields_per_slice < field_count ?
            static_cast<uint8_t>(config_transfer_cursor_ + config_transfer_fields_per_slice) : field_count;
        for (; config_transfer_cursor_ < end; ++config_transfer_cursor_) {
            if (config_transfer_cursor_ < shared_count) {
                const auto& field = preset::config_shared[config_transfer_cursor_];
                setting(preset::shared_target, field.parameter, candidate_.config_common[field.index]);
                continue;
            }
            const uint8_t local = config_transfer_cursor_ - shared_count;
            const uint8_t timbre = local / timbre_field_count;
            const auto& field = preset::config_timbre[local % timbre_field_count];
            setting(timbre, field.parameter, candidate_.config_part[timbre][field.index]);
        }
        if (config_transfer_cursor_ < field_count) return false;
        config_transfer_cursor_ = 0;
        return true;
    }
    FatStatus recall_candidate(PresetStorageWorkspace& workspace, StorageWorkspaceOwner owner, Fat32& fs,
                               uint32_t epoch, preset::Kind kind, uint16_t slot, uint32_t now_us,
                               uint8_t project, uint8_t bank) {
        return workspace.recall(owner, fs, epoch, kind, slot, now_us, candidate_, project, bank);
    }
    bool dirty(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t mask,
               const MusicalRevision& current) const;
    bool musical_dirty(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre = 0) const;
    bool needs_confirmation(const SynthesisRuntime& synthesis, const PresetOperation& operation) const;
    bool revision_current(const SynthesisRuntime& synthesis, uint32_t config_revision, bool recalling = false) const;
    bool writing_started(const Fat32& storage) const {
        return (job_.phase == Phase::write || job_.phase == Phase::bank_name_write) && storage.write_started();
    }
    bool midi_recalls_empty() const { return recalls_.empty(); }
    uint32_t queued_recalls() const { return recalls_.size(); }
    uint8_t staged_acid_payloads() const { return job_.acid_payload_staged; }
    uint32_t panel_media_epoch() const { return panel_media_epoch_; }
    void set_panel_media_epoch(uint32_t epoch) { panel_media_epoch_ = epoch; }
    bool fill_pattern_panel_status(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre,
                                   uint8_t resident_slot, uint32_t media_epoch, PatternPanelStatus& status) const;
    FatStatus handle_pattern_panel_request(const PatternPanelRequest& request, uint32_t now_us,
                                           const StorageActivity& activity, uint32_t config_revision,
                                           const PresetFinishContext& ctx);
    bool fenced_project(const SynthesisRuntime& synthesis) const;
    bool handle_panel_confirm_event(const slate_panel_event& event, uint32_t now_us, uint32_t config_revision,
                                    MidiService& midi, const MidiTransmit& midi_tx,
                                    const PresetFinishContext& ctx);
    ConfirmContext confirm_context(const SynthesisRuntime& synthesis, const Fat32& storage,
                                   const PresetOperation& operation, const PresetSourceContext& source,
                                   uint32_t config_revision) const;
    StorageActivity live_activity(const PresetAdmitContext& ctx) const;
    StorageActivity storage_activity(const PresetOperation& operation, bool object_active, bool catalog_active,
                                     bool storage_job_active, bool bank_edit_active, bool panel_confirming,
                                     bool fixture_active) const;
    bool audition_restore_needed(const PresetOperation& operation, const PresetSourceContext& source,
                                 uint32_t media_epoch, bool panel_browsing) const;
    bool hold_audition(uint8_t timbre, SynthesisRuntime& synthesis, PresetOperation& operation,
                       WavetableResidency& residency, uint32_t media_epoch);
    bool sequencer_busy() const { return active() && !startup_.active; }
    preset::CatalogAddress job_catalog() const {
        return {job_.bank, static_cast<uint8_t>(job_.slot)};
    }
#if defined(SLATE_TIMING)
    void startup_telemetry(uint32_t& elapsed_us, FatStatus& config, FatStatus& result) const {
        elapsed_us = startup_.elapsed_us;
        config = startup_.config;
        result = startup_.result;
    }
    void diagnostic_program_state(FatStatus panel_status, FatStatus& status, uint8_t& project,
                                  uint16_t& slot, uint8_t& mask) const {
        status = job_.source.port < SLATE_MIDI_PORT_COUNT ? job_.result : panel_status;
        project = job_.project;
        slot = job_.slot;
        mask = job_.mask;
    }
#endif

    const preset::ProgramName& panel_save_name(bool program_known, preset::CatalogAddress highlighted,
                                               const preset::ProgramName& program_name, uint8_t timbre) const;
private:
    void finish_public_import(FatStatus result, const PresetFinishContext& ctx);
    bool public_object_current(uint32_t now_us, MidiService& midi, const MidiTransmit& midi_tx) const;
    struct PatternLink {
        preset::CatalogAddress catalog;
        uint32_t record_crc, epoch;
        PatternRevision revision;
    };
    struct Job {
        MusicalRevision revision;
        MidiProgramSource source;
        uint32_t epoch, queued_us, panel_session, config_revision, phrase_draft_revision, pattern_expected_crc;
        uint16_t slot;
        uint8_t project, bank;
        preset::Kind kind;
        PatternRevision pattern_revision;
        uint8_t mask, next_timbre;
        uint8_t acid_payload_cursor, acid_payload_staged, initialized_parts;
        uint8_t pattern_resident_slot;
        Phase phase;
        AuditionAction audition;
        PatternOperation pattern_operation;
        preset::PatternName pattern_name;
        BankSource banks;
        PublicObjectTransfer* transfer;
        uint64_t bank_request;
        bool banks_requested, acid_sequence_committed, pattern_confirmed, config_transferred, morph_project_restore,
            morph_result;
        FatStatus result, rollback_result;
    };
    struct StartupState {
        uint32_t started_us{};
        bool active{};
        bool media_seen{};
#if defined(SLATE_TIMING)
        uint32_t elapsed_us{};
        FatStatus config{}, result{};
#endif
    };

    static bool linked_to(const PatternLink& link, uint8_t resident_slot) {
        return link.catalog.linked() && link.revision.slot == resident_slot;
    }
    PatternLink& pattern_link(preset::Kind kind, uint8_t timbre);
    const PatternLink& pattern_link(preset::Kind kind, uint8_t timbre) const;
    void link_pattern(preset::Kind kind, uint8_t timbre, const PatternRevision& revision);
    uint32_t candidate_pattern_crc(preset::Kind kind) const;

    void initialize_job(preset::Kind kind, uint8_t mask, const SynthesisRuntime& synthesis,
                        uint32_t media_epoch, uint32_t config_revision, uint32_t phrase_draft_revision);
    void reset_job(preset::Kind kind, uint8_t mask, const SynthesisRuntime& synthesis,
                   uint32_t media_epoch, uint32_t config_revision, uint32_t phrase_draft_revision);
    FatStatus open(uint32_t now_us, Fat32& storage, PresetStorageWorkspace& storage_job);
    const preset::Sound& job_sound(uint8_t timbre) const;
    bool job_engines_compatible(const SynthesisRuntime& synthesis, uint8_t timbre) const;
    void service_bank_load(uint32_t now_us, const PresetFinishContext& ctx);
    const WavetableSet* staged_banks(const Fat32& storage, const WavetableResidency& residency) const;
    void publish_staged_banks(const PresetFinishContext& ctx);
    bool step_adoption(uint32_t now_us, const PresetFinishContext& ctx);
    bool panel_preset_current(uint32_t panel_session) const;
    void queue_midi_recall(const MidiRecallEntry& entry, PresetOperation& operation);

    void set_active_project(uint8_t project);
    bool program_source_current(const SynthesisRuntime& synthesis, const Fat32& storage,
                                const PresetOperation& operation, MidiService& midi);
    FatStatus begin_midi_pattern_recall(const MidiRecallEntry& entry, uint32_t now_us,
                                        const PresetAdmitContext& admit_ctx,
                                        const PresetFinishContext& finish_ctx);
    void dispatch_midi_recall(MidiRecallEntry& entry, uint32_t now_us, const PresetServiceContext& ctx);
    bool active_midi_recall() const { return active() && job_.source.port < SLATE_MIDI_PORT_COUNT; }
    void report_program_change(PresetOperation& operation, FatStatus status) const;

    preset::Candidate& candidate_;
    Job job_{};
    static constexpr uint8_t config_transfer_fields_per_slice = 8;
    ConfigTransfer config_transfer_{};
    uint8_t config_transfer_cursor_{};
    uint32_t saved_config_revision_{};
    StartupState startup_{};
    uint16_t startup_project_{};
    uint8_t active_project_{};
    MidiRecall recalls_{};
    MusicalRevision saved_project_{};
    uint64_t saved_programs_[timbre_count]{};
    uint64_t saved_project_a_[timbre_count]{};
    uint64_t saved_project_morph_[timbre_count]{};
    uint8_t pending_project_b_mask_{};
    bool interrupt_metadata_read(const PresetAdmitContext& ctx);
    uint8_t pending_metadata_mask_{};
    uint32_t metadata_epoch_{};
    PresetMorph* morph_{};
    preset::ProgramName sound_names_[timbre_count]{};
    preset::CatalogAddress program_addresses_[timbre_count]{preset::initial_program_address,
                                                            preset::initial_program_address};
    uint32_t panel_media_epoch_{};
    PatternLink pattern_links_[preset::pattern_kind_count][timbre_count]{};
};
}
#endif
