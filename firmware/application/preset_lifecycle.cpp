/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "preset_lifecycle.h"
#include "elapsed_time.h"
#include "reset_contract.h"
#include "storage_activity_sources.h"
#include "synthesis_runtime.h"
#include "timebase.h"
#include <cstring>

namespace slate {
namespace {
void report_entry(PresetOperation& operation, FatStatus status, const MidiRecallEntry& entry) {
    operation.report_program_change(status, entry.kind, entry.slot, entry.mask, entry.bank);
}

bool project_scope(preset::Kind kind) { return kind == preset::Kind::project; }
bool project_has_pending_phrase(const SequencerRuntime& linear) {
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if (linear.pending(timbre)) return true;
    return false;
}
using preset::config_slot;
using preset::project_record_slot;
constexpr auto init_project_slot = SLATE_PARAMETER_PRESET_STARTUP_PROJECT_DEFAULT_STARTUP;
static_assert(sizeof(preset::midi_ports) / sizeof(preset::midi_ports[0]) == SLATE_MIDI_PORT_COUNT);

bool valid_musical_selection(preset::Kind kind, uint8_t mask, preset::CatalogAddress address) {
    const bool is_project = project_scope(kind);
    return (is_project ? mask == all_timbres_mask :
            kind == preset::Kind::program && mask && (mask & ~all_timbres_mask) == 0) &&
           address.bank < (is_project ? 1 : preset::bank_count) &&
           address.slot != 0 && address.slot <= (is_project ? preset::project_count : preset::slot_max);
}

uint8_t preset_targets(preset::Kind kind, uint8_t timbre) {
    if (project_scope(kind)) return all_timbres_mask;
    return timbre < timbre_count ? timbre_bit(timbre) : 0;
}

bool capture_sound(const SynthesisRuntime& synthesis, const PresetMorph* morph, uint8_t timbre, preset::Sound& sound,
                   bool morph_result) {
    const auto& active = *synthesis.active_controls(timbre);
    const auto engine = synthesis.bound_engine(timbre);
    const auto* layout = generated_parameter_layout_for_engine(engine);
    if (layout == nullptr || !active.compatible_with(engine, layout)) return false;
    if (morph != nullptr && morph->active_for_audio(timbre) && morph->authored_a(timbre).engine == engine) {
        sound = morph->authored_a(timbre);
        return !morph_result || morph->blend_at_target(timbre, sound.values);
    }
    sound.engine = engine;
    for (uint16_t i = 0; i < layout->count; ++i) sound.values[i] = active.values[i];
    return true;
}

bool owns_banks(EngineId engine) { return engine_bank_fields(engine).count != 0; }

bool valid_project_part(const SynthesisRuntime& synthesis, const preset::Candidate& candidate, uint8_t timbre) {
    preset::CatalogAddress address{};
    return synthesis.sequencer().can_publish_phrase(timbre, candidate.phrases[timbre]) &&
           preset::read_program_address(candidate, timbre, address);
}
}

bool PresetLifecycle::initialize(const SynthesisRuntime& synthesis, uint32_t started_us, PresetMorph* morph) {
    if (!preset::initialize_candidate(candidate_, preset::Kind::config)) return false;
    morph_ = morph;
    pending_project_b_mask_ = pending_metadata_mask_ = 0;
    job_ = {};
    clear_pattern_source_relations();
    startup_ = {};
    startup_.started_us = started_us;
    startup_.active = true;
    job_.phase = Phase::mount;
    job_.result = FatStatus::pending;
#if defined(SLATE_TIMING)
    startup_.result = FatStatus::pending;
#endif
    saved_project_ = synthesis.musical_revision();
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        const uint64_t a_rev = morph_ != nullptr ?
            morph_->effective_a_revision(timbre, saved_project_.sound[timbre]) : saved_project_.sound[timbre];
        saved_programs_[timbre] = a_rev;
        saved_project_a_[timbre] = a_rev;
        saved_project_morph_[timbre] = morph_ != nullptr ? morph_->morph_revision(timbre) : 0;
    }
    return true;
}

bool PresetLifecycle::config_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value, bool write) {
    const auto transfer = [&](auto& setting) {
        if (write) setting = value.discrete;
        else value.discrete = setting;
        return true;
    };
    switch (parameter) {
    case SLATE_PARAMETER_PRESET_STARTUP_PROJECT: return transfer(startup_project_);
    case SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE:
    case SLATE_PARAMETER_MIDI_PATTERN_RECEIVE: {
        if (timbre >= timbre_count) return false;
        const bool program_recall = parameter == SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE;
        const bool matching_kind = program_recall ? job_.kind == preset::Kind::program : preset::pattern_kind(job_.kind);
        if (write && recalls_.receives(program_recall, timbre) && value.discrete == 0 && matching_kind &&
            job_.source.port < SLATE_MIDI_PORT_COUNT && (job_.mask & timbre_bit(timbre)) != 0) {
            if (program_recall) job_.source.revoked = true;
            else job_.mask &= static_cast<uint8_t>(~timbre_bit(timbre));
        }
        return recalls_.receive_setting(timbre, parameter, value, write);
    }
    default: return false;
    }
}

bool PresetLifecycle::musical_dirty(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre) const {
    return dirty(synthesis, kind, preset_targets(kind, timbre),
                 synthesis.musical_revision());
}

bool PresetLifecycle::dirty(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t mask,
                            const MusicalRevision& current) const {
    if (project_scope(kind)) {
        const auto& linear = synthesis.sequencer();
        if (project_has_pending_phrase(linear)) return true;
        MusicalRevision adjusted = current;
        MusicalRevision saved_adjusted = saved_project_;
        if (morph_ != nullptr) {
            for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
                if (saved_project_morph_[timbre] != morph_->morph_revision(timbre)) return true;
                adjusted.sound[timbre] = morph_->effective_a_revision(timbre, current.sound[timbre]);
                saved_adjusted.sound[timbre] = saved_project_a_[timbre];
            }
        }
        return !saved_adjusted.matches(adjusted, all_timbres_mask, true);
    }
    if (kind == preset::Kind::program)
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
            if ((mask & timbre_bit(timbre)) != 0) {
                const uint64_t current_rev = morph_ != nullptr ?
                    morph_->effective_a_revision(timbre, current.sound[timbre]) : current.sound[timbre];
                if (saved_programs_[timbre] != current_rev || current.binding[timbre] == 0) return true;
            }
    return false;
}

FatStatus PresetLifecycle::admit(preset::Kind kind, uint8_t mask, preset::CatalogAddress address,
                                 const PresetAdmitContext& ctx, bool wait_for_media) {
    if (!StorageArbiter::admits(StorageClass::preset_job, live_activity(ctx))) return FatStatus::busy;
    ctx.banks.cancel_browse(ctx.storage);
    const bool config = kind == preset::Kind::config;
    if (config ? address.slot != config_slot : !valid_musical_selection(kind, mask, address))
        return FatStatus::range;
    const auto status = ctx.storage.availability(ctx.storage.epoch());
    if (status != FatStatus::ready && !(wait_for_media && status == FatStatus::busy)) return status;
    initialize_job(kind, mask, ctx.synthesis, ctx.storage.epoch(), ctx.config_revision,
                   ctx.operation.phrase_draft_revision());
    job_.slot = project_scope(kind) ? project_record_slot : address.slot;
    job_.bank = address.bank;
    job_.project = project_scope(kind) ? static_cast<uint8_t>(address.slot - 1) : active_project_;
    return FatStatus::ready;
}

void PresetLifecycle::initialize_job(preset::Kind kind, uint8_t mask, const SynthesisRuntime& synthesis,
                                     uint32_t media_epoch, uint32_t config_revision, uint32_t phrase_draft_revision) {
    if (project_scope(kind)) pending_project_b_mask_ = 0;
    candidate_.select_scope(kind);
    reset_job(kind, mask, synthesis, media_epoch, config_revision, phrase_draft_revision);
}

void PresetLifecycle::reset_job(preset::Kind kind, uint8_t mask, const SynthesisRuntime& synthesis,
                                uint32_t media_epoch, uint32_t config_revision, uint32_t phrase_draft_revision) {
    job_ = {};
    job_.kind = kind;
    job_.epoch = media_epoch;
    job_.queued_us = slate_platform_time_us();
    job_.config_revision = config_revision;
    job_.phrase_draft_revision = phrase_draft_revision;
    if (kind != preset::Kind::config) {
        job_.mask = mask;
        job_.next_timbre = static_cast<uint8_t>(__builtin_ctz(mask));
        job_.revision = synthesis.musical_revision();
    }
}

void PresetLifecycle::begin_object_candidate(preset::Kind kind, uint8_t mask, const SynthesisRuntime& synthesis,
                                             uint32_t media_epoch, uint32_t config_revision,
                                             uint32_t phrase_draft_revision) {
    initialize_job(kind, mask, synthesis, media_epoch, config_revision, phrase_draft_revision);
}

void PresetLifecycle::prepare_project_init_job(uint8_t project, const SynthesisRuntime& synthesis,
                                               uint32_t media_epoch, uint32_t config_revision,
                                               uint32_t phrase_draft_revision) {
    initialize_job(preset::Kind::project, all_timbres_mask, synthesis, media_epoch, config_revision,
                   phrase_draft_revision);
    job_.slot = project_record_slot;
    job_.project = project;
}

void PresetLifecycle::prepare_portable_import(PublicObjectTransfer& object, uint8_t mask, const SynthesisRuntime& synthesis,
                                              uint32_t media_epoch, uint32_t config_revision,
                                              uint32_t phrase_draft_revision) {
    reset_job(preset::Kind::program, mask, synthesis, media_epoch, config_revision, phrase_draft_revision);
    job_.transfer = &object;
}

bool PresetLifecycle::interrupt_metadata_read(const PresetAdmitContext& ctx) {
    if (job_.phase == Phase::project_metadata_read) pending_metadata_mask_ |= job_.mask;
    else if (job_.phase != Phase::bank_name_read) return false;
    ctx.storage_job.cancel_unwritten(StorageWorkspaceOwner::lifecycle, ctx.storage);
    ctx.storage_job.release(StorageWorkspaceOwner::lifecycle);
    job_.phase = Phase::idle;
    job_.result = FatStatus::ready;
    return true;
}

FatStatus PresetLifecycle::save(preset::Kind kind, uint8_t timbre, preset::CatalogAddress address,
                                const PresetAdmitContext& ctx) {
    const bool interrupted = interrupt_metadata_read(ctx);
    const uint8_t target_mask = kind == preset::Kind::config ? 0 : preset_targets(kind, timbre);
    if (!StorageArbiter::admits(StorageClass::preset_save, live_activity(ctx), target_mask))
        return FatStatus::busy;
    const auto admission = admit(kind, preset_targets(kind, timbre), address, ctx, interrupted || ctx.banks.browsing());
    if (admission != FatStatus::ready) return admission;
    if (kind != preset::Kind::project && !preset::initialize_candidate(candidate_, kind))
        return FatStatus::recall_fault;
    job_.phase = Phase::capture;
    return job_.result = FatStatus::pending;
}

