/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
// The Pattern library: every Pattern kind loads, saves, renames and erases its records through one job, and keeps
// one source handle per timbre. A kind supplies only the operations in `pattern_ops`.
#include "preset_lifecycle.h"
#include "bytes_equal.h"
#include "synthesis_runtime.h"
#include <cstring>

namespace slate {
namespace {
using preset::Candidate;
using preset::Kind;

bool assign_pattern_name(preset::PatternName& destination, const char* name) {
    if (name == nullptr) return false;
    uint8_t length = 0;
    while (length <= acid_pattern_name_capacity && name[length] != '\0') ++length;
    if (length == 0 || length > acid_pattern_name_capacity) return false;
    for (uint8_t i = 0; i < length; ++i)
        if (!preset::valid_name_char(i, static_cast<uint8_t>(name[i]))) return false;
    std::memset(destination.text, 0, sizeof(destination.text));
    std::memcpy(destination.text, name, length);
    return true;
}

bool same_pattern_revision(const PatternRevision& left, const PatternRevision& right) {
    return left.valid && right.valid && left.slot == right.slot && left.incarnation == right.incarnation &&
           left.revision == right.revision;
}

struct PatternKindOps {
    Kind kind;
    uint8_t residents;
    bool (*revision)(const SynthesisRuntime& synthesis, uint8_t timbre, uint8_t resident, PatternRevision& revision);
    bool (*capture)(const SynthesisRuntime& synthesis, uint8_t timbre, uint8_t resident, Candidate& candidate);
    uint32_t (*record_crc)(const Candidate& candidate);
};

bool acid_revision(const SynthesisRuntime& synthesis, uint8_t timbre, uint8_t resident, PatternRevision& revision) {
    return synthesis.acid_slot_revision(timbre, resident, revision);
}
bool acid_capture(const SynthesisRuntime& synthesis, uint8_t timbre, uint8_t resident, Candidate& candidate) {
    return synthesis.copy_acid_working_pattern(timbre, resident, candidate.pattern) && valid_acid_pattern(candidate.pattern);
}
uint32_t acid_record_crc(const Candidate& candidate) { return preset::pattern_payload_crc32(candidate.pattern); }

bool linear_revision(const SynthesisRuntime& synthesis, uint8_t timbre, uint8_t resident, PatternRevision& revision) {
    const auto* phrase = synthesis.sequencer().accepted_phrase(timbre);
    const LinearPhrase empty{};
    revision = {synthesis.sequencer().phrase_identity(timbre), preset::phrase_crc32(phrase != nullptr ? *phrase : empty),
                resident, true};
    return true;
}
bool linear_capture(const SynthesisRuntime& synthesis, uint8_t timbre, uint8_t, Candidate& candidate) {
    const auto* phrase = synthesis.sequencer().accepted_phrase(timbre);
    if (phrase == nullptr) return false;
    candidate.phrases[0] = *phrase;
    return true;
}
uint32_t linear_record_crc(const Candidate& candidate) { return preset::phrase_crc32(candidate.phrases[0]); }

bool euclidean_revision(const SynthesisRuntime& synthesis, uint8_t timbre, uint8_t resident, PatternRevision& revision) {
    EuclideanSettings settings{};
    if (!synthesis.sequencer().euclidean_settings(timbre, settings)) return false;
    revision = {synthesis.sequencer().euclidean_revision(timbre), preset::euclidean_crc32(settings), resident, true};
    return true;
}
bool euclidean_capture(const SynthesisRuntime& synthesis, uint8_t timbre, uint8_t, Candidate& candidate) {
    EuclideanSettings settings{};
    if (!synthesis.sequencer().euclidean_settings(timbre, settings)) return false;
    preset::store_euclidean_rhythm(candidate, 0, settings);
    return true;
}
uint32_t euclidean_record_crc(const Candidate& candidate) {
    EuclideanSettings settings{};
    return preset::read_euclidean_rhythm(candidate, 0, settings) ? preset::euclidean_crc32(settings) : 0;
}

constexpr PatternKindOps pattern_ops[] = {
    {Kind::acid_pattern, acid_working_pattern_slot_count, acid_revision, acid_capture, acid_record_crc},
    {Kind::linear_pattern, 1, linear_revision, linear_capture, linear_record_crc},
    {Kind::euclidean_pattern, 1, euclidean_revision, euclidean_capture, euclidean_record_crc},
};
constexpr bool ops_follow_generated_kinds() {
    if (sizeof(pattern_ops) / sizeof(pattern_ops[0]) != preset::pattern_kind_count) return false;
    for (uint8_t index = 0; index < preset::pattern_kind_count; ++index)
        if (static_cast<uint8_t>(pattern_ops[index].kind) != preset::pattern_kinds[index].kind) return false;
    return true;
}
static_assert(ops_follow_generated_kinds(), "Pattern operations must follow the generated Pattern-kind table");

const PatternKindOps* find_ops(Kind kind) {
    return preset::pattern_kind(kind) ? &pattern_ops[preset::pattern_kind_index(kind)] : nullptr;
}
}

uint8_t PresetLifecycle::pattern_resident_count(preset::Kind kind) {
    const auto* ops = find_ops(kind);
    return ops != nullptr ? ops->residents : 0;
}

bool PresetLifecycle::valid_pattern_resident(preset::Kind kind, uint8_t timbre, uint8_t resident_slot) {
    return timbre < timbre_count && resident_slot < pattern_resident_count(kind);
}

bool PresetLifecycle::pattern_revision(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre,
                                       uint8_t resident_slot, PatternRevision& revision) const {
    return valid_pattern_resident(kind, timbre, resident_slot) &&
           find_ops(kind)->revision(synthesis, timbre, resident_slot, revision);
}

bool PresetLifecycle::capture_pattern(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre,
                                      uint8_t resident_slot) {
    return valid_pattern_resident(kind, timbre, resident_slot) &&
           find_ops(kind)->capture(synthesis, timbre, resident_slot, candidate_);
}

uint32_t PresetLifecycle::candidate_pattern_crc(preset::Kind kind) const {
    const auto* ops = find_ops(kind);
    return ops != nullptr ? ops->record_crc(candidate_) : 0;
}

PresetLifecycle::PatternLink& PresetLifecycle::pattern_link(preset::Kind kind, uint8_t timbre) {
    return pattern_links_[preset::pattern_kind_index(kind)][timbre];
}

const PresetLifecycle::PatternLink& PresetLifecycle::pattern_link(preset::Kind kind, uint8_t timbre) const {
    return pattern_links_[preset::pattern_kind_index(kind)][timbre];
}

void PresetLifecycle::link_pattern(preset::Kind kind, uint8_t timbre, const PatternRevision& revision) {
    pattern_link(kind, timbre) = {job_catalog(), candidate_pattern_crc(kind), job_.epoch, revision};
}

void PresetLifecycle::clear_pattern_source_relation(preset::Kind kind, uint8_t timbre, uint8_t resident_slot) {
    if (valid_pattern_resident(kind, timbre, resident_slot) && linked_to(pattern_link(kind, timbre), resident_slot))
        pattern_link(kind, timbre) = {};
}

void PresetLifecycle::clear_pattern_source_relations() {
    for (auto& row : pattern_links_)
        for (auto& link : row) link = {};
}

bool PresetLifecycle::pattern_source_status(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre,
                                            uint8_t resident_slot, uint32_t media_epoch,
                                            PresetLifecycle::PatternSourceStatus& status) const {
    status = {};
    if (!valid_pattern_resident(kind, timbre, resident_slot)) return false;
    const auto& link = pattern_link(kind, timbre);
    status.linked = linked_to(link, resident_slot);
    status.dirty = true;
    if (!status.linked) return true;
    status.catalog = link.catalog;
    status.media_current = link.epoch == media_epoch;
    PatternRevision current{};
    if (!pattern_revision(synthesis, kind, timbre, resident_slot, current)) return false;
    status.dirty = !status.media_current || !same_pattern_revision(current, link.revision);
    return true;
}

bool PresetLifecycle::current_pattern_revision(const SynthesisRuntime& synthesis, uint8_t timbre,
                                               uint8_t resident_slot) const {
    PatternRevision current{};
    return pattern_revision(synthesis, job_.kind, timbre, resident_slot, current) &&
           same_pattern_revision(job_.pattern_revision, current);
}

FatStatus PresetLifecycle::start_pattern_operation(PatternOperation operation, preset::Kind kind, uint8_t timbre,
                                                   uint8_t resident_slot, preset::CatalogAddress catalog,
                                                   const char* name, uint32_t now_us, bool confirmed,
                                                   const StorageActivity& activity, uint32_t config_revision,
                                                   const PresetFinishContext& ctx) {
    if (!preset::pattern_kind(kind)) return FatStatus::range;
    const bool addressed = catalog.slot >= 1 && catalog.slot <= preset::slot_max &&
                           catalog.bank < preset::bank_count;
    if (operation == PatternOperation::none || (operation != PatternOperation::save && !addressed))
        return FatStatus::range;
    const bool resident_operation = operation == PatternOperation::load || operation == PatternOperation::save ||
                                   operation == PatternOperation::save_as;
    if (resident_operation && !valid_pattern_resident(kind, timbre, resident_slot)) return FatStatus::range;
    PatternRevision revision{};
    if (resident_operation && !pattern_revision(ctx.synthesis, kind, timbre, resident_slot, revision))
        return FatStatus::range;
    if (operation == PatternOperation::save) {
        const auto& link = pattern_link(kind, timbre);
        if (!linked_to(link, resident_slot) || link.epoch != ctx.storage.epoch()) return FatStatus::stale;
        catalog = link.catalog;
    }
    const bool has_name = operation == PatternOperation::save_as || operation == PatternOperation::rename;
    preset::PatternName requested_name{};
    if (has_name && !assign_pattern_name(requested_name, name)) return FatStatus::range;
    if (startup_.active) retire_startup(ctx);
    if (!StorageArbiter::admits(StorageClass::pattern_job, activity,
                                resident_operation ? timbre_bit(timbre) : uint8_t{0}))
        return FatStatus::busy;
    const auto available = ctx.storage.availability(ctx.storage.epoch());
    if (available != FatStatus::ready) return available;

    const uint8_t owner = resident_operation ? timbre : 0;
    initialize_job(kind, timbre_bit(owner), ctx.synthesis, ctx.storage.epoch(), config_revision,
                   ctx.operation.phrase_draft_revision());
    auto& job = job_;
    job.slot = catalog.slot;
    job.bank = catalog.bank;
    job.project = active_project_;
    job.pattern_operation = operation;
    job.pattern_resident_slot = resident_operation ? resident_slot : UINT8_MAX;
    job.pattern_revision = revision;
    job.pattern_name = requested_name;
    job.pattern_confirmed = confirmed;
    if (operation == PatternOperation::save) job.pattern_expected_crc = pattern_link(kind, timbre).record_crc;
    if (!preset::initialize_candidate(candidate_, kind)) {
        job.pattern_operation = PatternOperation::none;
        job.phase = Phase::idle;
        return FatStatus::recall_fault;
    }
    candidate_.pattern_name = requested_name;

    bool needs_confirmation = operation == PatternOperation::rename || operation == PatternOperation::erase;
    if (operation == PatternOperation::load) {
        PresetLifecycle::PatternSourceStatus source{};
        if (!pattern_source_status(ctx.synthesis, kind, timbre, resident_slot, ctx.storage.epoch(), source)) {
            job.pattern_operation = PatternOperation::none;
            job.phase = Phase::idle;
            return FatStatus::recall_fault;
        }
        needs_confirmation = source.dirty;
    }
    if (needs_confirmation && !confirmed) {
        job.phase = Phase::confirm;
        return job.result = FatStatus::confirmation;
    }

    FatStatus result = FatStatus::pending;
    switch (operation) {
    case PatternOperation::preview:
    case PatternOperation::load:
    case PatternOperation::save:
    case PatternOperation::rename:
        result = ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, ctx.storage, job.epoch, job.kind,
                                        job.slot, now_us, candidate_, job.project, job.bank);
        if (result == FatStatus::pending) job.phase = Phase::pattern_read;
        break;
    case PatternOperation::save_as:
    case PatternOperation::erase:
        result = ctx.storage_job.check_slot(StorageWorkspaceOwner::lifecycle, ctx.storage, job.epoch, job.kind,
                                            job.slot, now_us, job.project, job.bank);
        if (result == FatStatus::pending) job.phase = Phase::pattern_check;
        break;
    case PatternOperation::none:
    case PatternOperation::midi_launch: return FatStatus::range;
    }
    job.result = result;
    if (result != FatStatus::pending) finish(result, ctx);
    ctx.operation.mark_status_dirty();
    return result;
}

