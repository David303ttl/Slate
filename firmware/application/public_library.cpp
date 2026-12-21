/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "public_library.h"
#include "preset_morph.h"
#include "public_pattern_selector.h"
#include "synthesis_runtime.h"
#include <cstring>

namespace slate {
using namespace public_sysex;

enum class LibraryOperation : uint8_t {
    program_audition,
    program_rename,
    program_load,
    program_save,
    morph_load_b,
    morph_clear_b,
    project_init,
    project_load,
    project_save,
    pattern_launch,
    pattern_operation,
    config_save
};

struct LibraryCommand {
    LibraryOperation operation{};
    preset::Kind kind{};
    uint8_t timbre{};
    uint8_t resident_slot{};
    uint8_t target_project{};
    uint8_t expected_project{};
    uint32_t expected_epoch{};
    preset::CatalogAddress address{};
    preset::ProgramName program_name{};
    preset::PatternName pattern_name{};
    PublicMidi::PatternTarget guard{};
    ProgramAction program_action{};
    LibraryPatternAction pattern_action{};
    PresetLifecycle::PatternOperation pattern_op{};
};

namespace {
static_assert(static_cast<uint8_t>(preset::Kind::program) == library_program_kind);
static_assert(static_cast<uint8_t>(preset::Kind::project) == library_project_kind);

enum class EpochCheck : uint8_t { none, before_arbiter, after_arbiter };
enum class AuditionConflict : uint8_t { none, timbre, any_audition_or_bank };

struct LibraryPolicy {
    uint16_t permission_group{};
    EpochCheck epoch_check{};
    AuditionConflict conflict{};
    bool check_sound_guard{};
    bool retire_startup{};
};

constexpr LibraryPolicy policy_for(LibraryOperation op) {
    switch (op) {
    case LibraryOperation::program_audition:
        return {presets_group, EpochCheck::after_arbiter, AuditionConflict::none, false, false};
    case LibraryOperation::program_rename:
        return {presets_group, EpochCheck::after_arbiter, AuditionConflict::timbre, false, true};
    case LibraryOperation::program_load:
    case LibraryOperation::program_save:
        return {presets_group, EpochCheck::after_arbiter, AuditionConflict::timbre, true, true};
    case LibraryOperation::morph_load_b:
        return {presets_group, EpochCheck::after_arbiter, AuditionConflict::timbre, false, true};
    case LibraryOperation::morph_clear_b:
        return {presets_group, EpochCheck::none, AuditionConflict::timbre, false, true};
    case LibraryOperation::project_init:
    case LibraryOperation::project_load:
    case LibraryOperation::project_save:
        return {presets_group, EpochCheck::after_arbiter, AuditionConflict::any_audition_or_bank, false, true};
    case LibraryOperation::pattern_launch:
    case LibraryOperation::pattern_operation:
        return {presets_group, EpochCheck::before_arbiter, AuditionConflict::none, false, false};
    case LibraryOperation::config_save:
        return {editor_group, EpochCheck::none, AuditionConflict::none, false, true};
    }
    return {};
}

bool decode_fixed_name(const uint8_t* wire, uint8_t capacity, char* out) {
    uint8_t length = 0;
    while (length < capacity && wire[length] != 0) ++length;
    if (length == 0) return false;
    for (uint8_t i = 0; i < length; ++i)
        if (!preset::valid_name_char(i, wire[i])) return false;
    for (uint8_t i = length; i < capacity; ++i)
        if (wire[i] != 0) return false;
    std::memset(out, 0, capacity + 1u);
    std::memcpy(out, wire, length);
    return true;
}

ConfirmReason confirm_reason_for(const LibraryCommand& cmd, const SynthesisRuntime& synthesis) {
    const auto owner = synthesis.sequencer().capture_owner();
    if (cmd.kind == preset::Kind::program)
        return owner == cmd.timbre ? ConfirmReason::discard_capture : ConfirmReason::discard_sound;
    return owner != SequencerRuntime::no_capture_owner ? ConfirmReason::discard_capture : ConfirmReason::discard_project;
}

bool decode_program_action(const Request& request, Reply& reply, LibraryCommand& cmd) {
    const auto target = request.message.target;
    if (request.source.port != SLATE_MIDI_USB || (target != Target::a && target != Target::b)) {
        reply.status = Status::unsupported;
        return false;
    }
    const auto action = static_cast<ProgramAction>(request.body[library_header_action_offset]);
    const auto expected_size = library_request_bytes(action);
    if (expected_size == 0 || request.size != expected_size) {
        reply.status = Status::invalid;
        return false;
    }
    const preset::CatalogAddress address{request.body[library_program_bank_offset],
                                         request.body[library_program_slot_offset]};
    const bool needs_slot = action != ProgramAction::morph_clear_b;
    if (address.bank >= preset::bank_count || address.slot > preset::slot_max || (needs_slot && address.slot == 0)) {
        reply.status = Status::invalid;
        return false;
    }
    preset::ProgramName name{};
    if ((action == ProgramAction::save || action == ProgramAction::rename) &&
        !decode_fixed_name(request.body + library_program_named_name_offset, preset::program_name_bytes, name.text)) {
        reply.status = Status::invalid;
        return false;
    }
    const auto timbre = timbre_for(target);
    cmd.kind = preset::Kind::program;
    cmd.timbre = timbre;
    cmd.address = address;
    cmd.program_name = name;
    cmd.guard = {
        preset::Kind::program, timbre, 0,
        load_le(request.body + library_program_expected_sound_incarnation_offset, sizeof(uint32_t)),
        load_le(request.body + library_program_expected_sound_revision_offset, sizeof(uint32_t)),
    };
    cmd.program_action = action;
    if (action == ProgramAction::audition || action == ProgramAction::audition_keep ||
        action == ProgramAction::audition_cancel) {
        cmd.operation = LibraryOperation::program_audition;
    } else if (action == ProgramAction::rename) {
        cmd.operation = LibraryOperation::program_rename;
    } else if (action == ProgramAction::morph_load_b) {
        cmd.operation = LibraryOperation::morph_load_b;
    } else if (action == ProgramAction::morph_clear_b) {
        cmd.operation = LibraryOperation::morph_clear_b;
    } else if (action == ProgramAction::load) {
        cmd.operation = LibraryOperation::program_load;
    } else {
        cmd.operation = LibraryOperation::program_save;
    }
    return true;
}

bool decode_project_action(const Request& request, Reply& reply, LibraryCommand& cmd) {
    if (request.source.port != SLATE_MIDI_USB || request.message.target != Target::device) {
        reply.status = Status::unsupported;
        return false;
    }
    const auto action = static_cast<ProjectAction>(request.body[library_header_action_offset]);
    if (library_request_bytes(action) != request.size) {
        reply.status = Status::invalid;
        return false;
    }
    const auto target_project = request.body[library_project_target_project_offset];
    if (target_project >= preset::project_count) {
        reply.status = Status::invalid;
        return false;
    }
    cmd.kind = preset::Kind::project;
    cmd.target_project = target_project;
    cmd.address = {0, static_cast<uint8_t>(target_project + 1u)};
    cmd.operation = action == ProjectAction::init ? LibraryOperation::project_init :
                    action == ProjectAction::load ? LibraryOperation::project_load :
                    LibraryOperation::project_save;
    return true;
}

bool decode_pattern_action(const Request& request, Reply& reply, LibraryCommand& cmd) {
    const auto kind_wire = request.body[library_header_kind_offset];
    const auto kind = static_cast<preset::Kind>(kind_wire);
    if (!preset::pattern_kind(kind)) {
        reply.status = Status::invalid;
        return false;
    }
    if (request.message.target != Target::pattern) {
        reply.status = Status::unsupported;
        return false;
    }
    const auto action = static_cast<LibraryPatternAction>(request.body[library_header_action_offset]);
    const auto expected_size = library_request_bytes(action);
    if (expected_size == 0 || request.size != expected_size) {
        reply.status = Status::invalid;
        return false;
    }
    if (usb_only(action) && request.source.port != SLATE_MIDI_USB) {
        reply.status = Status::unsupported;
        return false;
    }
    const auto* id_wire = request.body + library_pattern_identity_offset;
    if (id_wire[pattern_identity_kind_offset] != kind_wire) {
        reply.status = Status::invalid;
        return false;
    }
    PatternSelector selector{};
    const auto named = read_pattern_selector(id_wire, selector);
    if (named != Status::ok) {
        reply.status = named;
        return false;
    }
    const PublicMidi::PatternTarget resident{
        selector.kind, selector.timbre, selector.slot,
        load_le(id_wire + pattern_identity_incarnation_offset, sizeof(uint32_t)),
        load_le(id_wire + pattern_identity_revision_offset, sizeof(uint32_t)),
    };
    const bool launch = action == LibraryPatternAction::clear || action == LibraryPatternAction::queue ||
                        action == LibraryPatternAction::requeue || action == LibraryPatternAction::cancel_queue ||
                        action == LibraryPatternAction::return_to_working;
    if (launch && action != LibraryPatternAction::return_to_working && kind != preset::Kind::acid_pattern) {
        reply.status = Status::unsupported;
        return false;
    }
    uint8_t catalog_bank = 0, catalog_slot = 0;
    if (action == LibraryPatternAction::preview || action == LibraryPatternAction::load ||
        action == LibraryPatternAction::save_as || action == LibraryPatternAction::rename ||
        action == LibraryPatternAction::erase) {
        catalog_bank = request.body[library_pattern_slot_bank_offset];
        catalog_slot = request.body[library_pattern_slot_slot_offset];
        if (catalog_bank >= preset::bank_count || catalog_slot == 0 || catalog_slot > preset::slot_max) {
            reply.status = Status::invalid;
            return false;
        }
    }
    preset::PatternName pattern_name{};
    if ((action == LibraryPatternAction::save_as || action == LibraryPatternAction::rename) &&
        !decode_fixed_name(request.body + library_pattern_named_name_offset, acid_pattern_name_capacity,
                           pattern_name.text)) {
        reply.status = Status::invalid;
        return false;
    }
    cmd.kind = kind;
    cmd.timbre = resident.timbre;
    cmd.resident_slot = resident.slot;
    cmd.address = {catalog_bank, catalog_slot};
    cmd.pattern_name = pattern_name;
    cmd.guard = resident;
    cmd.pattern_action = action;
    if (launch) {
        cmd.operation = LibraryOperation::pattern_launch;
        return true;
    }
    cmd.pattern_op = action == LibraryPatternAction::preview ? PresetLifecycle::PatternOperation::preview :
                     action == LibraryPatternAction::load ? PresetLifecycle::PatternOperation::load :
                     action == LibraryPatternAction::save ? PresetLifecycle::PatternOperation::save :
                     action == LibraryPatternAction::save_as ? PresetLifecycle::PatternOperation::save_as :
                     action == LibraryPatternAction::rename ? PresetLifecycle::PatternOperation::rename :
                     PresetLifecycle::PatternOperation::erase;
    cmd.operation = LibraryOperation::pattern_operation;
    return true;
}

struct LibraryJob {
    PresetLifecycle& presets;
    const public_library::Context& ctx;
    const Request& request;
    PublicMidi::Session& session;
    Reply& reply;
    uint32_t now;