FatStatus PresetLifecycle::recall_musical(preset::Kind kind, uint8_t timbre, preset::CatalogAddress address,
                                          uint32_t now_us, bool confirmed, const PresetAdmitContext& admit_ctx,
                                          const PresetFinishContext& finish_ctx) {
    return recall(kind, preset_targets(kind, timbre), address, now_us, confirmed, {}, admit_ctx, finish_ctx);
}

FatStatus PresetLifecycle::recall(preset::Kind kind, uint8_t mask, preset::CatalogAddress address,
                                  uint32_t now_us, bool confirmed, const MidiProgramSource& source,
                                  const PresetAdmitContext& admit_ctx, const PresetFinishContext& finish_ctx) {
    const bool interrupted = interrupt_metadata_read(admit_ctx);
    if (!StorageArbiter::admits(StorageClass::preset_recall, live_activity(admit_ctx), mask))
        return FatStatus::busy;
    if (startup_.active && project_scope(job_.kind) &&
        (job_.phase == Phase::adoption || admit_ctx.synthesis.project_candidate_fenced(candidate_)))
        return FatStatus::busy;
    if (!valid_musical_selection(kind, mask, address)) return FatStatus::range;
    // Startup work and a bank browse leave at most one sector in flight, which the recall waits for.
    const bool takeover = interrupted || startup_.active || admit_ctx.banks.browsing();
    retire_startup(finish_ctx);
    const auto admission = admit(kind, mask, address, admit_ctx, takeover);
    if (admission != FatStatus::ready) return admission;
    job_.source = source;
    if (!confirmed && needs_confirmation(admit_ctx.synthesis, admit_ctx.operation)) return FatStatus::confirmation;
    return start_recall(now_us, admit_ctx);
}

bool PresetLifecycle::needs_confirmation(const SynthesisRuntime& synthesis, const PresetOperation& operation) const {
    const auto& linear = synthesis.sequencer();
    const auto capture = linear.capture_owner();
    return dirty(synthesis, job_.kind, job_.mask, job_.revision) ||
        (capture != SequencerRuntime::no_capture_owner && (job_.mask & timbre_bit(capture)) != 0) ||
        (project_scope(job_.kind) &&
         (linear.pending(0) || linear.pending(timbre_count - 1) || operation.phrase_draft_dirty()));
}

FatStatus PresetLifecycle::start_recall(uint32_t now_us, const PresetAdmitContext& ctx) {
    job_.queued_us = now_us;
    if (ctx.storage.availability(job_.epoch) == FatStatus::busy) {
        job_.phase = Phase::open;
        return job_.result = FatStatus::pending;
    }
    return open(now_us, ctx.storage, ctx.storage_job);
}

FatStatus PresetLifecycle::start_audition_listen(uint32_t now_us, const PresetAdmitContext& ctx) {
    const auto res = ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch,
                                            preset::Kind::program, job_.slot, now_us, candidate_,
                                            job_.project, job_.bank);
    if (res == FatStatus::pending) {
        job_.audition = AuditionAction::listen;
        job_.phase = Phase::read;
        job_.result = res;
    }
    return res;
}

FatStatus PresetLifecycle::start_program_rename_read(uint32_t now_us, const PresetAdmitContext& ctx) {
    const auto res = ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch,
                                            preset::Kind::program, job_.slot, now_us, candidate_,
                                            job_.project, job_.bank);
    if (res == FatStatus::pending) {
        job_.phase = Phase::program_rename_read;
        job_.result = res;
    }
    return res;
}

FatStatus PresetLifecycle::start_morph_load_b(uint8_t timbre, preset::CatalogAddress address, uint32_t now_us,
                                              const PresetAdmitContext& ctx) {
    if (timbre >= timbre_count) return FatStatus::range;
    const auto admitted = admit(preset::Kind::program, timbre_bit(timbre), address, ctx);
    if (admitted != FatStatus::ready) return admitted;
    const auto res = ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch,
                                            preset::Kind::program, job_.slot, now_us, candidate_,
                                            job_.project, job_.bank);
    if (res == FatStatus::pending) {
        job_.phase = Phase::morph_b_read;
        job_.result = res;
    } else {
        ctx.storage_job.release(StorageWorkspaceOwner::lifecycle);
        job_.phase = Phase::idle;
    }
    return res;
}

FatStatus PresetLifecycle::start_bank_name_read(uint8_t timbre, uint8_t bank, uint32_t now_us,
                                                const PresetAdmitContext& ctx) {
    const auto admitted = admit(preset::Kind::program, timbre_bit(timbre), {bank, 1}, ctx);
    if (admitted != FatStatus::ready) return admitted;
    job_.kind = preset::Kind::bank_name;
    job_.slot = preset::bank_name_slot;
    const auto res = ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch, job_.kind,
                                            job_.slot, now_us, candidate_, job_.project, job_.bank);
    if (res == FatStatus::pending) {
        job_.phase = Phase::bank_name_read;
        job_.result = res;
    } else {
        ctx.storage_job.release(StorageWorkspaceOwner::lifecycle);
    }
    return res;
}

FatStatus PresetLifecycle::start_bank_name_write(uint8_t timbre, uint8_t bank, uint32_t now_us,
                                                 const PresetAdmitContext& ctx) {
    if (!StorageArbiter::admits(StorageClass::preset_save, live_activity(ctx), timbre_bit(timbre)))
        return FatStatus::busy;
    const auto admitted = admit(preset::Kind::program, timbre_bit(timbre), {bank, 1}, ctx);
    if (admitted != FatStatus::ready) return admitted;
    job_.kind = preset::Kind::bank_name;
    job_.slot = preset::bank_name_slot;
    candidate_.name = ctx.operation.save_name();
    const auto res = ctx.storage_job.save(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch, job_.kind,
                                          job_.slot, now_us, candidate_, job_.project, job_.bank);
    if (res == FatStatus::pending) {
        job_.phase = Phase::bank_name_write;
        job_.result = res;
    }
    return res;
}

FatStatus PresetLifecycle::start_check_save(uint32_t now_us, const PresetAdmitContext& ctx) {
    const auto res = ctx.storage_job.check_slot(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch,
                                                job_.kind, job_.slot, now_us, job_.project, job_.bank);
    if (res == FatStatus::pending) {
        job_.phase = Phase::check_save;
        job_.result = res;
    }
    return res;
}

void PresetLifecycle::set_active_project(uint8_t project) {
    active_project_ = project;
    recalls_.reset_project();
    if (job_.source.port < SLATE_MIDI_PORT_COUNT) job_.source.revoked = true;
}

void PresetLifecycle::reset_program_source(uint8_t port, uint32_t generation) {
    if (port >= SLATE_MIDI_PORT_COUNT) return;
    recalls_.reset_source(port, generation);
    if (job_.source.port == port) job_.source.revoked = true;
}

void PresetLifecycle::queue_midi_recall(const MidiRecallEntry& entry, PresetOperation& operation) {
    if (!recalls_.queue(entry))
        report_entry(operation, FatStatus::busy, entry);
}

bool PresetLifecycle::accept_program_message(const slate_midi_event& event, const PresetServiceContext& ctx) {
    if (!MidiRecall::selects(event)) return false;
    if (!recalls_.port_current(event.port, event.generation)) reset_program_source(event.port, event.generation);
    MidiRecallEntry entry{};
    if (recalls_.decode(event, ctx.synthesis, active_project_, ctx.storage.epoch(), entry) != MidiRecall::Decoded::recall)
        return true;
    const auto finish_ctx = ctx.finish();
    if (job_.phase == Phase::confirm) {
        report_entry(ctx.operation, FatStatus::busy, entry);
        return true;
    }
    if (startup_.active) {
        if (!(job_.phase == Phase::adoption && ctx.synthesis.project_candidate_fenced(candidate_))) retire_startup(finish_ctx);
        if (startup_.active) {
            report_entry(ctx.operation, FatStatus::busy, entry);
            return true;
        }
        if (ctx.storage_job.active()) { queue_midi_recall(entry, ctx.operation); return true; }
    }
    if (ctx.banks.edit_active() || ctx.banks.browsing()) {
        ctx.banks.cancel_browse(ctx.storage);
        queue_midi_recall(entry, ctx.operation);
        return true;
    }
    if (!StorageArbiter::admits(StorageClass::midi_recall, live_activity(ctx.admit()))) {
        if (active_midi_recall()) { queue_midi_recall(entry, ctx.operation); return true; }
        report_entry(ctx.operation, FatStatus::busy, entry);
        return true;
    }
    if (!recalls_.empty()) { queue_midi_recall(entry, ctx.operation); return true; }
    dispatch_midi_recall(entry, slate_platform_time_us(), ctx);
    return true;
}

void PresetLifecycle::dispatch_midi_recall(MidiRecallEntry& entry, uint32_t now_us, const PresetServiceContext& ctx) {
    if (!recalls_.source_current(entry, active_project_, ctx.storage.epoch(), ctx.midi, ctx.synthesis)) return;
    if (!StorageArbiter::admits(StorageClass::midi_recall, live_activity(ctx.admit()))) {
        report_entry(ctx.operation, FatStatus::busy, entry);
        return;
    }
    const auto finish_ctx = ctx.finish();
    const auto result = entry.kind == preset::Kind::program ?
        recall(entry.kind, entry.mask, {entry.bank, entry.slot}, now_us, false, entry.source,
               ctx.admit(), finish_ctx) :
        begin_midi_pattern_recall(entry, now_us, ctx.admit(), finish_ctx);
    if (result == FatStatus::confirmation) {
        job_.phase = Phase::confirm;
        job_.result = result;
    }
    if (result == FatStatus::pending || result == FatStatus::confirmation)
        report_program_change(ctx.operation, result);
    else if (active_midi_recall()) finish(result, finish_ctx);
    else report_entry(ctx.operation, result, entry);
}

FatStatus PresetLifecycle::begin_midi_pattern_recall(const MidiRecallEntry& entry, uint32_t now_us,
                                                     const PresetAdmitContext& admit_ctx,
                                                     const PresetFinishContext& finish_ctx) {
    if (!preset::pattern_kind(entry.kind) || entry.slot == 0 ||
        entry.slot > preset::slot_max || entry.bank >= preset::bank_count || entry.mask == 0) return FatStatus::range;
    if (!StorageArbiter::admits(StorageClass::midi_recall, live_activity(admit_ctx), entry.mask))
        return FatStatus::busy;
    const auto available = admit_ctx.storage.availability(entry.epoch);
    if (available != FatStatus::ready) return available;

    initialize_job(entry.kind, entry.mask, admit_ctx.synthesis, admit_ctx.storage.epoch(),
                   admit_ctx.config_revision, admit_ctx.operation.phrase_draft_revision());
    job_.source = entry.source;
    job_.epoch = entry.epoch;
    job_.project = active_project_;
    job_.slot = entry.slot;
    job_.bank = entry.bank;
    job_.pattern_operation = PatternOperation::midi_launch;
    job_.pattern_resident_slot = UINT8_MAX;
    job_.queued_us = now_us;
    if (!preset::initialize_candidate(candidate_, entry.kind)) {
        job_.pattern_operation = PatternOperation::none;
        job_.phase = Phase::idle;
        return FatStatus::recall_fault;
    }
    const auto result = admit_ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, admit_ctx.storage, job_.epoch,
                                                     job_.kind, job_.slot, now_us, candidate_, job_.project, job_.bank);
    if (result == FatStatus::pending) job_.phase = Phase::pattern_read;
    job_.result = result;
    if (result != FatStatus::pending) finish(result, finish_ctx);
    admit_ctx.operation.mark_status_dirty();
    return result;
}