FatStatus PresetLifecycle::confirm_pattern_operation(bool accepted, uint32_t now_us, const PresetFinishContext& ctx) {
    auto& job = job_;
    if (!preset::pattern_kind(job.kind) || job.pattern_operation == PatternOperation::none ||
        job.phase == Phase::idle) return FatStatus::busy;
    if (!accepted) {
        if ((job.phase == Phase::pattern_write || job.phase == Phase::pattern_delete) &&
            ctx.storage.write_started()) return FatStatus::busy;
        ctx.storage_job.cancel_unwritten(StorageWorkspaceOwner::lifecycle, ctx.storage);
        finish(FatStatus::ready, ctx);
        return FatStatus::ready;
    }
    if (job.phase != Phase::confirm) return FatStatus::busy;
    if (job.epoch != ctx.storage.epoch()) return finish(FatStatus::stale, ctx), FatStatus::stale;
    job.pattern_confirmed = true;
    FatStatus result = FatStatus::pending;
    if (job.pattern_operation == PatternOperation::load || job.pattern_operation == PatternOperation::rename) {
        result = ctx.storage_job.recall(StorageWorkspaceOwner::lifecycle, ctx.storage, job.epoch, job.kind,
                                        job.slot, now_us, candidate_, job.project, job.bank);
        if (result == FatStatus::pending) job.phase = Phase::pattern_read;
    } else if (job.pattern_operation == PatternOperation::save_as) {
        job.phase = Phase::pattern_capture;
    } else if (job.pattern_operation == PatternOperation::erase) {
        result = ctx.storage_job.check_slot(StorageWorkspaceOwner::lifecycle, ctx.storage, job.epoch, job.kind,
                                            job.slot, now_us, job.project, job.bank);
        if (result == FatStatus::pending) job.phase = Phase::pattern_check;
    }
    job.result = result;
    ctx.operation.mark_status_dirty();
    return result;
}