    void admit(uint16_t permission_group, const preset::ProgramName& program_name = {},
               LibraryJobKind job_kind = LibraryJobKind::standard);
    void audition(const LibraryCommand& cmd);
    void launch(const LibraryCommand& cmd);
    void run(const LibraryCommand& cmd);
};

void LibraryJob::admit(uint16_t permission_group, const preset::ProgramName& program_name, LibraryJobKind job_kind) {
    ctx.finish.public_midi.advance_transaction(session, request.message.transaction);
    ctx.admit.operation.begin_library(request.source, PublicMidi::Mutation::of(request), program_name,
                                      session.session_generation, permission_group, job_kind);
}

void LibraryJob::audition(const LibraryCommand& cmd) {
    auto& operation = ctx.admit.operation;
    auto& synthesis = ctx.admit.synthesis;
    auto& residency = ctx.finish.residency;
    auto& public_midi = ctx.finish.public_midi;
    const auto timbre = cmd.timbre;
    const auto remember = [&](Status st) {
        reply.status = st;
        public_midi.commit(session, request, reply, now, presets_group);
    };
    const bool same_editor_audition =
        operation.editor_audition_matches(timbre, request.source, session.session_generation);
    const auto& aud = operation.audition();
    if (cmd.program_action == ProgramAction::audition_keep) {
        if (!same_editor_audition || aud.heard_generation == 0 ||
            ((cmd.guard.incarnation != 0 || cmd.guard.revision != 0) &&
             !synthesis.sound_current(timbre, cmd.guard.incarnation, cmd.guard.revision))) {
            return remember(Status::rejected);
        }
        presets.keep_audition(operation, residency, synthesis);
        operation.mark_status_dirty();
        return remember(Status::ok);
    }
    if (cmd.program_action == ProgramAction::audition_cancel) {
        if (!same_editor_audition) return remember(Status::rejected);
        if (aud.heard_generation == 0) {
            presets.restore_original_name(operation, timbre);
            operation.end_audition(residency, synthesis);
            operation.mark_status_dirty();
            return remember(Status::ok);
        }
        admit(presets_group);
        presets.restore_audition(ctx.finish);
        reply.status = Status::busy;
        return;
    }
    if (operation.audition_active() && !same_editor_audition) { reply.status = Status::busy; return; }
    if (!same_editor_audition && !synthesis.sound_current(timbre, cmd.guard.incarnation, cmd.guard.revision))
        return remember(Status::rejected);
    if (same_editor_audition && (cmd.guard.incarnation != 0 || cmd.guard.revision != 0) &&
        !synthesis.sound_current(timbre, cmd.guard.incarnation, cmd.guard.revision))
        return remember(Status::rejected);
    if (synthesis.sound_busy(timbre)) {
        reply.status = Status::busy;
        return;
    }
    if (synthesis.sequencer().capture_owner() == timbre) return remember(Status::rejected);
    presets.retire_startup(ctx.finish);
    const auto admission = presets.admit(preset::Kind::program, timbre_bit(timbre), cmd.address, ctx.admit);
    if (admission != FatStatus::ready) {
        if (admission == FatStatus::busy) reply.status = Status::busy;
        else remember(Status::rejected);
        return;
    }
    if (!same_editor_audition) {
        if (!presets.hold_audition(timbre, synthesis, operation, residency, ctx.admit.storage.epoch())) {
            return remember(Status::rejected);
        }
        operation.bind_editor_audition(request.source, session.session_generation, presets.sound_name(timbre));
    }
    const auto res = presets.start_audition_listen(now, ctx.admit);
    if (res != FatStatus::pending) {
        if (!same_editor_audition) operation.end_audition(residency, synthesis);
        presets.finish(res, ctx.finish);
        return remember(Status::rejected);
    }
    admit(presets_group);
    reply.status = Status::busy;
}

void LibraryJob::launch(const LibraryCommand& cmd) {
    const auto remember = [&](Status st) {
        reply.status = st;
        ctx.finish.public_midi.commit(session, request, reply, now, presets_group);
    };
    if (!StorageArbiter::admits(StorageClass::pattern_launch, ctx.admit.activity)) {
        reply.status = Status::busy;
        return;
    }
    if (!presets.pattern_current(ctx.admit.synthesis, cmd.guard)) return remember(Status::rejected);
    presets.retire_startup(ctx.finish);
    const PatternRevision expected{cmd.guard.incarnation, cmd.guard.revision, cmd.guard.slot, true};
    bool ok = false;
    switch (cmd.pattern_action) {
    case LibraryPatternAction::clear: ok = ctx.admit.synthesis.clear_acid_working_slot(cmd.timbre, expected); break;
    case LibraryPatternAction::queue: ok = ctx.admit.synthesis.queue_acid_slot(cmd.timbre, expected); break;
    case LibraryPatternAction::requeue: ok = ctx.admit.synthesis.requeue_acid_slot(cmd.timbre, expected); break;
    case LibraryPatternAction::cancel_queue: ok = ctx.admit.synthesis.cancel_acid_queue(cmd.timbre, expected); break;
    case LibraryPatternAction::return_to_working: ok = ctx.admit.synthesis.return_to_working(cmd.timbre); break;
    default: break;
    }
    Status st = Status::rejected;
    if (ok) {
        if (cmd.pattern_action == LibraryPatternAction::clear)
            presets.clear_pattern_source_relation(cmd.kind, cmd.timbre, cmd.resident_slot);
        const auto* acid = ctx.admit.synthesis.acid_resident(cmd.timbre);
        const bool staged = cmd.pattern_action == LibraryPatternAction::return_to_working ?
            ctx.admit.synthesis.sequencer().launch_staged(cmd.timbre) :
            (cmd.pattern_action == LibraryPatternAction::queue ||
             cmd.pattern_action == LibraryPatternAction::requeue) &&
                acid != nullptr && acid->queued.valid;
        st = staged ? Status::staged : Status::ok;
        ctx.admit.operation.mark_status_dirty();
    }
    remember(st);
}

void LibraryJob::run(const LibraryCommand& cmd) {
    auto& operation = ctx.admit.operation;
    auto& synthesis = ctx.admit.synthesis;
    const auto& storage = ctx.admit.storage;
    auto& public_midi = ctx.finish.public_midi;
    const auto id = request.message.transaction;
    if (!PublicMidi::admits(session, id)) { reply.status = Status::sequence; return; }
    const auto policy = policy_for(cmd.operation);
    const auto mask = cmd.kind == preset::Kind::project ? all_timbres_mask :
                      cmd.kind == preset::Kind::program ? timbre_bit(cmd.timbre) : uint8_t{0};
    const auto job_kind = cmd.operation == LibraryOperation::project_init ? LibraryJobKind::project_init :
                          cmd.operation == LibraryOperation::program_rename ? LibraryJobKind::program_rename :
                          cmd.operation == LibraryOperation::morph_load_b ? LibraryJobKind::morph_load_b :
                          LibraryJobKind::standard;
    const auto reject = [&] {
        reply.status = Status::rejected;
        public_midi.commit(session, request, reply, now, policy.permission_group);
    };
    const auto admit_library = [&](const preset::ProgramName& program_name = {}) {
        admit(policy.permission_group, program_name, job_kind);
    };
    const auto finish_pending = [&](FatStatus res) {
        if (res == FatStatus::busy) {
            reply.status = Status::busy;
            return false;
        }
        if (res != FatStatus::pending) {
            reject();
            return false;
        }
        admit_library();
        reply.status = Status::busy;
        return true;
    };
    const auto finish_preset_pending = [&](FatStatus res, const preset::ProgramName& program_name = {}) {
        if (res != FatStatus::pending) {
            presets.finish(res, ctx.finish);
            reject();
            return false;
        }
        admit_library(program_name);
        reply.status = Status::busy;
        return true;
    };
    const auto admit_target_preset = [&] {
        const auto admission = presets.admit(cmd.kind, mask, cmd.address, ctx.admit);
        if (admission == FatStatus::ready) return true;
        if (admission == FatStatus::busy) reply.status = Status::busy;
        else reject();
        return false;
    };
    const bool project_epoch_mismatch =
        cmd.expected_project != presets.active_project() || cmd.expected_epoch != storage.epoch();
    if (policy.epoch_check == EpochCheck::before_arbiter && project_epoch_mismatch)
        return reject();
    if (cmd.operation == LibraryOperation::pattern_launch) return launch(cmd);
    const auto& activity = ctx.admit.activity;
    const auto admission_class = policy.conflict == AuditionConflict::any_audition_or_bank ?
        StorageClass::library_project_action : StorageClass::library_action;
    if (!StorageArbiter::admits(admission_class, activity)) {
        reply.status = Status::busy;
        return;
    }
    if (policy.epoch_check == EpochCheck::after_arbiter && project_epoch_mismatch)
        return reject();
    if (cmd.operation == LibraryOperation::program_audition) return audition(cmd);
    if (policy.conflict == AuditionConflict::timbre &&
        !StorageArbiter::admits(StorageClass::library_action, activity, timbre_bit(cmd.timbre))) {
        reply.status = Status::busy;
        return;
    }
    if (policy.check_sound_guard && !synthesis.sound_current(cmd.timbre, cmd.guard.incarnation, cmd.guard.revision)) return reject();
    if (cmd.operation == LibraryOperation::pattern_operation &&
        (cmd.pattern_op == PresetLifecycle::PatternOperation::load ||
         cmd.pattern_op == PresetLifecycle::PatternOperation::save ||
         cmd.pattern_op == PresetLifecycle::PatternOperation::save_as) &&
        !presets.pattern_current(synthesis, cmd.guard))
        return reject();
    if (policy.retire_startup) presets.retire_startup(ctx.finish);

    if (cmd.operation == LibraryOperation::config_save) {
        (void)finish_pending(presets.save(preset::Kind::config, 0, cmd.address, ctx.admit));
        return;
    }
    if (cmd.operation == LibraryOperation::pattern_operation) {
        const auto res = presets.start_pattern_operation(cmd.pattern_op, cmd.kind, cmd.timbre, cmd.resident_slot,
                                                          cmd.address, cmd.pattern_name.text, now, false,
                                                          activity, ctx.admit.config_revision, ctx.finish);
        if (res == FatStatus::confirmation) {
            admit_library();
            const auto reason = cmd.pattern_op == PresetLifecycle::PatternOperation::load ?
                ConfirmReason::discard_sound : ConfirmReason::overwrite_slot;
            operation.open_library_pattern_confirm(
                request.source, session.session_generation, reason, static_cast<uint8_t>(cmd.kind),
                cmd.address.bank, cmd.address.slot, cmd.guard.revision, storage.epoch(), now);
            operation.mark_status_dirty();
            operation.write_confirm_reply(reply);
            public_midi.commit(session, request, reply, now, policy.permission_group);
            return;
        }
        (void)finish_pending(res);
        return;
    }
    if (cmd.operation == LibraryOperation::morph_clear_b) {
        if ((cmd.guard.incarnation != 0 || cmd.guard.revision != 0) &&
            !synthesis.sound_current(cmd.timbre, cmd.guard.incarnation, cmd.guard.revision))
            return reject();
        const bool had = ctx.morph.b_address(cmd.timbre).linked() || ctx.morph.b_loaded(cmd.timbre) ||
            ctx.morph.b_missing(cmd.timbre);
        if (had) ctx.morph.clear_b(cmd.timbre);
        operation.mark_status_dirty();
        reply.status = Status::ok;
        public_midi.commit(session, request, reply, now, policy.permission_group);
        return;
    }
    if (cmd.operation == LibraryOperation::morph_load_b) {
        if ((cmd.guard.incarnation != 0 || cmd.guard.revision != 0) &&
            !synthesis.sound_current(cmd.timbre, cmd.guard.incarnation, cmd.guard.revision))
            return reject();
        const auto res = presets.start_morph_load_b(cmd.timbre, cmd.address, now, ctx.admit);
        if (res != FatStatus::pending) {
            if (res == FatStatus::busy) reply.status = Status::busy;
            else reject();
            return;
        }
        admit_library();
        reply.status = Status::busy;
        return;
    }
    if (cmd.operation == LibraryOperation::program_rename) {
        if (!admit_target_preset()) return;
        (void)finish_preset_pending(presets.start_program_rename_read(now, ctx.admit), cmd.program_name);
        return;
    }

    if (cmd.operation == LibraryOperation::project_init) {
        presets.prepare_project_init_job(cmd.target_project, synthesis, storage.epoch(),
                                         ctx.admit.config_revision, operation.phrase_draft_revision());
    } else if (!admit_target_preset()) {
        return;
    }
    if (cmd.operation == LibraryOperation::program_save || cmd.operation == LibraryOperation::project_save) {
        (void)finish_preset_pending(presets.start_check_save(now, ctx.admit), cmd.program_name);
        return;
    }
    if (presets.needs_confirmation(synthesis, operation)) {
        admit_library(cmd.program_name);
        const bool is_project = cmd.kind == preset::Kind::project;
        const auto reason = confirm_reason_for(cmd, synthesis);
        const auto confirm_target = is_project ? Target::device : (cmd.timbre == 0 ? Target::a : Target::b);
        const auto slot_or_project = is_project ? cmd.target_project : cmd.address.slot;
        const auto observed = is_project ? presets.active_project() : synthesis.sound_incarnation(cmd.timbre);
        const auto confirm_action = cmd.operation == LibraryOperation::project_init ?
            LibraryPresetAction::project_init : LibraryPresetAction::recall;
        presets.begin_confirm_wait();
        operation.open_library_preset_confirm(
            request.source, session.session_generation, is_project, confirm_action, reason, confirm_target,
            static_cast<uint8_t>(cmd.kind), cmd.address.bank, slot_or_project, observed, storage.epoch(), now);
        operation.mark_status_dirty();
        operation.write_confirm_reply(reply);
        public_midi.commit(session, request, reply, now, policy.permission_group);
        return;
    }
    if (cmd.operation == LibraryOperation::project_init) {
        admit_library(cmd.program_name);
        presets.begin_project_initialization(now);
        reply.status = Status::busy;
        return;
    }
    (void)finish_preset_pending(presets.start_recall(now, ctx.admit), cmd.program_name);
}
}  // namespace

namespace public_library {
void action(PresetLifecycle& presets, const Context& ctx, const Request& request, PublicMidi::Session& session,
            Reply& reply, uint32_t now) {
    if (request.message.sequence) { reply.status = Status::sequence; return; }
    if (request.size < library_header_bytes) { reply.status = Status::invalid; return; }
    const auto expected_project = request.body[library_header_expected_project_offset];
    if (expected_project >= preset::project_count) { reply.status = Status::invalid; return; }
    LibraryCommand cmd{};
    cmd.expected_project = expected_project;
    cmd.expected_epoch = load_le(request.body + library_header_expected_media_epoch_offset, sizeof(uint32_t));
    const auto kind_wire = request.body[library_header_kind_offset];
    const bool decoded = kind_wire == library_program_kind ? decode_program_action(request, reply, cmd) :
                         kind_wire == library_project_kind ? decode_project_action(request, reply, cmd) :
                         decode_pattern_action(request, reply, cmd);
    if (!decoded) return;
    LibraryJob{presets, ctx, request, session, reply, now}.run(cmd);
}

void save_config(PresetLifecycle& presets, const Context& ctx, const Request& request,
                 PublicMidi::Session& session, Reply& reply, uint32_t now) {
    LibraryCommand cmd{};
    cmd.kind = preset::Kind::config;
    cmd.address = {0, preset::config_slot};
    cmd.operation = LibraryOperation::config_save;
    LibraryJob{presets, ctx, request, session, reply, now}.run(cmd);
}
}  // namespace public_library
}  // namespace slate