bool PresetLifecycle::program_source_current(const SynthesisRuntime& synthesis, const Fat32& storage,
                                             const PresetOperation& operation, MidiService& midi) {
    if (job_.source.port == SLATE_MIDI_PORT_COUNT) return true;
    if (project_scope(job_.kind) && job_.phrase_draft_revision != operation.phrase_draft_revision()) return false;
    MidiRecallEntry entry{job_.source, job_.epoch, job_.kind, job_.mask, job_.bank, static_cast<uint8_t>(job_.slot)};
    if (!recalls_.source_current(entry, active_project_, storage.epoch(), midi, synthesis))
        return false;
    if (job_.kind == preset::Kind::program) return job_.mask == entry.mask;
    job_.mask = entry.mask;
    return true;
}

void PresetLifecycle::report_program_change(PresetOperation& operation, FatStatus status) const {
    operation.report_program_change(status, job_.kind, job_.slot, job_.mask, job_.bank);
}

void PresetLifecycle::service_program_confirmation(uint32_t now_us, MidiService& midi, uint32_t config_revision,
                                                   const PresetFinishContext& ctx) {
    if (!program_source_current(ctx.synthesis, ctx.storage, ctx.operation, midi) ||
        job_.epoch != ctx.storage.epoch() || !revision_current(ctx.synthesis, config_revision, true))
        return finish(FatStatus::stale, ctx);
    job_.queued_us = now_us;
    const auto result = ctx.storage.availability(job_.epoch) == FatStatus::busy ?
        (job_.phase = Phase::open, job_.result = FatStatus::pending) :
        open(now_us, ctx.storage, ctx.storage_job);
    if (result == FatStatus::pending) report_program_change(ctx.operation, result);
    else finish(result, ctx);
}

void PresetLifecycle::service_midi_recalls(uint32_t now_us, const PresetServiceContext& ctx) {
    const auto activity = live_activity(ctx.admit());
    if (recalls_.empty() || activity.preset || startup_.active || activity.storage_job ||
        activity.bank_edit || ctx.storage.availability(ctx.storage.epoch()) == FatStatus::busy) return;
    MidiRecallEntry entry{};
    if (!recalls_.take(entry)) return;
    dispatch_midi_recall(entry, now_us, ctx);
}

void PresetLifecycle::cancel_program_recall(const PresetFinishContext& ctx) {
    if (project_scope(job_.kind) &&
        (job_.phase == Phase::adoption || ctx.synthesis.project_candidate_fenced(candidate_))) return;
    ctx.storage_job.cancel_unwritten(StorageWorkspaceOwner::lifecycle, ctx.storage);
    if (job_.phase == Phase::adoption)
        ctx.synthesis.cancel_replacement();
    finish(FatStatus::stale, ctx);
}

FatStatus PresetLifecycle::open(uint32_t now_us, Fat32& storage, PresetStorageWorkspace& storage_job) {
    const auto result = storage_job.recall(StorageWorkspaceOwner::lifecycle, storage, job_.epoch,
                                           job_.kind, job_.slot, now_us, candidate_, job_.project, job_.bank);
    if (result == FatStatus::pending) job_.phase = Phase::read;
    return job_.result = result;
}

void PresetLifecycle::retire_startup(const PresetFinishContext& ctx, FatStatus result) {
    if (!startup_.active) return;
    if (project_scope(job_.kind) &&
        (job_.phase == Phase::adoption || ctx.synthesis.project_candidate_fenced(candidate_))) return;
    if (job_.phase == Phase::adoption &&
        ctx.synthesis.replacement_status() != ReplacementStatus::ready) {
        (void)step_adoption(slate_platform_time_us(), ctx);
        return;
    }
    finish(result, ctx);
}

void PresetLifecycle::apply_confirm_cancel(ConfirmCancel cancel, uint32_t now_us, const PresetFinishContext& ctx) {
    if (!cancel.active()) return;
    switch (cancel.origin) {
    case ConfirmOrigin::public_import: cancel_public_import(ctx); break;
    case ConfirmOrigin::library_program:
    case ConfirmOrigin::library_project: finish(cancel.library_status, ctx); break;
    case ConfirmOrigin::library_pattern: (void)confirm_pattern_operation(false, now_us, ctx); break;
    case ConfirmOrigin::engine_switch:
    case ConfirmOrigin::device_maintenance:
    case ConfirmOrigin::none: break;
    }
    ctx.operation.mark_status_dirty();
}

FatStatus PresetLifecycle::begin_bank_edit(WaveBankWork& banks, BankEditOwner owner, uint8_t timbre,
                                           uint32_t parameter, slate_parameter_value value, uint32_t now_us,
                                           int8_t direction, const MidiEditTarget& midi_source,
                                           const StorageActivitySources& activity, const PresetFinishContext& ctx) {
    retire_startup(ctx);
    if (startup_.active) return FatStatus::busy;
    return banks.request_edit(owner, timbre, parameter, value, now_us, direction, ctx.storage,
                              ctx.synthesis.sound_incarnation(timbre), activity.current(), midi_source);
}

void PresetLifecycle::service_confirmation(uint32_t now_us, uint32_t config_revision,
                                           const PresetSourceContext& source, const PresetFinishContext& ctx) {
    if (!ctx.operation.confirm_active()) return;
    apply_confirm_cancel(ctx.operation.service_confirm(
        now_us, confirm_context(ctx.synthesis, ctx.storage, ctx.operation, source, config_revision)), now_us, ctx);
}

void PresetLifecycle::invalidate_confirmation(uint32_t now_us, uint32_t config_revision,
                                              const PresetSourceContext& source, const PresetFinishContext& ctx) {
    apply_confirm_cancel(ctx.operation.invalidate_confirm(
        true, confirm_context(ctx.synthesis, ctx.storage, ctx.operation, source, config_revision)), now_us, ctx);
}

bool PresetLifecycle::audition_restore_needed(const PresetOperation& operation, const PresetSourceContext& source,
                                              uint32_t media_epoch, bool panel_browsing) const {
    const auto& aud = operation.audition();
    const bool editor_allowed = operation.audition_active() && aud.editor &&
        public_sysex::source_allowed(source.midi, source.midi_tx, aud.editor_source,
                                     midi_group_bit(preset::MidiGroup::presets));
    return operation.restore_needed(source.public_midi, media_epoch, panel_browsing, editor_allowed);
}

bool PresetLifecycle::hold_audition(uint8_t timbre, SynthesisRuntime& synthesis, PresetOperation& operation,
                                    WavetableResidency& residency, uint32_t media_epoch) {
    if (timbre >= timbre_count) return false;
    preset::Sound captured{};
    if (!capture_sound(synthesis, morph_, timbre, captured, false)) return false;
    const auto current = synthesis.musical_revision();
    const bool program_clean = !dirty(synthesis, preset::Kind::program, timbre_bit(timbre), current);
    const bool project_sound_clean =
        (morph_ != nullptr ? saved_project_a_[timbre] == morph_->effective_a_revision(timbre, current.sound[timbre]) :
                             saved_project_.sound[timbre] == current.sound[timbre]) &&
        saved_project_.binding[timbre] == current.binding[timbre];
    if (!operation.hold_audition(timbre, captured, media_epoch, program_clean,
                                 project_sound_clean, residency, synthesis))
        return false;
    if (morph_ != nullptr) morph_->set_audition_bypass(timbre, true);
    return true;
}

void PresetLifecycle::keep_audition(PresetOperation& operation, WavetableResidency& residency,
                                    SynthesisRuntime& synthesis) {
    const uint8_t timbre = operation.audition_timbre();
    preset::Sound kept{};
    const bool has_kept = timbre < timbre_count && capture_sound(synthesis, nullptr, timbre, kept, false);
    if (timbre < timbre_count) pending_metadata_mask_ &= static_cast<uint8_t>(~timbre_bit(timbre));
    operation.keep_audition(saved_programs_, sound_names_, program_addresses_, residency, synthesis);
    if (morph_ != nullptr && has_kept) {
        morph_->set_authored_sound(timbre, kept, true, true);
        morph_->set_audition_bypass(timbre, false);
        saved_programs_[timbre] = morph_->effective_a_revision(timbre, synthesis.sound_revision(timbre));
    }
}

void PresetLifecycle::restore_original_name(PresetOperation& operation, uint8_t timbre) {
    if (timbre < timbre_count && operation.audition_active()) sound_names_[timbre] = operation.audition().original_name;
}

bool PresetLifecycle::public_object_current(uint32_t now_us, MidiService& midi, const MidiTransmit& midi_tx) const {
    return job_.transfer != nullptr && job_.transfer->current(
        now_us, public_sysex::source_allowed(midi, midi_tx, job_.transfer->source(),
                                             public_sysex::presets_group));
}

void PresetLifecycle::finish_public_import(FatStatus result, const PresetFinishContext& ctx) {
    job_.transfer->finish_import(result, ctx.public_midi, slate_platform_time_us());
    ctx.storage_job.release(StorageWorkspaceOwner::object_transfer);
    if (ctx.operation.confirm_active() && ctx.operation.confirm().origin == ConfirmOrigin::public_import)
        ctx.operation.clear_confirm();
    ctx.operation.report_program_change(result, job_.kind, 0, job_.mask);
}

void PresetLifecycle::cancel_public_import(const PresetFinishContext& ctx) {
    if (job_.phase == Phase::adoption)
        ctx.synthesis.cancel_replacement();
    finish(FatStatus::stale, ctx);
}

void PresetLifecycle::confirm_public_import(uint32_t now, uint32_t config_revision, MidiService& midi,
                                            const MidiTransmit& midi_tx, const PresetFinishContext& ctx) {
    if (!public_object_current(now, midi, midi_tx) ||
        !revision_current(ctx.synthesis, config_revision, true) ||
        job_.phrase_draft_revision != ctx.operation.phrase_draft_revision())
        return cancel_public_import(ctx);
    job_.queued_us = now;
    begin_bank_load(ctx);
    if (!active()) return;
    ctx.operation.report_program_change(FatStatus::pending, job_.kind, 0, job_.mask);
}

void PresetLifecycle::cancel_active_confirm(const PresetFinishContext& ctx) {
    if (job_.phase != Phase::confirm) return;
    if (job_.transfer != nullptr) cancel_public_import(ctx);
    else if (job_.source.port < SLATE_MIDI_PORT_COUNT) cancel_program_recall(ctx);
}