void PresetLifecycle::service_pattern_operation(uint32_t now_us, const PresetServiceContext& ctx) {
    auto& job = job_;
    auto& storage = ctx.storage;
    auto& storage_job = ctx.storage_job;
    const auto finish_ctx = ctx.finish();
    if (job.epoch != storage.epoch()) {
        if (storage_job.active()) return;
        return finish(FatStatus::stale, finish_ctx);
    }
    if (job.pattern_operation == PatternOperation::midi_launch &&
        !program_source_current(ctx.synthesis, storage, ctx.operation, ctx.midi))
        return finish(FatStatus::stale, finish_ctx);
    if (job.phase == Phase::confirm) return;
    if (job.phase == Phase::pattern_check) {
        if (storage_job.active()) return;
        const auto checked = storage_job.status();
        if (job.pattern_operation == PatternOperation::save_as) {
            if (checked == FatStatus::occupied && !job.pattern_confirmed) {
                job.phase = Phase::confirm;
                job.result = FatStatus::confirmation;
                if (ctx.operation.library_active()) {
                    const auto& lib = ctx.operation.library();
                    ctx.operation.open_library_pattern_confirm(
                        lib.source, lib.session_generation, public_sysex::ConfirmReason::overwrite_slot,
                        static_cast<uint8_t>(job.kind), job.bank, static_cast<uint8_t>(job.slot),
                        job.pattern_revision.revision, storage.epoch(), now_us);
                }
                ctx.operation.mark_status_dirty();
                return;
            }
            if (checked != FatStatus::occupied && checked != FatStatus::missing)
                return finish(checked, finish_ctx);
            job.phase = Phase::pattern_capture;
            return;
        }
        if (job.pattern_operation != PatternOperation::erase || checked != FatStatus::occupied)
            return finish(checked, finish_ctx);
        const auto result = storage_job.delete_pattern(StorageWorkspaceOwner::lifecycle, storage, job.epoch,
                                                       job.kind, job.slot, now_us, job.project, job.bank);
        if (result != FatStatus::pending) return finish(result, finish_ctx);
        job.phase = Phase::pattern_delete;
        job.result = FatStatus::pending;
        return;
    }
    const auto timbre = job.next_timbre;
    const auto resident_slot = job.pattern_resident_slot;
    const auto begin_write = [&] {
        const auto result = storage_job.save(StorageWorkspaceOwner::lifecycle, storage, job.epoch, job.kind,
                                             job.slot, now_us, candidate_, job.project, job.bank);
        if (result != FatStatus::pending) return finish(result, finish_ctx);
        job.phase = Phase::pattern_write;
        job.result = FatStatus::pending;
    };
    if (job.phase == Phase::pattern_capture) {
        if (!current_pattern_revision(ctx.synthesis, timbre, resident_slot)) return finish(FatStatus::stale, finish_ctx);
        if (!capture_pattern(ctx.synthesis, job.kind, timbre, resident_slot))
            return finish(FatStatus::recall_fault, finish_ctx);
        candidate_.pattern_name = job.pattern_name;
        begin_write();
        return;
    }
    if (job.phase == Phase::pattern_read) {
        if (storage_job.active()) return;
        if (storage_job.status() != FatStatus::loaded)
            return finish(storage_job.status(), finish_ctx);
        const bool working_load = job.pattern_operation == PatternOperation::load;
        const auto complete_working_load = [&] {
            PatternRevision adopted{};
            if (!pattern_revision(ctx.synthesis, job.kind, timbre, resident_slot, adopted))
                return finish(FatStatus::recall_fault, finish_ctx);
            link_pattern(job.kind, timbre, adopted);
            ctx.operation.mark_status_dirty();
            return finish(FatStatus::loaded, finish_ctx);
        };
        if (job.pattern_operation == PatternOperation::midi_launch || working_load) {
            if (working_load) {
                if (!current_pattern_revision(ctx.synthesis, timbre, resident_slot))
                    return finish(FatStatus::stale, finish_ctx);
            } else {
                while (job.next_timbre < timbre_count &&
                       (job.mask & timbre_bit(job.next_timbre)) == 0) ++job.next_timbre;
                if (job.next_timbre >= timbre_count) return finish(FatStatus::loaded, finish_ctx);
            }
            const auto target = working_load ? timbre : job.next_timbre;
            const auto mode = working_load ? PatternLoadMode::replace_working : PatternLoadMode::playback_only;
            const LibraryPlaybackSource source{static_cast<uint8_t>(job.kind), job.bank,
                                               static_cast<uint8_t>(job.slot), true};
            const auto launched = ctx.synthesis.load_pattern(
                target, job.kind, mode, resident_slot, job.pattern_revision, candidate_, source);
            if (launched == PatternLaunchStatus::busy) return;
            if (launched == PatternLaunchStatus::rejected ||
                (working_load && launched == PatternLaunchStatus::skipped))
                return finish(FatStatus::recall_fault, finish_ctx);
            if (working_load) return complete_working_load();
            ++job.next_timbre;
            bool targets_remain = false;
            for (uint8_t t = job.next_timbre; t < timbre_count; ++t)
                targets_remain |= (job.mask & timbre_bit(t)) != 0;
            if (!targets_remain) return finish(FatStatus::loaded, finish_ctx);
            return;
        }
        if (job.pattern_operation == PatternOperation::preview)
            return finish(FatStatus::loaded, finish_ctx);
        if (job.pattern_operation == PatternOperation::save) {
            if (!current_pattern_revision(ctx.synthesis, timbre, resident_slot)) return finish(FatStatus::stale, finish_ctx);
            const auto& link = pattern_link(job.kind, timbre);
            if (!linked_to(link, resident_slot) || link.catalog != job_catalog() ||
                link.record_crc != job.pattern_expected_crc || link.epoch != job.epoch ||
                candidate_pattern_crc(job.kind) != job.pattern_expected_crc)
                return finish(FatStatus::stale, finish_ctx);
            if (!capture_pattern(ctx.synthesis, job.kind, timbre, resident_slot))
                return finish(FatStatus::recall_fault, finish_ctx);
        } else if (job.pattern_operation == PatternOperation::rename) {
            candidate_.pattern_name = job.pattern_name;
        } else return finish(FatStatus::recall_fault, finish_ctx);

        begin_write();
        return;
    }
    if (job.phase == Phase::pattern_write) {
        if (storage_job.active()) return;
        const auto result = storage_job.status();
        if (result == FatStatus::saved &&
            (job.pattern_operation == PatternOperation::save || job.pattern_operation == PatternOperation::save_as)) {
            link_pattern(job.kind, timbre, job.pattern_revision);
        }
        ctx.operation.mark_status_dirty();
        return finish(result, finish_ctx);
    }
    if (job.phase == Phase::pattern_delete) {
        if (storage_job.active()) return;
        const auto result = storage_job.status();
        if (result == FatStatus::deleted) {
            for (uint8_t owner = 0; owner < timbre_count; ++owner)
                if (pattern_link(job.kind, owner).catalog == job_catalog()) pattern_link(job.kind, owner) = {};
        }
        ctx.operation.mark_status_dirty();
        return finish(result, finish_ctx);
    }
    finish(FatStatus::recall_fault, finish_ctx);
}