bool PresetLifecycle::fenced_project(const SynthesisRuntime& synthesis) const {
    return job_.kind == preset::Kind::project &&
        (job_.phase == Phase::adoption || synthesis.project_candidate_fenced(candidate_));
}

bool PresetLifecycle::handle_panel_confirm_event(const slate_panel_event& event, uint32_t now_us,
                                                 uint32_t config_revision, MidiService& midi,
                                                 const MidiTransmit& midi_tx, const PresetFinishContext& ctx) {
    const bool pressed = event.kind == SLATE_PANEL_BUTTON_EDGE && event.value == SLATE_PANEL_PRESSED;
    if (job_.phase == Phase::confirm && job_.transfer != nullptr) {
        if (pressed && event.control == SLATE_CONTROL_MENU) { ctx.operation.clear_confirm(); cancel_public_import(ctx); }
        if (pressed && event.control == SLATE_CONTROL_PUSH) {
            ctx.operation.clear_confirm();
            confirm_public_import(now_us, config_revision, midi, midi_tx, ctx);
        }
        return true;
    }
    if (job_.phase == Phase::confirm && job_.source.port < SLATE_MIDI_PORT_COUNT) {
        if (pressed && event.control == SLATE_CONTROL_MENU) cancel_program_recall(ctx);
        if (pressed && event.control == SLATE_CONTROL_PUSH)
            service_program_confirmation(now_us, midi, config_revision, ctx);
        return true;
    }
    return false;
}

ConfirmContext PresetLifecycle::confirm_context(const SynthesisRuntime& synthesis, const Fat32& storage,
                                                const PresetOperation& operation, const PresetSourceContext& source,
                                                uint32_t config_revision) const {
    const auto& confirm = operation.confirm();
    const bool session_allowed = confirm.active &&
        public_sysex::source_allowed(source.midi, source.midi_tx, confirm.source, confirm.permission_group) &&
        source.public_midi.session_current(confirm.source, confirm.session_generation);
    const uint8_t timbre = (confirm.target == public_sysex::Target::a || confirm.target == public_sysex::Target::b) ?
        static_cast<uint8_t>(static_cast<uint8_t>(confirm.target) - static_cast<uint8_t>(public_sysex::Target::a)) : 0;
    const auto op = job_.pattern_operation;
    const bool pattern_resident = op == PatternOperation::load || op == PatternOperation::save ||
                                  op == PatternOperation::save_as;
    return {
        storage.epoch(),
        synthesis.sound_incarnation(timbre),
        synthesis.sound_revision(timbre),
        synthesis.sequencer().capture_revision(timbre),
        job_.phase == Phase::confirm,
        job_.transfer != nullptr,
        revision_current(synthesis, config_revision, true),
        revision_current(synthesis, config_revision, false),
        job_.phrase_draft_revision == operation.phrase_draft_revision(),
        op != PatternOperation::none,
        pattern_resident,
        !pattern_resident || current_pattern_revision(synthesis, job_.next_timbre, job_.pattern_resident_slot),
        session_allowed,
    };
}

StorageActivity PresetLifecycle::live_activity(const PresetAdmitContext& ctx) const {
    auto activity = ctx.activity;
    activity.preset = active();
    activity.preset_outside_startup = sequencer_busy();
    activity.storage_job = ctx.storage_job.active();
    activity.bank_edit = ctx.banks.edit_active();
    activity.audition = ctx.operation.audition_active();
    activity.public_confirm = ctx.operation.confirm_active();
    activity.library = ctx.operation.library_active();
    activity.audition_mask = activity.audition ? timbre_bit(ctx.operation.audition_timbre()) : uint8_t{0};
    return activity;
}

StorageActivity PresetLifecycle::storage_activity(const PresetOperation& operation, bool object_active,
                                                  bool catalog_active, bool storage_job_active, bool bank_edit_active,
                                                  bool panel_confirming, bool fixture_active) const {
    const bool audition_active = operation.audition_active();
    return {
        object_active,
        catalog_active,
        active(),
        sequencer_busy(),
        storage_job_active,
        bank_edit_active,
        audition_active,
        operation.panel_conflict(panel_confirming, job_.phase == Phase::confirm),
        operation.confirm_active(),
        operation.library_active(),
        fixture_active,
        audition_active ? timbre_bit(operation.audition_timbre()) : uint8_t{0},
    };
}

bool PresetLifecycle::service_audition_restore(const PresetServiceContext& ctx) {
    const auto activity = live_activity(ctx.admit());
    if (activity.preset || activity.object || activity.catalog ||
        !audition_restore_needed(ctx.operation, ctx.source(), ctx.storage.epoch(), ctx.browser.browsing))
        return false;
    bool cancelled = false;
    const bool idle = ctx.banks.cancel_loading_edit(ctx.synthesis, ctx.residency, ctx.storage, &cancelled);
    if (cancelled) ctx.operation.mark_status_dirty();
    if (!idle) return false;
    restore_audition(ctx.finish());
    return true;
}

void PresetLifecycle::restore_audition(const PresetFinishContext& ctx) {
    const auto& aud = ctx.operation.audition();
    if (aud.heard_generation == 0) {
        if (aud.editor) sound_names_[aud.timbre] = aud.original_name;
        if (morph_ != nullptr) morph_->set_audition_bypass(aud.timbre, false);
        ctx.operation.end_audition(ctx.residency, ctx.synthesis);
        return;
    }
    job_ = {};
    job_.kind = preset::Kind::program;
    job_.next_timbre = aud.timbre;
    job_.mask = timbre_bit(job_.next_timbre);
    job_.revision = ctx.synthesis.musical_revision();
    job_.audition = AuditionAction::restore;
    job_.queued_us = slate_platform_time_us();
    candidate_.sounds[0] = aud.original;
    begin_bank_load(ctx);
}

const preset::ProgramName& PresetLifecycle::panel_save_name(bool program_known, preset::CatalogAddress highlighted,
                                                            const preset::ProgramName& program_name,
                                                            uint8_t timbre) const {
    return (pending_metadata_mask_ & timbre_bit(timbre)) && program_known && highlighted == program_addresses_[timbre] ?
        program_name : sound_names_[timbre];
}

void PresetLifecycle::begin_project_initialization(uint32_t now_us) {
    job_.phase = Phase::initialize_project;
    job_.result = FatStatus::pending;
    job_.initialized_parts = 0;
    job_.queued_us = now_us;
}

void PresetLifecycle::begin_library_save_capture() {
    job_.phase = Phase::capture;
    job_.result = FatStatus::pending;
}

void PresetLifecycle::begin_confirm_wait() {
    job_.phase = Phase::confirm;
    job_.result = FatStatus::confirmation;
}

// WT and FM own the resident banks, and only one timbre can hold either. A job that neither replaces nor
// introduces such a sound leaves the banks of the other timbre alone.
void PresetLifecycle::begin_bank_load(const PresetFinishContext& ctx) {
    job_.phase = Phase::load_banks;
    job_.result = FatStatus::pending;
    job_.banks = BankSource::unchanged;
    job_.banks_requested = false;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        if ((job_.mask & timbre_bit(timbre)) == 0) continue;
        const auto engine = job_sound(timbre).engine;
        if (!job_engines_compatible(ctx.synthesis, timbre)) return finish(FatStatus::engine_pair, ctx);
        if (!ctx.synthesis.engine_claim_allows(timbre, engine)) return finish(FatStatus::busy, ctx);
        if (owns_banks(engine) || owns_banks(ctx.synthesis.bound_engine(timbre)))
            job_.banks = job_.audition == AuditionAction::restore && owns_banks(engine) ? BankSource::original :
                                                                                         BankSource::candidate;
    }
}

void PresetLifecycle::service_bank_load(uint32_t now_us, const PresetFinishContext& ctx) {
    auto& residency = ctx.residency;
    if (elapsed(now_us, job_.queued_us, Fat32::job_duration_us)) return finish(FatStatus::timeout, ctx);
    if (job_.banks == BankSource::candidate) {
        if (!job_.banks_requested) {
            WavetableRequest request{};
            for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
                if ((job_.mask & timbre_bit(timbre)) != 0 && owns_banks(job_sound(timbre).engine))
                    request = engine_bank_request(job_sound(timbre).engine, job_sound(timbre).values);
            const auto admitted = residency.begin(request, job_.epoch);
            if (admitted == FatStatus::busy) return;
            job_.bank_request = residency.generation();
            job_.banks_requested = true;
        }
        const auto status = residency.status();
        if (status == FatStatus::pending) return;
        if (status != FatStatus::loaded)
            return finish(status == FatStatus::missing ? FatStatus::bank_missing : status, ctx);
    }
    // Adoption publishes the pair, so the previous transition has to release its own first.
    if (job_.banks == BankSource::unchanged || !residency.retiring()) job_.phase = Phase::stage_sound;
}

const WavetableSet* PresetLifecycle::staged_banks(const Fat32& storage, const WavetableResidency& residency) const {
    switch (job_.banks) {
    case BankSource::candidate: return residency.candidate(storage, job_.bank_request);
    case BankSource::original: return &residency.original();
    case BankSource::unchanged: break;
    }
    return nullptr;
}

void PresetLifecycle::publish_staged_banks(const PresetFinishContext& ctx) {
    if (job_.phase != Phase::adoption ||
        ctx.synthesis.replacement_status() != ReplacementStatus::adopted) return;
    if (job_.banks == BankSource::candidate) (void)ctx.residency.publish(job_.bank_request);
    else if (job_.banks == BankSource::original) (void)ctx.residency.restore_original(ctx.storage);
    job_.banks = BankSource::unchanged;
}

const preset::Sound& PresetLifecycle::job_sound(uint8_t timbre) const {
    return candidate_.sounds[project_scope(job_.kind) ? timbre : 0];
}

bool PresetLifecycle::job_engines_compatible(const SynthesisRuntime& synthesis, uint8_t timbre) const {
    const auto other = static_cast<uint8_t>(timbre_count - 1 - timbre);
    return compatible_engine_pair(job_sound(timbre).engine, (job_.mask & timbre_bit(other)) != 0 ?
        job_sound(other).engine : synthesis.bound_engine(other));
}

bool PresetLifecycle::panel_preset_current(uint32_t panel_session) const {
    return job_.panel_session == 0 || job_.panel_session == panel_session;
}

bool PresetLifecycle::revision_current(const SynthesisRuntime& synthesis, uint32_t config_revision,
                                       bool recalling) const {
    if (job_.kind == preset::Kind::config) return job_.config_revision == config_revision;
    return job_.revision.matches(synthesis.musical_revision(),
                                 job_.mask, project_scope(job_.kind), recalling);
}

void PresetLifecycle::cancel_panel(const PresetFinishContext& ctx, uint32_t config_revision) {
    if (job_.phase == Phase::rollback_sequence) return;
    if (project_scope(job_.kind) &&
        (job_.phase == Phase::adoption || ctx.synthesis.project_candidate_fenced(candidate_))) return;
    if (job_.panel_session == 0 || writing_started(ctx.storage) ||
        (job_.phase == Phase::adoption && ctx.synthesis.replacement_status() != ReplacementStatus::ready))
        return;
    const bool changed = job_.phase == Phase::write && !revision_current(ctx.synthesis, config_revision);
    if (panel_preset_current(ctx.panel_session) && !changed) return;
    ctx.storage_job.cancel_unwritten(StorageWorkspaceOwner::lifecycle, ctx.storage);
    if (job_.phase == Phase::adoption)
        ctx.synthesis.cancel_replacement();
    finish(changed ? FatStatus::busy : FatStatus::ready, ctx);
}

void PresetLifecycle::service_browser(uint32_t now_us, const PresetServiceContext& ctx) {
    auto browser = ctx.browser;
    auto finish_ctx = ctx.finish();
    const auto admit_ctx = ctx.admit();
    const auto mode = ctx.operation.preset_mode();
    const bool auditioning = browser.browsing && mode == PresetMode::audition && !browser.morph_b;
    const bool mode_save = mode == PresetMode::save && !browser.morph_b;
    const bool recall = browser.browsing && (mode == PresetMode::load || browser.morph_b) &&
        (browser.request == PresetRequest::submit || browser.request == PresetRequest::confirmed);
    if (browser.browsing && panel_media_epoch_ != ctx.storage.epoch()) {
        panel_media_epoch_ = ctx.storage.epoch();
        if (!(startup_.active && recall)) {
            ctx.operation.request_refresh_preset();
            ++browser.session;
            browser.request = browser.kind != preset::Kind::config ? PresetRequest::preview : PresetRequest::none;
            browser.load_available = false;
        }
        cancel_panel(finish_ctx, ctx.config_revision);
        ctx.operation.mark_status_dirty();
    }
    const auto request = browser.request;
    const bool confirming = job_.phase == Phase::confirm && job_.panel_session &&
                            panel_preset_current(browser.session);
    if (!browser.browsing || request == PresetRequest::none) return;
    const auto selected = browser.selection;
    const auto timbre = browser.timbre;
    const auto kind = browser.kind;
    const auto report = [&](FatStatus status) {
        ctx.operation.request_clear_preset_request();
        ctx.operation.report_preset(status);
    };
    const auto activity = live_activity(admit_ctx);
    if (!confirming && (activity.object ||
        ((activity.preset || activity.storage_job) && !(startup_.active && recall)))) {
        if (request != PresetRequest::preview) report(FatStatus::busy);
        return;
    }
    const bool editing_bank = ctx.banks.edit_active();
    if (editing_bank && request == PresetRequest::preview && !auditioning) return;
    if (editing_bank && mode_save) return report(FatStatus::busy);
    bool cancelled = false;
    const bool idle = ctx.banks.cancel_loading_edit(ctx.synthesis, ctx.residency, ctx.storage, &cancelled);
    if (cancelled) ctx.operation.mark_status_dirty();
    if (!idle) return;
    if (request == PresetRequest::edit_name) {
        ctx.operation.request_edit_program_name(timbre);
        return;
    }
    if (request == PresetRequest::preview && browser.bank_name_unknown) {
        const auto read = start_bank_name_read(timbre, selected.bank, now_us, admit_ctx);
        if (read == FatStatus::pending || read == FatStatus::busy) return;
        ctx.operation.report_bank_name(false);
    }
    if (mode == PresetMode::bank_name && !browser.morph_b) {
        if (request != PresetRequest::submit) {
            const auto available = ctx.storage.availability(ctx.storage.epoch());
            ctx.operation.request_clear_preset_request();
            if (available != FatStatus::ready) ctx.operation.report_preset(available);
            return;
        }
        const auto written = start_bank_name_write(timbre, selected.bank, now_us, admit_ctx);
        if (written == FatStatus::pending) job_.panel_session = browser.session;
        else ctx.storage_job.release(StorageWorkspaceOwner::lifecycle);
        return report(written);
    }
    if (auditioning && request == PresetRequest::submit &&
        ctx.operation.audition().heard_generation != 0) {
        keep_audition(ctx.operation, ctx.residency, ctx.synthesis);
        ctx.operation.request_keep_program();
        return;
    }
    if (confirming) {
        if (request != PresetRequest::confirmed) return report(FatStatus::busy);
        if (!revision_current(ctx.synthesis, ctx.config_revision, !mode_save)) {
            job_.revision = ctx.synthesis.musical_revision();
            job_.config_revision = ctx.config_revision;
            return report(FatStatus::confirmation);
        }
        job_.phase = Phase::idle;
        job_.panel_session = 0;
        ctx.storage_job.release(StorageWorkspaceOwner::lifecycle);
    } else if (request == PresetRequest::confirmed) {
        return report(FatStatus::stale);
    }

    FatStatus result;
    const bool preview = request == PresetRequest::preview ||
        (!mode_save && !confirming && !startup_.active && !browser.load_available);
    if (preview || (mode_save && !confirming)) {
        result = admit(kind, preset_targets(kind, timbre), selected, admit_ctx);
        if (result == FatStatus::busy && request == PresetRequest::preview) return;
        if (result == FatStatus::ready) {
            if (auditioning && !ctx.operation.audition_active()) {
                if (ctx.synthesis.sound_busy(timbre) ||
                    ctx.synthesis.sequencer().capture_owner() == timbre) return;
                if (!hold_audition(timbre, ctx.synthesis, ctx.operation, ctx.residency, ctx.storage.epoch())) return;
                ctx.operation.bind_panel_audition(ctx.operation.panel_audition_session());
            }
            const bool check_save = !preview;
            result = check_save ?
                ctx.storage_job.check_slot(StorageWorkspaceOwner::lifecycle, ctx.storage, panel_media_epoch_,
                                           kind, job_.slot, now_us, job_.project, job_.bank) :
                ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, ctx.storage, panel_media_epoch_,
                                       kind, job_.slot, now_us, candidate_, job_.project, job_.bank);
            if (result == FatStatus::pending) {
                job_.audition = auditioning ? AuditionAction::listen : AuditionAction::none;
                job_.phase = auditioning ? Phase::read :
                             check_save ? Phase::check_save : Phase::preview;
                job_.result = result;
            }
        }
    } else if (mode_save) {
        result = save(kind, timbre, selected, admit_ctx);
    } else if (browser.morph_b) {
        result = start_morph_load_b(timbre, selected, now_us, admit_ctx);
    } else {
        result = this->recall(kind, preset_targets(kind, timbre), selected, now_us, confirming, {},
                              admit_ctx, finish_ctx);
    }
    if (result == FatStatus::confirmation) begin_confirm_wait();
    else if (result != FatStatus::pending) ctx.storage_job.release(StorageWorkspaceOwner::lifecycle);
    if (result == FatStatus::pending || result == FatStatus::confirmation)
        job_.panel_session = browser.session;
    report(result);
}

void PresetLifecycle::before_audio_render(uint32_t block_start_us, const PresetServiceContext& ctx) {
    const bool performance = project_scope(job_.kind);
    const bool fence_pending = performance && job_.phase == Phase::prepare_sequence &&
        !ctx.synthesis.project_candidate_fenced(candidate_);
    const bool program_ready = !performance && job_.phase == Phase::adoption &&
        ctx.synthesis.replacement_status() == ReplacementStatus::ready;
    if (!fence_pending && !program_ready) return;
    const auto finish_ctx = ctx.finish();
    const auto phase = job_.phase;
    const auto current = [&] { return job_.phase == phase; };
    cancel_panel(finish_ctx, ctx.config_revision);
    if (job_.transfer != nullptr && !public_object_current(block_start_us, ctx.midi, ctx.midi_tx))
        cancel_public_import(finish_ctx);
    if (job_.source.port < SLATE_MIDI_PORT_COUNT &&
        !program_source_current(ctx.synthesis, ctx.storage, ctx.operation, ctx.midi))
        cancel_program_recall(finish_ctx);
    if (fence_pending) {
        if (current() && job_.phrase_draft_revision != ctx.operation.phrase_draft_revision())
            finish(FatStatus::stale, finish_ctx);
        if (current() && job_.audition == AuditionAction::listen &&
            (audition_restore_needed(ctx.operation, ctx.source(), ctx.storage.epoch(), ctx.browser.browsing) ||
             !panel_preset_current(ctx.browser.session)))
            finish(FatStatus::stale, finish_ctx);
        if (current() && !revision_current(ctx.synthesis, ctx.config_revision, true))
            finish(FatStatus::stale, finish_ctx);
    }
    if (!current()) return;
    if (startup_.active) {
        if (job_.epoch != ctx.storage.epoch()) retire_startup(finish_ctx, FatStatus::stale);
        else if (startup_expired(block_start_us)) retire_startup(finish_ctx, FatStatus::timeout);
    } else if (job_.transfer == nullptr && job_.epoch != ctx.storage.epoch() &&
               (fence_pending || job_.audition != AuditionAction::restore)) {
        if (program_ready) ctx.synthesis.cancel_replacement();
        finish(FatStatus::stale, finish_ctx);
    }
}

void PresetLifecycle::finish(FatStatus result, const PresetFinishContext& ctx) {
    config_transfer_ = ConfigTransfer::none;
    config_transfer_cursor_ = 0;
    publish_staged_banks(ctx);
    if (project_scope(job_.kind) && job_.phase == Phase::adoption &&
        ctx.synthesis.replacement_status() == ReplacementStatus::adopted) {
        job_.acid_sequence_committed = true;
        job_.acid_payload_staged = 0;
        if (result != FatStatus::loaded && result != FatStatus::located && result != FatStatus::ready)
            result = job_.audition == AuditionAction::listen ? FatStatus::located : FatStatus::loaded;
    }
    if (job_.phase == Phase::rollback_sequence && job_.acid_payload_staged != 0) return;
    if (job_.phase != Phase::rollback_sequence && job_.acid_payload_staged != 0 &&
        !job_.acid_sequence_committed) {
        if (job_.phase == Phase::prepare_sequence || job_.phase == Phase::stage_sound ||
            job_.phase == Phase::prepare_engine)
            ctx.synthesis.discard_replacements();
        job_.rollback_result = result;
        job_.phase = Phase::rollback_sequence;
        job_.result = FatStatus::pending;
        return;
    }
    if (job_.phase == Phase::prepare_sequence && job_.acid_payload_staged == 0)
        ctx.synthesis.cancel_project_candidate_adoption(candidate_);
    if (startup_.active) {
        ctx.storage_job.cancel_unwritten(StorageWorkspaceOwner::lifecycle, ctx.storage);
        if (job_.phase == Phase::adoption && ctx.synthesis.replacement_status() == ReplacementStatus::ready)
            ctx.synthesis.cancel_replacement();
    }
    if (job_.phase == Phase::prepare_sequence || job_.phase == Phase::stage_sound ||
        job_.phase == Phase::prepare_engine)
        ctx.synthesis.discard_replacements();
    if (!ctx.bank_edit_active) ctx.residency.cancel(ctx.storage);
    if (job_.source.port != SLATE_MIDI_PORT_COUNT) {
        report_program_change(ctx.operation, result);
        job_.source = {};
    }
    if (job_.panel_session != 0) {
        if (panel_preset_current(ctx.panel_session)) {
            const bool named = job_.kind == preset::Kind::program &&
                (result == FatStatus::located || result == FatStatus::loaded || result == FatStatus::saved);
            ctx.operation.report_preset(result, named);
        }
        ctx.operation.mark_status_dirty();
        job_.panel_session = 0;
    }
    if (job_.transfer != nullptr) finish_public_import(result, ctx);
    if (ctx.operation.library_active()) {
        ctx.operation.finish_library(result, job_.audition == AuditionAction::restore, ctx.public_midi,
                                     slate_platform_time_us());
        ctx.operation.mark_status_dirty();
    }
    job_.transfer = nullptr;
    job_.phase = Phase::idle;
    job_.audition = AuditionAction::none;
    job_.pattern_operation = PatternOperation::none;
    job_.result = result;
    ctx.storage_job.cancel_unwritten(StorageWorkspaceOwner::lifecycle, ctx.storage);
    ctx.storage_job.release(StorageWorkspaceOwner::lifecycle);
    if (startup_.active) {
        startup_.active = false;
#if defined(SLATE_TIMING)
        startup_.elapsed_us = slate_platform_time_us() - startup_.started_us;
        startup_.result = result;
#endif
    }
}