bool PresetLifecycle::fill_pattern_panel_status(const SynthesisRuntime& synthesis, preset::Kind kind, uint8_t timbre,
                                                  uint8_t resident_slot, uint32_t media_epoch,
                                                  PatternPanelStatus& status) const {
    PresetLifecycle::PatternSourceStatus source{};
    if (!pattern_source_status(synthesis, kind, timbre, resident_slot, media_epoch, source)) return false;
    status = {};
    status.catalog = source.catalog;
    status.linked = source.linked;
    status.dirty = source.dirty;
    status.media_current = source.media_current;
    const auto active = synthesis.active_library_source(timbre);
    const auto queued = synthesis.queued_library_source(timbre);
    status.playback_active = active.valid && active.kind == static_cast<uint8_t>(kind) &&
        active.bank == source.catalog.bank && active.slot == source.catalog.slot;
    status.playback_queued = queued.valid && queued.kind == static_cast<uint8_t>(kind) &&
        queued.bank == source.catalog.bank && queued.slot == source.catalog.slot;
    if (job_.kind == kind && job_.phase != Phase::idle) {
        status.preview = job_catalog();
        status.status = job_.result;
    } else if (job_.kind == kind && job_.result != FatStatus::ready) {
        // Every settled result of the last job of this kind reaches the panel; READY is a cancellation.
        status.preview = job_catalog();
        status.status = job_.result;
    }
    if ((status.status == FatStatus::loaded || status.status == FatStatus::saved) &&
        status.preview == job_catalog())
        status.catalog_name = candidate_.pattern_name;
    return true;
}

FatStatus PresetLifecycle::handle_pattern_panel_request(const PatternPanelRequest& request, uint32_t now_us,
                                                        const StorageActivity& activity, uint32_t config_revision,
                                                        const PresetFinishContext& ctx) {
    if (request.action == PatternPanelAction::cancel)
        return job_.pattern_operation == PatternOperation::none ? FatStatus::ready :
            confirm_pattern_operation(false, now_us, ctx);
    const auto operation = [&] {
        switch (request.action) {
        case PatternPanelAction::preview: return PatternOperation::preview;
        case PatternPanelAction::load: return PatternOperation::load;
        case PatternPanelAction::save: return PatternOperation::save;
        case PatternPanelAction::save_as: return PatternOperation::save_as;
        case PatternPanelAction::rename: return PatternOperation::rename;
        case PatternPanelAction::erase: return PatternOperation::erase;
        case PatternPanelAction::working:
        case PatternPanelAction::cancel: return PatternOperation::none;
        }
        return PatternOperation::none;
    }();
    if (request.confirmed && job_.phase == Phase::confirm && job_.pattern_operation != PatternOperation::none) {
        const bool resident_action = operation == PatternOperation::load ||
            operation == PatternOperation::save || operation == PatternOperation::save_as;
        const bool resident_match = !resident_action ||
            (job_.next_timbre == request.timbre && job_.pattern_resident_slot == request.resident_slot);
        const bool named_action = operation == PatternOperation::save_as || operation == PatternOperation::rename;
        const bool name_match = !named_action || bytes_equal(
            reinterpret_cast<const uint8_t*>(job_.pattern_name.text),
            reinterpret_cast<const uint8_t*>(request.name), sizeof(request.name));
        if (job_.kind != request.kind || job_.pattern_operation != operation || job_catalog() != request.catalog ||
            !resident_match || !name_match) return FatStatus::stale;
        return confirm_pattern_operation(true, now_us, ctx);
    }
    switch (request.action) {
    case PatternPanelAction::preview:
    case PatternPanelAction::load:
    case PatternPanelAction::save_as:
        return start_pattern_operation(operation, request.kind, request.timbre, request.resident_slot,
                                       request.catalog, operation == PatternOperation::save_as ? request.name : nullptr,
                                       now_us, request.confirmed, activity, config_revision, ctx);
    case PatternPanelAction::save:
        return start_pattern_operation(PatternOperation::save, request.kind, request.timbre, request.resident_slot,
                                       {}, nullptr, now_us, true, activity, config_revision, ctx);
    case PatternPanelAction::rename:
        return start_pattern_operation(PatternOperation::rename, request.kind, 0, 0, request.catalog,
                                       request.name, now_us, request.confirmed, activity, config_revision, ctx);
    case PatternPanelAction::erase:
        return start_pattern_operation(PatternOperation::erase, request.kind, 0, 0, request.catalog,
                                       nullptr, now_us, request.confirmed, activity, config_revision, ctx);
    case PatternPanelAction::working:
        return ctx.synthesis.return_to_working(request.timbre) ? FatStatus::ready : FatStatus::stale;
    case PatternPanelAction::cancel: return FatStatus::ready;
    }
    return FatStatus::range;
}
}