FatStatus PresetLifecycle::capture_snapshot(SynthesisRuntime& synthesis, const PresetOperation& operation,
                                            const PanelBrowserState& browser, uint32_t config_revision) {
#if defined(SLATE_TIMING)
    ForegroundProbe probe(SLATE_TIMING_PRESET_SNAPSHOT);
#endif
    const auto timbre = job_.next_timbre;
    const bool is_project = project_scope(job_.kind);
    const auto sound_index = is_project ? timbre : 0;
    if (!revision_current(synthesis, config_revision)) return FatStatus::busy;
    job_.morph_result = job_.kind == preset::Kind::program && morph_ != nullptr && morph_->active_for_audio(timbre);
    if (job_.morph_result && morph_->plan_pending(timbre)) return FatStatus::pending;
    if (job_.kind != preset::Kind::config && (!is_project || job_.acid_payload_cursor == 0) &&
        !capture_sound(synthesis, morph_, timbre, candidate_.sounds[sound_index], job_.morph_result))
        return FatStatus::recall_fault;
    if (job_.kind == preset::Kind::config && !job_.config_transferred) {
        config_transfer_ = ConfigTransfer::capture;
        return FatStatus::pending;
    }
    else if (!is_project) {
        candidate_.name = job_.panel_session != 0 ?
            operation.resolve_save_name(
                panel_save_name(browser.program_known, browser.selection, browser.program_name, timbre)) :
            operation.library_active() ? operation.library().program_name : sound_names_[timbre];
        if (operation.library_active()) candidate_.name.category = sound_names_[timbre].category;
    } else {
        if (!synthesis.capture_project_timbre(candidate_, timbre, job_.acid_payload_cursor))
            return FatStatus::recall_fault;
        if (++job_.acid_payload_cursor < preset::acid_working_slot_count) return FatStatus::pending;
        job_.acid_payload_cursor = 0;
        if (++job_.next_timbre < timbre_count) return FatStatus::pending;
        for (const auto& field : preset::project_shared)
            (void)synthesis.transport().read_setting(field.parameter, candidate_.project_common[field.index]);
        for (uint8_t i = 0; i < timbre_count; ++i) {
            if (!preset::store_program_address(candidate_, i, program_addresses_[i]))
                return FatStatus::recall_fault;
            const preset::CatalogAddress b_addr = morph_ != nullptr ? morph_->b_address(i) : preset::CatalogAddress{};
            const float m_amount = morph_ != nullptr ? morph_->target(i) : morph_amount_min;
            if (!preset::store_morph_state(candidate_, i, b_addr, m_amount))
                return FatStatus::recall_fault;
        }
    }
    return FatStatus::ready;
}

bool PresetLifecycle::step_adoption(uint32_t now_us, const PresetFinishContext& ctx) {
    (void)now_us;
    const bool is_project = project_scope(job_.kind);
    const auto timbre = job_.next_timbre;
    switch (ctx.synthesis.replacement_status()) {
    case ReplacementStatus::adopted:
        publish_staged_banks(ctx);
        if (is_project) {
            job_.acid_sequence_committed = true;
            job_.acid_payload_staged = 0;
            job_.revision = ctx.synthesis.musical_revision();
            set_active_project(job_.project);
            clear_pattern_source_relations();
        }
        if (job_.audition == AuditionAction::listen) {
            ctx.operation.record_heard_audition(job_.revision.sound[timbre], candidate_.name, job_catalog());
            if (ctx.operation.audition().editor) sound_names_[timbre] = candidate_.name;
            finish(FatStatus::located, ctx);
            return true;
        }
        if (job_.audition == AuditionAction::restore) {
            const auto& aud = ctx.operation.audition();
            if (morph_ != nullptr) {
                morph_->set_authored_sound(timbre, candidate_.sounds[0], false, true);
                morph_->set_audition_bypass(timbre, false);
            }
            if (aud.program_clean)
                saved_programs_[timbre] = morph_ != nullptr ?
                    morph_->effective_a_revision(timbre, job_.revision.sound[timbre]) : job_.revision.sound[timbre];
            if (aud.project_sound_clean) {
                saved_project_.sound[timbre] = job_.revision.sound[timbre];
                saved_project_.binding[timbre] = job_.revision.binding[timbre];
                if (morph_ != nullptr)
                    saved_project_a_[timbre] = morph_->effective_a_revision(timbre, job_.revision.sound[timbre]);
            }
            if (aud.editor) sound_names_[timbre] = aud.original_name;
            ctx.operation.end_audition(ctx.residency, ctx.synthesis);
            finish(FatStatus::ready, ctx);
            return true;
        }
        if (is_project) {
            pending_project_b_mask_ = 0;
            metadata_epoch_ = job_.epoch;
            pending_metadata_mask_ = ctx.operation.library().kind == LibraryJobKind::project_init ? 0 : all_timbres_mask;
            for (uint8_t i = 0; i < timbre_count; ++i) {
                if (morph_ != nullptr) {
                    preset::CatalogAddress b_addr{};
                    float m_amount = morph_amount_min;
                    if (ctx.operation.library().kind != LibraryJobKind::project_init &&
                        preset::read_morph_state(candidate_, i, b_addr, m_amount)) {
                        if (b_addr.linked()) pending_project_b_mask_ |= timbre_bit(i);
                    } else {
                        b_addr = {};
                        m_amount = morph_amount_min;
                    }
                    morph_->adopt_project_sound(i, candidate_.sounds[i], b_addr, m_amount);
                }
                sound_names_[i] = ctx.operation.library().kind == LibraryJobKind::project_init ?
                    preset::ProgramName{} : preset::unnamed_program;
                program_addresses_[i] = preset::program_address(candidate_, i);
            }
            ctx.operation.request_discard_phrase_draft();
        } else {
            for (uint8_t i = 0; i < timbre_count; ++i) {
                if ((job_.mask & timbre_bit(i)) == 0) continue;
                if (morph_ != nullptr)
                    morph_->set_authored_sound(i, job_sound(i), job_.transfer != nullptr, true);
                pending_metadata_mask_ &= static_cast<uint8_t>(~timbre_bit(i));
                sound_names_[i] = candidate_.name;
                if (job_.transfer == nullptr) program_addresses_[i] = job_catalog();
            }
        }
        if (job_.transfer == nullptr) {
            if (is_project) {
                saved_project_ = job_.revision;
                for (uint8_t i = 0; i < timbre_count; ++i) {
                    saved_project_a_[i] = morph_ != nullptr ?
                        morph_->effective_a_revision(i, job_.revision.sound[i]) : job_.revision.sound[i];
                    saved_project_morph_[i] = morph_ != nullptr ? morph_->morph_revision(i) : 0;
                }
            }
            for (uint8_t i = 0; i < timbre_count; ++i)
                if ((job_.mask & timbre_bit(i)) != 0)
                    saved_programs_[i] = morph_ != nullptr ?
                        morph_->effective_a_revision(i, job_.revision.sound[i]) : job_.revision.sound[i];
        }
        finish(FatStatus::loaded, ctx);
        return true;
    case ReplacementStatus::ready:
        return false;
    case ReplacementStatus::changed:
        finish(FatStatus::busy, ctx);
        return true;
    case ReplacementStatus::fault:
        finish(FatStatus::recall_fault, ctx);
        return true;
    default:
        return false;
    }
}

void PresetLifecycle::service(uint32_t now_us, const PresetServiceContext& ctx) {
    const auto finish_ctx = ctx.finish();
    cancel_panel(finish_ctx, ctx.config_revision);
    if (config_transfer_ != ConfigTransfer::none) return;
    if (job_.pattern_operation != PatternOperation::none) return service_pattern_operation(now_us, ctx);
    if (job_.phase == Phase::rollback_sequence) {
        if (job_.acid_payload_staged != 0) {
            const auto payload_index = static_cast<uint8_t>(job_.acid_payload_staged - 1u);
            if (!ctx.synthesis.rollback_project_payload(candidate_, payload_index)) {
                job_.rollback_result = FatStatus::recall_fault;
            } else --job_.acid_payload_staged;
            return;
        }
        ctx.synthesis.cancel_project_candidate_adoption(candidate_);
        const auto result = job_.rollback_result;
        job_.rollback_result = FatStatus::ready;
        return finish(result, finish_ctx);
    }
    const bool is_project = project_scope(job_.kind);
    const bool sequence_candidate_fenced = is_project && ctx.synthesis.project_candidate_fenced(candidate_);
    const bool sequence_commit_locked = is_project &&
        (sequence_candidate_fenced || job_.phase == Phase::adoption);
    if (startup_.active && !sequence_candidate_fenced && startup_expired(now_us) &&
        (job_.phase != Phase::adoption || ctx.synthesis.replacement_status() == ReplacementStatus::ready)) {
        const auto result = job_.phase == Phase::mount && ctx.storage.status() == FatStatus::absent ?
            FatStatus::absent : FatStatus::timeout;
        return finish(result, finish_ctx);
    }
    const bool media_changed = job_.transfer == nullptr && job_.audition != AuditionAction::restore &&
                               job_.epoch != ctx.storage.epoch();
    const bool phrase_draft_changed = is_project &&
        job_.phrase_draft_revision != ctx.operation.phrase_draft_revision();
    // A fade that started completes with its staged banks, even when the request or the key is gone.
    const bool committed = sequence_commit_locked ||
        (job_.phase == Phase::adoption && ctx.synthesis.replacement_status() != ReplacementStatus::ready);
    if (!committed && job_.transfer != nullptr && !public_object_current(now_us, ctx.midi, ctx.midi_tx))
        return cancel_public_import(finish_ctx);
    if (!committed && job_.source.port != SLATE_MIDI_PORT_COUNT &&
        (media_changed || !program_source_current(ctx.synthesis, ctx.storage, ctx.operation, ctx.midi)))
        return cancel_program_recall(finish_ctx);
    if (!sequence_commit_locked && phrase_draft_changed) return finish(FatStatus::stale, finish_ctx);
    const bool superseded = !sequence_commit_locked && job_.audition == AuditionAction::listen &&
        (audition_restore_needed(ctx.operation, ctx.source(), ctx.storage.epoch(), ctx.browser.browsing) ||
         !panel_preset_current(ctx.browser.session));
    const ServiceGuards g{job_.next_timbre, is_project, media_changed, phrase_draft_changed, superseded};
    switch (job_.phase) {
    case Phase::mount:
    case Phase::config_read:
    case Phase::open: return service_startup(now_us, ctx, finish_ctx, g);
    case Phase::check_save:
    case Phase::capture:
    case Phase::store:
    case Phase::write:
    case Phase::program_rename_read: return service_save(now_us, ctx, finish_ctx, g);
    case Phase::preview:
    case Phase::project_metadata_read:
    case Phase::morph_b_read:
    case Phase::bank_name_read:
    case Phase::bank_name_write:
    case Phase::read: return service_read(ctx, finish_ctx, g);
    case Phase::initialize_project:
    case Phase::load_banks:
    case Phase::prepare_sequence:
    case Phase::stage_sound:
    case Phase::prepare_engine:
    case Phase::adoption: return service_recall(now_us, ctx, finish_ctx, g);
    case Phase::pattern_check:
    case Phase::pattern_read:
    case Phase::pattern_capture:
    case Phase::pattern_write:
    case Phase::pattern_delete:
        if (job_.pattern_operation == PatternOperation::none)
            return finish(FatStatus::recall_fault, finish_ctx);
        return service_pattern_operation(now_us, ctx);
    case Phase::idle: return service_idle(now_us, ctx);
    case Phase::confirm:
    case Phase::rollback_sequence: return;
    }
}

void PresetLifecycle::mark_saved(bool whole_project, bool programs) {
    if (whole_project) {
        saved_project_ = job_.revision;
        for (uint8_t i = 0; i < timbre_count; ++i) {
            saved_project_a_[i] = morph_ != nullptr ?
                morph_->effective_a_revision(i, job_.revision.sound[i]) : job_.revision.sound[i];
            saved_project_morph_[i] = morph_ != nullptr ? morph_->morph_revision(i) : 0;
        }
    }
    if (programs)
        for (uint8_t i = 0; i < timbre_count; ++i)
            if ((job_.mask & timbre_bit(i)) != 0)
                saved_programs_[i] = morph_ != nullptr ?
                    morph_->effective_a_revision(i, job_.revision.sound[i]) : job_.revision.sound[i];
}

void PresetLifecycle::service_startup(uint32_t now_us, const PresetServiceContext& ctx,
                                      const PresetFinishContext& finish_ctx, const ServiceGuards& g) {
    const bool media_changed = g.media_changed;
    switch (job_.phase) {
    case Phase::mount: {
        if ((startup_.media_seen && ctx.storage.status() == FatStatus::absent) || (job_.epoch != 0 && media_changed))
            return finish(FatStatus::stale, finish_ctx);
        startup_.media_seen = ctx.storage.status() != FatStatus::absent;
        job_.epoch = ctx.storage.epoch();
        const auto available = ctx.storage.availability(job_.epoch);
        switch (available) {
        case FatStatus::absent:
        case FatStatus::waiting:
        case FatStatus::busy: return;
        case FatStatus::ready: break;
        default: return finish(available, finish_ctx);
        }
        const auto result = ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch,
                                                   preset::Kind::config, config_slot, now_us, candidate_);
        if (result != FatStatus::pending) return finish(result, finish_ctx);
        job_.phase = Phase::config_read;
        return;
    }
    case Phase::config_read:
        if (ctx.storage_job.active()) return;
        if (media_changed) return finish(FatStatus::stale, finish_ctx);
    #if defined(SLATE_TIMING)
        startup_.config = ctx.storage_job.status();
    #endif
        if (ctx.storage_job.status() == FatStatus::loaded && !job_.config_transferred) {
            config_transfer_ = ConfigTransfer::restore;
            return;
        }
        if (startup_project_ == init_project_slot) return finish(FatStatus::ready, finish_ctx);
        job_.kind = preset::Kind::project;
        job_.slot = project_record_slot;
        job_.project = static_cast<uint8_t>(startup_project_ - 1);
        job_.mask = all_timbres_mask;
        job_.next_timbre = 0;
        job_.revision = ctx.synthesis.musical_revision();
        job_.queued_us = now_us;
        job_.phase = Phase::open;
        return;
    case Phase::open: {
        if (media_changed) return finish(FatStatus::stale, finish_ctx);
        if (elapsed(now_us, job_.queued_us, Fat32::job_duration_us))
            return finish(FatStatus::timeout, finish_ctx);
        const auto available = ctx.storage.availability(job_.epoch);
        if (available == FatStatus::busy) return;
        if (available != FatStatus::ready) return finish(available, finish_ctx);
        const auto result = open(now_us, ctx.storage, ctx.storage_job);
        if (result != FatStatus::pending) finish(result, finish_ctx);
        return;
    }
    default: return;
    }
}

void PresetLifecycle::service_save(uint32_t now_us, const PresetServiceContext& ctx,
                                   const PresetFinishContext& finish_ctx, const ServiceGuards& g) {
    const auto timbre = g.timbre;
    const bool media_changed = g.media_changed;
    const bool is_project = g.is_project;
    switch (job_.phase) {
    case Phase::check_save:
        if (ctx.storage_job.active()) return;
        if (media_changed) return finish(FatStatus::stale, finish_ctx);
        if (ctx.storage_job.status() == FatStatus::occupied) {
            begin_confirm_wait();
            if (ctx.operation.library_active()) {
                const bool is_proj = project_scope(job_.kind);
                const auto& lib = ctx.operation.library();
                ctx.operation.open_library_preset_confirm(
                    lib.source, lib.session_generation, is_proj, LibraryPresetAction::save_overwrite,
                    public_sysex::ConfirmReason::overwrite_slot,
                    is_proj ? public_sysex::Target::device :
                        (timbre == 0 ? public_sysex::Target::a : public_sysex::Target::b),
                    static_cast<uint8_t>(job_.kind), job_.bank,
                    is_proj ? job_.project : static_cast<uint8_t>(job_.slot),
                    is_proj ? active_project_ : ctx.synthesis.sound_incarnation(timbre),
                    ctx.storage.epoch(), now_us);
            } else {
                ctx.operation.report_preset(job_.result);
            }
            ctx.operation.mark_status_dirty();
            return;
        }
        if (ctx.storage_job.status() != FatStatus::missing) return finish(ctx.storage_job.status(), finish_ctx);
        job_.phase = Phase::capture;
        return;
    case Phase::capture:
    case Phase::store: {
        if (media_changed) return finish(FatStatus::stale, finish_ctx);
        if (ctx.storage.availability(job_.epoch) == FatStatus::busy) return;
        if (job_.phase == Phase::capture) {
            const auto captured = capture_snapshot(ctx.synthesis, ctx.operation, ctx.browser, ctx.config_revision);
            if (captured == FatStatus::pending) return;
            if (captured != FatStatus::ready) return finish(captured, finish_ctx);
            job_.phase = Phase::store;
            return;
        }
        if (!revision_current(ctx.synthesis, ctx.config_revision)) return finish(FatStatus::busy, finish_ctx);
        job_.result = ctx.storage_job.save(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch, job_.kind,
                                           job_.slot, now_us, candidate_, job_.project, job_.bank);
        if (job_.result != FatStatus::pending) return finish(job_.result, finish_ctx);
        job_.phase = Phase::write;
        return;
    }
    case Phase::write: {
        if (ctx.storage_job.active()) return;
        if (!job_.panel_session && ctx.browser.browsing && ctx.browser.kind == preset::Kind::program &&
            (is_project || (job_.kind == preset::Kind::program && job_.bank == ctx.browser.selection.bank)))
            ctx.operation.request_refresh_preset();
        if (ctx.operation.library_active() &&
            ctx.operation.library().kind == LibraryJobKind::program_rename)
            return finish(ctx.storage_job.status(), finish_ctx);
        if (job_.kind == preset::Kind::config && ctx.storage_job.status() == FatStatus::saved)
            saved_config_revision_ = job_.config_revision;
        if (job_.kind != preset::Kind::config && ctx.storage_job.status() == FatStatus::saved) {
            const bool current = revision_current(ctx.synthesis, ctx.config_revision);
            if (is_project) {
                set_active_project(job_.project);
                clear_pattern_source_relations();
                if (current && !project_has_pending_phrase(ctx.synthesis.sequencer())) mark_saved(true, false);
            } else if (current && !job_.morph_result) {
                mark_saved(false, true);
                pending_metadata_mask_ &= static_cast<uint8_t>(~timbre_bit(timbre));
                sound_names_[timbre] = candidate_.name;
                program_addresses_[timbre] = job_catalog();
            }
        }
        return finish(ctx.storage_job.status(), finish_ctx);
    }
    case Phase::program_rename_read:
        if (ctx.storage_job.active()) return;
        if (media_changed) return finish(FatStatus::stale, finish_ctx);
        if (ctx.storage_job.status() != FatStatus::loaded) return finish(ctx.storage_job.status(), finish_ctx);
        std::memcpy(candidate_.name.text, ctx.operation.library().program_name.text, sizeof(candidate_.name.text));
        job_.result = ctx.storage_job.save(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch, job_.kind,
                                           job_.slot, now_us, candidate_, job_.project, job_.bank);
        if (job_.result != FatStatus::pending) return finish(job_.result, finish_ctx);
        job_.phase = Phase::write;
        return;
    default: return;
    }
}

void PresetLifecycle::service_read(const PresetServiceContext& ctx, const PresetFinishContext& finish_ctx,
                                   const ServiceGuards& g) {
    const auto timbre = g.timbre;
    const bool media_changed = g.media_changed;
    const bool superseded = g.superseded;
    const bool is_project = g.is_project;
    switch (job_.phase) {
    case Phase::preview:
        if (!ctx.storage_job.active()) {
            auto status = ctx.storage_job.status();
            if (status == FatStatus::loaded) {
                status = FatStatus::located;
                if (!media_changed && job_.kind == preset::Kind::program &&
                    (pending_metadata_mask_ & timbre_bit(timbre)) && metadata_epoch_ == job_.epoch &&
                    job_catalog() == program_addresses_[timbre]) {
                    sound_names_[timbre] = candidate_.name;
                    pending_metadata_mask_ &= static_cast<uint8_t>(~timbre_bit(timbre));
                }
            }
            else if (ctx.operation.preset_save_mode() &&
                     (status == FatStatus::damaged || status == FatStatus::version) && ctx.storage_job.bytes())
                status = FatStatus::occupied;
            finish(media_changed ? FatStatus::stale : status, finish_ctx);
        }
        return;
    case Phase::bank_name_read:
        if (ctx.storage_job.active()) return;
        if (!media_changed && ctx.browser.browsing && ctx.browser.selection.bank == job_.bank)
            ctx.operation.report_bank_name(ctx.storage_job.status() == FatStatus::loaded);
        return finish(FatStatus::ready, finish_ctx);
    case Phase::bank_name_write:
        if (ctx.storage_job.active()) return;
        if (ctx.storage_job.status() == FatStatus::saved && panel_preset_current(ctx.browser.session))
            ctx.operation.report_bank_name(true);
        return finish(ctx.storage_job.status(), finish_ctx);
    case Phase::project_metadata_read:
        if (ctx.storage_job.active()) return;
        if (!media_changed && ctx.storage_job.status() == FatStatus::loaded) {
            sound_names_[timbre] = candidate_.name;
            ctx.operation.mark_status_dirty();
        }
        return finish(FatStatus::ready, finish_ctx);
    case Phase::morph_b_read:
        if (ctx.storage_job.active()) return;
        if (media_changed) {
            if (job_.morph_project_restore && morph_ != nullptr)
                morph_->set_b_missing(timbre, {job_.bank, static_cast<uint8_t>(job_.slot)});
            return finish(job_.morph_project_restore ? FatStatus::ready : FatStatus::stale, finish_ctx);
        }
        if (ctx.storage_job.status() == FatStatus::loaded) {
            if (morph_ != nullptr)
                morph_->set_b_sound(timbre, {job_.bank, static_cast<uint8_t>(job_.slot)}, candidate_.name,
                                    candidate_.sounds[0], !job_.morph_project_restore);
            return finish(job_.morph_project_restore ? FatStatus::ready : FatStatus::loaded, finish_ctx);
        }
        if (job_.morph_project_restore && morph_ != nullptr)
            morph_->set_b_missing(timbre, {job_.bank, static_cast<uint8_t>(job_.slot)});
        return finish(job_.morph_project_restore ? FatStatus::ready : ctx.storage_job.status(), finish_ctx);
    case Phase::read:
        if (ctx.storage_job.active()) return;
        if (!superseded && job_.panel_session && job_.audition == AuditionAction::listen &&
            ctx.storage_job.status() == FatStatus::loaded && !ctx.browser.filter.matches(candidate_))
            return finish(FatStatus::located, finish_ctx);
        if (superseded) return finish(FatStatus::stale, finish_ctx);
        if (ctx.storage_job.status() != FatStatus::loaded) return finish(ctx.storage_job.status(), finish_ctx);
        if (is_project) {
            for (const auto& field : preset::project_shared)
                if (!slate_parameter_validate(field.parameter, candidate_.project_common[field.index]))
                    return finish(FatStatus::damaged, finish_ctx);
            if (!ctx.synthesis.validate_project_candidate(candidate_))
                return finish(FatStatus::damaged, finish_ctx);
        }
        return begin_bank_load(finish_ctx);
    default: return;
    }
}

void PresetLifecycle::service_recall(uint32_t now_us, const PresetServiceContext& ctx,
                                     const PresetFinishContext& finish_ctx, const ServiceGuards& g) {
    const auto timbre = g.timbre;
    const bool is_project = g.is_project;
    const bool media_changed = g.media_changed;
    const bool superseded = g.superseded;
    const bool phrase_draft_changed = g.phrase_draft_changed;
    switch (job_.phase) {
    case Phase::initialize_project:
        if (media_changed || superseded || phrase_draft_changed) return finish(FatStatus::stale, finish_ctx);
        if (!preset::initialize_project_part(candidate_, job_.initialized_parts))
            return finish(FatStatus::recall_fault, finish_ctx);
        if (++job_.initialized_parts == preset::project_initialization_parts) begin_bank_load(finish_ctx);
        return;
    case Phase::load_banks:
        if (media_changed || superseded || phrase_draft_changed) return finish(FatStatus::stale, finish_ctx);
        if (!revision_current(ctx.synthesis, ctx.config_revision, true)) return finish(FatStatus::busy, finish_ctx);
        return service_bank_load(now_us, finish_ctx);
    case Phase::prepare_sequence:
        if (!is_project) return finish(FatStatus::recall_fault, finish_ctx);
        if (!ctx.synthesis.project_candidate_fenced(candidate_)) {
            if (media_changed || superseded) return finish(FatStatus::stale, finish_ctx);
            if (!revision_current(ctx.synthesis, ctx.config_revision, true)) return finish(FatStatus::busy, finish_ctx);
            return;
        }
        if (job_.acid_payload_staged == acid_adoption_payload_count) {
            ctx.synthesis.queue_replacement(candidate_, true, job_.revision);
            job_.queued_us = now_us;
            job_.phase = Phase::adoption;
            return;
        }
        if (!ctx.synthesis.stage_project_payload(candidate_, job_.acid_payload_staged))
            return finish(FatStatus::recall_fault, finish_ctx);
        ++job_.acid_payload_staged;
        return;
    case Phase::rollback_sequence: return;
    case Phase::stage_sound: {
        if (media_changed || superseded) return finish(FatStatus::stale, finish_ctx);
        if (phrase_draft_changed) return finish(FatStatus::stale, finish_ctx);
        if (!revision_current(ctx.synthesis, ctx.config_revision, true)) return finish(FatStatus::busy, finish_ctx);
        const auto& sound = job_sound(timbre);
        const auto* engine = ProductionEngineSet::find(sound.engine);
        const auto* banks = staged_banks(ctx.storage, ctx.residency);
        if (banks == nullptr && job_.banks != BankSource::unchanged) return finish(FatStatus::stale, finish_ctx);
        // The slice that prepares a compiled replacement repeats the staleness checks above, not these.
        const bool resumed = ctx.synthesis.replacement_resumable(timbre);
        if (!resumed && !job_engines_compatible(ctx.synthesis, timbre)) return finish(FatStatus::engine_pair, finish_ctx);
        if (engine == nullptr || (!resumed && is_project && !valid_project_part(ctx.synthesis, candidate_, timbre)))
            return finish(FatStatus::damaged, finish_ctx);
        // Staging advances one step per slice: validation, compilation and preparation together exceed a slice.
        const auto status = ctx.synthesis.stage_replacement(timbre, sound.engine, sound.values,
            engine->parameter_layout->count, owns_banks(sound.engine) ? banks : nullptr, true);
        if (status == CoreStatus::staging_continues) return;
        if (status != CoreStatus::applied) return finish(
            status == CoreStatus::binding_transition_active ? FatStatus::busy : FatStatus::recall_fault, finish_ctx);
        job_.phase = Phase::prepare_engine;
        return;
    }
    case Phase::prepare_engine: {
        if (media_changed || superseded) return finish(FatStatus::stale, finish_ctx);
        if (phrase_draft_changed) return finish(FatStatus::stale, finish_ctx);
        if (!revision_current(ctx.synthesis, ctx.config_revision, true)) return finish(FatStatus::busy, finish_ctx);
        if (ctx.synthesis.prepare_binding_transition(timbre) != CoreStatus::applied)
            return finish(FatStatus::recall_fault, finish_ctx);
        const auto remaining = job_.mask >> (timbre + 1);
        if (remaining != 0) {
            job_.next_timbre = static_cast<uint8_t>(timbre + 1 + __builtin_ctz(remaining));
            job_.phase = Phase::stage_sound;
            return;
        }
        if (is_project) {
            if (!ctx.synthesis.begin_project_candidate_adoption(candidate_))
                return finish(FatStatus::busy, finish_ctx);
            job_.acid_payload_staged = 0;
            job_.acid_sequence_committed = false;
            job_.phase = Phase::prepare_sequence;
            return;
        }
        ctx.synthesis.queue_replacement(candidate_, is_project, job_.revision);
        job_.queued_us = now_us;
        job_.phase = Phase::adoption;
        return;
    }
    case Phase::adoption:
        if (step_adoption(now_us, finish_ctx)) return;
        if (ctx.synthesis.replacement_status() == ReplacementStatus::ready &&
            ((!is_project && (media_changed || superseded)) ||
             elapsed(now_us, job_.queued_us, Fat32::job_duration_us))) {
            ctx.synthesis.cancel_replacement();
            return finish(!is_project && (media_changed || superseded) ? FatStatus::stale : FatStatus::timeout,
                          finish_ctx);
        }
        return;
    default: return;
    }
}

void PresetLifecycle::service_idle(uint32_t now_us, const PresetServiceContext& ctx) {
    if (metadata_epoch_ != ctx.storage.epoch()) pending_metadata_mask_ = 0;
    if (pending_metadata_mask_ && !pending_project_b_mask_ && !ctx.operation.audition_active() &&
        ctx.browser.request == PresetRequest::none && midi_recalls_empty() &&
        StorageArbiter::admits(StorageClass::preset_job, live_activity(ctx.admit()))) {
        const auto target = static_cast<uint8_t>(__builtin_ctz(pending_metadata_mask_));
        const auto bit = timbre_bit(target);
        pending_metadata_mask_ &= static_cast<uint8_t>(~bit);
        if (admit(preset::Kind::program, bit, program_addresses_[target], ctx.admit()) != FatStatus::ready)
            return;
        const auto result = ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch,
            job_.kind, job_.slot, now_us, candidate_, job_.project, job_.bank);
        if (result == FatStatus::pending) {
            job_.phase = Phase::project_metadata_read;
            job_.result = result;
        } else ctx.storage_job.release(StorageWorkspaceOwner::lifecycle);
        return;
    }
    if (pending_project_b_mask_ != 0 && morph_ != nullptr &&
        StorageArbiter::admits(StorageClass::preset_job, live_activity(ctx.admit()))) {
        const uint8_t next_t = static_cast<uint8_t>(__builtin_ctz(pending_project_b_mask_));
        pending_project_b_mask_ &= static_cast<uint8_t>(~timbre_bit(next_t));
        const auto addr = morph_->b_address(next_t);
        if (addr.linked()) {
            if (admit(preset::Kind::program, timbre_bit(next_t), addr, ctx.admit()) == FatStatus::ready) {
                const auto res = ctx.storage_job.recall(
                    StorageWorkspaceOwner::lifecycle, ctx.storage, job_.epoch,
                    preset::Kind::program, job_.slot, now_us, candidate_, job_.project, job_.bank);
                if (res == FatStatus::pending) {
                    job_.morph_project_restore = true;
                    job_.phase = Phase::morph_b_read;
                    job_.result = res;
                } else {
                    ctx.storage_job.release(StorageWorkspaceOwner::lifecycle);
                    job_.phase = Phase::idle;
                    morph_->set_b_missing(next_t, addr);
                }
            } else {
                morph_->set_b_missing(next_t, addr);
            }
        }
    }
}
}
