/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "public_sysex_service.h"
#include "byte_order.h"
#include "display_service.h"
#include "editor_catalog.h"
#include "elapsed_time.h"
#include "preset_morph.h"
#include "public_library.h"
#include "public_pattern_selector.h"
#include "reset_contract.h"
#include "synthesis_runtime.h"
#include "timebase.h"
#include "usb_device.h"
#include "wave_bank_work.h"
#include "wavetable_residency.h"
#include <climits>
#include <cstring>

namespace slate {
using namespace public_sysex;
namespace {
bool decode_device_action(const Request& request, Reply& reply, DeviceAction& action) {
    if (request.message.sequence) { reply.status = Status::sequence; return false; }
    if (request.message.target != Target::device) { reply.status = Status::unsupported; return false; }
    if (request.size != device_action_request_bytes) { reply.status = Status::invalid; return false; }
    action = static_cast<DeviceAction>(request.body[device_action_request_action_offset]);
    if (action != DeviceAction::save_config && action != DeviceAction::panic &&
        action != DeviceAction::enter_maintenance) {
        reply.status = Status::invalid;
        return false;
    }
    return true;
}

bool object_target(Target target) {
    return target == Target::a || target == Target::b || target == Target::pattern;
}

uint8_t object_mask(Target target, uint8_t pattern_timbre = 0) {
    return timbre_bit(target == Target::pattern ? pattern_timbre : timbre_for(target));
}

void public_usb_audio_request(const Request& request, Reply& reply) {
    if (request.message.target != Target::device) {
        reply.status = Status::unsupported;
        return;
    }
    if (request.size && request.body[0] > 1) {
        reply.status = Status::invalid;
        return;
    }
    if (request.size) slate_platform_usb_audio_set(request.body[0]);
    const auto mode = slate_platform_usb_audio_mode();
    reply.append_le(mode.enabled, 1);
    reply.append_le(mode.reconnecting, 1);
    reply.append_le(mode.failed, 1);
}
}

PublicEditor::Context PublicSysExService::editor_context(Context& ctx) const {
    const auto& p = ctx.preset;
    return {p.synthesis, p.public_midi, p.midi,     p.midi_tx,          p.operation, ctx.presets, p.storage,
            p.banks,     p.residency,   p.activity, p.finish(), ctx.settings, p.config_revision,  ctx.morph};
}

bool PublicSysExService::public_allowed(const Context& ctx, Source source, uint16_t group) const {
    return source_allowed(ctx.preset.midi, ctx.preset.midi_tx, source, group);
}

uint16_t PublicSysExService::command_permission(const Context& ctx, Source source, Command command) const {
    if (command != Command::confirm_decision) return group(command);
    if (ctx.preset.operation.confirm_active() && ctx.preset.operation.confirm().source == source)
        return ctx.preset.operation.confirm().permission_group;
    const auto& session = ctx.preset.public_midi.session_at(source);
    if (session.generation == source.generation && session.mutation.message.command == Command::confirm_decision &&
        session.permission_group != 0) return session.permission_group;
    const auto ok = [&ctx, source](uint16_t mask) {
        return ctx.preset.midi_tx.allows(source.port, mask) && (ctx.preset.midi.rx_groups(source.port) & mask) != 0;
    };
    if (ok(editor_group)) return editor_group;
    if (ok(presets_group)) return presets_group;
    return 0;
}

bool PublicSysExService::reply_public(const Context& ctx, Source source, Message message, const Reply& reply,
                                      uint16_t permission_override) const {
    const auto permission = permission_override ? permission_override : command_permission(ctx, source, message.command);
    return public_allowed(ctx, source, permission) && ctx.preset.public_midi.queue_reply(source, permission, message, reply);
}

bool PublicSysExService::accept_frame(const Context& ctx, slate_midi_port port, uint8_t cable, uint32_t generation,
                                      const uint8_t* wire, uint32_t count) const {
    Command command{};
    if (!frame_command(wire, count, command)) return false;
    const Source source{generation, port, cable};
    const auto permission = command_permission(ctx, source, command);
    if (permission != 0 && public_allowed(ctx, source, permission))
        (void)ctx.preset.public_midi.receive_frame(source, wire, count);
    return true;
}

void PublicSysExService::retire_source(Context& ctx, slate_midi_port port, uint16_t groups, bool discontinuity) {
    auto& midi = ctx.preset.public_midi;
    const auto state = midi.frame_state();
    const auto req_group = command_permission(ctx, midi.pending_request_source(), midi.pending_request_command());
    if (midi.pending_request_source().port == port && (discontinuity || (groups & req_group)))
        midi.cancel_pending_request();
    if ((state == Frame::State::encoding || state == Frame::State::ready) &&
        midi.reply_source().port == port && (discontinuity || (groups & midi.reply_group()))) midi.cancel_frame();
    auto editor_ctx = editor_context(ctx);
    ctx.public_editor.retire_source(port, groups, discontinuity, editor_ctx);
    ctx.public_object.revoke_source(port, groups, discontinuity);
    if (!ctx.public_object.active()) ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
    if (ctx.catalog.matches_port(port) && (discontinuity || (groups & presets_group)))
        ctx.catalog.cancel(ctx.preset.storage, ctx.preset.banks, ctx.preset.storage_job);
    if (ctx.preset.operation.confirm_active() && ctx.preset.operation.confirm().source.port == port &&
        (discontinuity || (groups & ctx.preset.operation.confirm().permission_group))) {
        ctx.presets.invalidate_confirmation(slate_platform_time_us(), ctx.preset.config_revision, ctx.preset.source(),
                                            ctx.preset.finish());
    }
    if (discontinuity) {
        slate_midi_capture_epoch epoch{};
        if (slate_midi_capture_epoch_snapshot(port, &epoch)) midi.discard_stale_sessions(port, epoch.generation);
    }
}

void PublicSysExService::service_object_capture(Context& ctx) {
    auto& object = ctx.public_object;
    const auto& resident = object.pattern();
    const auto captured = object.target() != Target::pattern ?
        ctx.presets.capture_snapshot(ctx.preset.synthesis, ctx.preset.operation, ctx.browser, ctx.preset.config_revision) :
        ctx.presets.initialize_candidate(resident.kind) && ctx.presets.pattern_current(ctx.preset.synthesis, resident) &&
        ctx.presets.capture_pattern(ctx.preset.synthesis, resident.kind, resident.timbre, resident.slot) &&
        ctx.presets.pattern_current(ctx.preset.synthesis, resident) ?
        FatStatus::ready : FatStatus::range;
    if (captured != FatStatus::pending) {
        auto* codec = ctx.preset.storage_job.borrow_codec(StorageWorkspaceOwner::object_transfer);
        const bool ok = captured == FatStatus::ready && codec != nullptr &&
            codec->begin_write({object.target() == Target::pattern ? resident.kind : preset::Kind::program,
                                preset::Frame::portable, 0}, ctx.presets.candidate()) == preset::Result::working;
        object.finish_capture(ok);
        if (!object.active()) ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
    }
}

bool PublicSysExService::object_request(Context& ctx, const Request& request, Reply& reply, uint32_t now) {
    auto& midi = ctx.preset.public_midi;
    auto& object = ctx.public_object;
    auto& session = midi.session(request.source, now);
    const auto [id, sequence, command, target] = request.message;
    const bool matching = object.matches(request.source, id, target);
    const bool pattern = target == Target::pattern;
    const auto respond = [&reply](Status status) { reply.status = status; return true; };
    if (!object_target(target)) return respond(Status::unsupported);
    switch (command) {
    case Command::export_begin:
    case Command::import_begin: {
        const bool import = command == Command::import_begin;
        if (sequence) return respond(Status::sequence);
        if (request.size != (pattern ? (import ? import_begin_pattern_request_bytes : export_begin_pattern_request_bytes) :
                                       (import ? import_begin_sound_request_bytes : session_bytes)))
            return respond(Status::invalid);
        PublicMidi::PatternTarget pattern_target{};
        if (pattern) {
            const auto* identity = request.body + (import ? import_begin_pattern_request_identity_offset :
                                                            export_begin_pattern_request_identity_offset);
            PatternSelector selector{};
            const auto named = read_pattern_selector(identity, selector);
            if (named != Status::ok) return respond(named);
            pattern_target.kind = selector.kind;
            pattern_target.timbre = selector.timbre;
            pattern_target.slot = selector.slot;
            pattern_target.incarnation = load_le(identity + pattern_identity_incarnation_offset, sizeof(uint32_t));
            pattern_target.revision = load_le(identity + pattern_identity_revision_offset, sizeof(uint32_t));
            if (!ctx.presets.pattern_current(ctx.preset.synthesis, pattern_target)) return respond(Status::rejected);
        } else if (import) {
            pattern_target.incarnation =
                load_le(request.body + import_begin_sound_request_expected_sound_incarnation_offset, sizeof(uint32_t));
            pattern_target.revision =
                load_le(request.body + import_begin_sound_request_expected_sound_revision_offset, sizeof(uint32_t));
            if (!ctx.preset.synthesis.sound_current(timbre_for(target), pattern_target.incarnation, pattern_target.revision))
                return respond(Status::rejected);
        }
        const auto kind = pattern ? pattern_target.kind : preset::Kind::program;
        const auto length = import ? load_le(request.body + (pattern ? import_begin_pattern_request_object_length_offset :
                                                                      import_begin_sound_request_object_length_offset), object_length_bytes) : 0;
        if (import && (length < preset::portable_header_bytes || length > preset::portable_max_bytes(kind)))
            return respond(Status::invalid);
        if (matching)
            return object.handle_existing_begin(import, pattern_target, static_cast<uint16_t>(length), now, reply);
        if (object.active() && object.source() == request.source && object.id() == id)
            return respond(Status::sequence);
        if (!StorageArbiter::admits(StorageClass::object_transfer, ctx.preset.activity.current()))
            return respond(Status::busy);
        if (import && !PublicMidi::admits(session, id)) return respond(Status::sequence);
        auto* codec = ctx.preset.storage_job.borrow_codec(StorageWorkspaceOwner::object_transfer);
        if (codec == nullptr) return respond(Status::busy);
        const auto mask = object_mask(target, pattern_target.timbre);
        ctx.presets.begin_object_candidate(kind, mask, ctx.preset.synthesis, ctx.preset.storage.epoch(),
                                           ctx.preset.config_revision, ctx.preset.operation.phrase_draft_revision());
        if (pattern && !ctx.presets.initialize_candidate(kind)) {
            ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
            return respond(Status::rejected);
        }
        if (import && ctx.presets.begin_candidate_decode(*codec, kind, static_cast<uint16_t>(length)) !=
                          preset::Result::working) {
            ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
            return respond(Status::invalid);
        }
        if (import) midi.advance_transaction(session, id);
        object.begin(import, request.source, target, pattern_target, id, static_cast<uint16_t>(length), now);
        return import || respond(Status::busy);
    }
    case Command::export_chunk:
    case Command::import_chunk: {
        const bool import = command == Command::import_chunk;
        if (!matching) return respond(Status::sequence);
        return object.handle_chunk(import, request, reply, now) == PublicObjectTransfer::ChunkAction::handled;
    }
    case Command::import_commit: {
        const bool importing = object.phase() == PublicObjectTransfer::Phase::importing ||
                               object.publishing();
        const auto chunk_count = object.chunk_count();
        if (!matching || !importing || sequence != chunk_count + 1 || object.last_sequence() != chunk_count)
            return respond(Status::sequence);
        object.touch(now);
        if (object.publishing()) {
            if (ctx.presets.phase() == PresetLifecycle::Phase::confirm) {
                if (ctx.preset.operation.confirm_active() &&
                    ctx.preset.operation.confirm().origin == ConfirmOrigin::public_import) {
                    ctx.preset.operation.write_confirm_reply(reply);
                    return true;
                }
                return respond(Status::confirm);
            }
            return respond(Status::busy);
        }
        if (object.chunk_pending()) return respond(Status::busy);
        auto* codec = ctx.preset.storage_job.borrow_codec(StorageWorkspaceOwner::object_transfer);
        if (codec == nullptr || codec->result() != preset::Result::complete) return respond(Status::invalid);
        if (pattern) {
            const auto& resident = object.pattern();
            bool adopted = false;
            if (ctx.presets.pattern_current(ctx.preset.synthesis, resident)) {
                const PatternRevision expected{resident.incarnation, resident.revision, resident.slot, true};
                const auto selection = ctx.preset.synthesis.load_pattern(
                    resident.timbre, resident.kind, PatternLoadMode::replace_working, resident.slot,
                    expected, ctx.presets.candidate());
                if (selection == PatternLaunchStatus::busy) return respond(Status::busy);
                adopted = selection == PatternLaunchStatus::staged;
            }
            reply.status = adopted ? Status::ok : Status::rejected;
            if (adopted) {
                ctx.presets.clear_pattern_source_relation(resident.kind, resident.timbre, resident.slot);
                ctx.preset.operation.mark_status_dirty();
            }
            midi.commit(session, request, reply, now);
            object.complete();
            ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
            return true;
        }
        if (ctx.public_editor.active() ||
            !StorageArbiter::admits(StorageClass::public_import_commit, ctx.preset.activity.current()))
            return respond(Status::busy);
        if (!ctx.preset.synthesis.sound_current(timbre_for(target), object.pattern().incarnation, object.pattern().revision)) {
            reply.status = Status::rejected;
            midi.commit(session, request, reply, now);
            object.complete();
            ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
            return true;
        }
        ctx.presets.prepare_portable_import(object, object_mask(target), ctx.preset.synthesis, ctx.preset.storage.epoch(),
                                            ctx.preset.config_revision, ctx.preset.operation.phrase_draft_revision());
        object.begin_publishing(PublicMidi::Mutation::of(request), now);
        if (ctx.presets.needs_confirmation(ctx.preset.synthesis, ctx.preset.operation)) {
            const auto target_timbre = timbre_for(target);
            const auto reason = ctx.preset.synthesis.sequencer().capture_owner() == target_timbre ?
                ConfirmReason::discard_capture : ConfirmReason::discard_sound;
            ctx.presets.begin_confirm_wait();
            ctx.preset.operation.open_public_import_confirm(
                request.source, session.session_generation, reason, target,
                ctx.preset.synthesis.sound_incarnation(target_timbre), ctx.preset.storage.epoch(), now);
            ctx.preset.operation.mark_status_dirty();
            ctx.preset.operation.report_program_change(FatStatus::confirmation, ctx.presets.kind(), 0,
                                                       ctx.presets.mask());
            ctx.preset.operation.write_confirm_reply(reply);
            return true;
        }
        ctx.presets.begin_bank_load(ctx.preset.finish());
        return respond(Status::busy);
    }
    case Command::abort:
        if (!matching || sequence) return respond(Status::sequence);
        if (object.publishing()) {
            if (ctx.presets.phase() == PresetLifecycle::Phase::adoption &&
                ctx.preset.synthesis.replacement_status() != ReplacementStatus::ready) return respond(Status::busy);
            ctx.presets.cancel_public_import(ctx.preset.finish());
        } else {
            object.abort();
            ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
        }
        return true;
    default: return respond(Status::unsupported);
    }
}

void PublicSysExService::pattern_request(Context& ctx, const Request& request, Reply& reply) {
    const auto [id, sequence, command, target] = request.message;
    if (target != Target::pattern) { reply.status = Status::unsupported; return; }
    if (sequence) { reply.status = Status::sequence; return; }
    if (request.size != pattern_selector_bytes) { reply.status = Status::invalid; return; }
    PatternSelector selector{};
    const auto named = read_pattern_selector(request.body, selector);
    if (named != Status::ok) { reply.status = named; return; }
    const auto kind = selector.kind;
    const auto timbre = selector.timbre;
    reply.body[pattern_status_reply_selector_offset + pattern_selector_kind_offset] = static_cast<uint8_t>(kind);
    reply.body[pattern_status_reply_selector_offset + pattern_selector_timbre_offset] = timbre;
    reply.body[pattern_status_reply_selector_offset + pattern_selector_slot_offset] = static_cast<uint8_t>(selector.slot + 1u);
    const auto job_status = [&] {
        if (ctx.presets.kind() != kind) return Status::ok;
        switch (ctx.presets.result()) {
        case FatStatus::pending: return Status::busy;
        case FatStatus::confirmation: return Status::confirm;
        case FatStatus::stale:
        case FatStatus::timeout: return Status::cancelled;
        case FatStatus::ready:
        case FatStatus::saved:
        case FatStatus::loaded:
        case FatStatus::deleted: return Status::ok;
        default: return Status::rejected;
        }
    }();
    reply.body[pattern_status_reply_job_offset] = static_cast<uint8_t>(job_status);
    static_assert(pattern_resident_bytes == sizeof(uint8_t) + sizeof(uint32_t) + sizeof(uint32_t));
    static_assert(pattern_working_bytes == sizeof(uint32_t) + sizeof(uint32_t));
    static_assert(pattern_status_reply_bytes == pattern_status_reply_working_offset +
                  acid_working_pattern_slot_count * pattern_working_bytes + pattern_library_source_bytes +
                  pattern_library_source_bytes);
    if (kind == preset::Kind::acid_pattern) {
        const auto* resident = ctx.preset.synthesis.acid_resident(timbre);
        if (resident == nullptr) { reply.status = Status::unsupported; return; }
        const auto write_identity = [&reply](uint16_t offset, uint8_t slot, uint32_t incarnation,
                                                       uint32_t revision, bool valid) {
            if (!valid || slot >= acid_working_pattern_slot_count) {
                reply.body[offset + pattern_resident_slot_offset] = 0;
                reply.put_le(offset + pattern_resident_incarnation_offset, 0, sizeof(uint32_t));
                reply.put_le(offset + pattern_resident_revision_offset, 0, sizeof(uint32_t));
                return;
            }
            reply.body[offset + pattern_resident_slot_offset] = static_cast<uint8_t>(slot + 1u);
            reply.put_le(offset + pattern_resident_incarnation_offset, incarnation, sizeof(uint32_t));
            reply.put_le(offset + pattern_resident_revision_offset, revision, sizeof(uint32_t));
        };
        write_identity(pattern_status_reply_playing_offset, resident->playing.slot, resident->playing.incarnation,
                       resident->playing.revision, resident->playing.valid);
        const auto editor = resident->editor;
        const bool editor_current = editor.valid && editor.slot < acid_working_pattern_slot_count &&
                                    resident->slot_incarnation[editor.slot] == editor.incarnation;
        write_identity(pattern_status_reply_editor_offset, editor.slot, editor.incarnation,
                       editor_current ? resident->working_revision[editor.slot] : 0, editor_current);
        write_identity(pattern_status_reply_staged_offset, resident->staged.slot, resident->staged.incarnation,
                       resident->staged.revision, resident->staged.valid);
        write_identity(pattern_status_reply_queued_offset, resident->queued.slot, resident->queued.incarnation,
                       resident->queued.revision, resident->queued.valid);
        const auto pending = ctx.preset.synthesis.acid_pending_class(timbre);
        reply.body[pattern_status_reply_pending_offset] = pending == LinearPublication::structural ?
            static_cast<uint8_t>(PendingClass::structural) :
            pending == LinearPublication::content ? static_cast<uint8_t>(PendingClass::content) :
            static_cast<uint8_t>(PendingClass::none);
        for (uint16_t slot = 0; slot < acid_working_pattern_slot_count; ++slot) {
            const auto offset = pattern_status_reply_working_offset + slot * pattern_working_bytes;
            reply.put_le(offset + pattern_working_incarnation_offset, resident->slot_incarnation[slot], sizeof(uint32_t));
            reply.put_le(offset + pattern_working_revision_offset, resident->working_revision[slot], sizeof(uint32_t));
        }
    } else {
        PatternRevision current{};
        if (!ctx.presets.pattern_revision(ctx.preset.synthesis, kind, timbre, selector.slot, current)) {
            reply.status = Status::rejected;
            return;
        }
        reply.put_le(pattern_status_reply_working_offset, current.incarnation, sizeof(uint32_t));
        reply.put_le(pattern_status_reply_working_offset + sizeof(uint32_t), current.revision, sizeof(uint32_t));
    }
    const auto write_library_source = [&](uint16_t offset, LibraryPlaybackSource source) {
        if (!source.valid || source.kind != static_cast<uint8_t>(kind)) return;
        reply.body[offset + pattern_library_source_source_kind_offset] = source.kind;
        reply.body[offset + pattern_library_source_bank_offset] = source.bank;
        reply.body[offset + pattern_library_source_slot_offset] = source.slot;
    };
    write_library_source(pattern_status_reply_active_library_offset,
                         ctx.preset.synthesis.sequencer().active_library_source(timbre));
    write_library_source(pattern_status_reply_queued_library_offset,
                         ctx.preset.synthesis.sequencer().queued_library_source(timbre));
    reply.size = pattern_status_reply_bytes;
    reply.status = Status::ok;
}

void PublicSysExService::sequencer_request(Context& ctx, const Request& request, Reply& reply, uint32_t now) {
    const auto [id, sequence, command, target] = request.message;
    if (target != Target::shared) { reply.status = Status::unsupported; return; }
    if (sequence) { reply.status = Status::sequence; return; }
    const auto& sequencer = ctx.preset.synthesis.sequencer();
    if (request.size != sequencer_action_request_bytes) { reply.status = Status::invalid; return; }
    const auto action = static_cast<SequencerAction>(request.body[sequencer_action_request_action_offset]);
    if (!valid_sequencer_action(action)) { reply.status = Status::invalid; return; }
    if (usb_only(action) && request.source.port != SLATE_MIDI_USB) { reply.status = Status::unsupported; return; }
    const auto timbre = request.body[sequencer_action_request_timbre_offset];
    const auto index = request.body[sequencer_action_request_index_offset];
    const auto phrase_identity =
        load_le(request.body + sequencer_action_request_expected_phrase_identity_offset, sizeof(uint32_t));
    const bool structure = action == SequencerAction::insert_before || action == SequencerAction::insert_after ||
                           action == SequencerAction::delete_step;
    const bool transport = action == SequencerAction::transport_start || action == SequencerAction::transport_stop ||
                           action == SequencerAction::transport_continue;
    if (transport) {
        if (timbre != capture_owner_none && timbre >= timbre_count) { reply.status = Status::invalid; return; }
    } else if (timbre >= timbre_count || (structure && index >= linear_phrase_capacity)) {
        reply.status = Status::invalid;
        return;
    }
    auto& midi = ctx.preset.public_midi;
    auto& session = midi.session(request.source, now);
    if (!PublicMidi::admits(session, id)) { reply.status = Status::sequence; return; }
    if (ctx.presets.sequencer_busy()) { reply.status = Status::busy; return; }
    ctx.presets.retire_startup(ctx.preset.finish());
    if (!public_allowed(ctx, request.source, editor_group)) return;
    bool accepted = false;
    Status result_status = Status::ok;
    if (structure) {
        accepted = ctx.preset.synthesis.edit_linear_structure(timbre, index, phrase_identity, static_cast<uint32_t>(action));
        if (accepted && sequencer.pending(timbre)) result_status = Status::staged;
    } else if (transport) {
        const auto transport_command = action == SequencerAction::transport_start ? TransportCommand::start :
            action == SequencerAction::transport_stop ? TransportCommand::stop : TransportCommand::resume;
        ctx.preset.synthesis.command_transport(transport_command);
        accepted = true;
    } else if (action == SequencerAction::note_rearm) {
        accepted = (phrase_identity == 0 || phrase_identity == sequencer.phrase_identity(timbre)) &&
                   ctx.preset.synthesis.rearm_linear_note(timbre);
    } else {
        const auto capture = action == SequencerAction::capture_arm ? CaptureAction::arm :
            action == SequencerAction::capture_rest ? CaptureAction::rest :
            action == SequencerAction::capture_tie ? CaptureAction::tie :
            action == SequencerAction::capture_finish ? CaptureAction::finish : CaptureAction::cancel;
        accepted = (phrase_identity == 0 || phrase_identity == sequencer.phrase_identity(timbre)) &&
                   ctx.preset.synthesis.capture_action(timbre, capture);
    }
    if (accepted) {
        reply.append_le(timbre < timbre_count ? sequencer.phrase_identity(timbre) : 0u, sizeof(uint32_t));
        reply.status = result_status;
        ctx.preset.operation.mark_status_dirty();
    } else reply.status = Status::rejected;
    midi.commit(session, request, reply, now);
}

void PublicSysExService::panel_request(Context& ctx, const Request& request, Reply& reply, uint32_t now) {
    if (request.message.sequence) { reply.status = Status::sequence; return; }
    if (request.source.port != SLATE_MIDI_USB || request.message.target != Target::device) {
        reply.status = Status::unsupported;
        return;
    }
    if (request.size != 0 && request.size != panel_event_bytes) {
        reply.status = Status::invalid;
        return;
    }
    if (request.size == panel_event_bytes) {
        const auto kind = request.body[panel_event_kind_offset];
        const auto control = request.body[panel_event_control_offset];
        const auto raw = request.body[panel_event_value_offset];
        const bool valid = kind == SLATE_PANEL_ENCODER_DELTA ?
            control < SLATE_PANEL_ENCODERS && raw != 0 :
            kind == SLATE_PANEL_BUTTON_EDGE && control < SLATE_PANEL_BUTTONS &&
                (raw == SLATE_PANEL_PRESSED || raw == SLATE_PANEL_RELEASED);
        if (!valid) { reply.status = Status::invalid; return; }
        const auto value = raw <= INT8_MAX ? static_cast<int8_t>(raw) :
            static_cast<int8_t>(static_cast<int>(raw) - (UINT8_MAX + 1));
        panel_input_ = true;
        if (!submit_panel_event(ctx.panel, {now, kind, control, value, 0})) {
            reply.status = Status::busy;
            return;
        }
    }
    static_assert(panel_reply_bytes == display_cells);
    std::memcpy(reply.body, ctx.display_status.cells, panel_reply_bytes);
    reply.size = panel_reply_bytes;
}

bool PublicSysExService::reset_request(Context& ctx, const Request& request, Reply& reply, uint32_t now) {
    const bool reboot = request.message.command == Command::reboot;
    if (request.message.sequence) { reply.status = Status::sequence; return false; }
    if (request.message.target != Target::device || (reboot && request.source.port != SLATE_MIDI_USB)) {
        reply.status = Status::unsupported;
        return false;
    }
    if (request.size != 0 && request.size != reset_token_bytes) {
        reply.status = Status::invalid;
        return false;
    }
    if (reboot && ctx.preset.storage_job.active()) {
        reply.status = Status::busy;
        return false;
    }
    if (request.size == 0) {
        reset_ = {request.source, next_token(now, reset_.token), now, request.message.command};
        reply.append_le(reset_.token, reset_token_bytes);
        return false;
    }
    const bool accepted = reset_.token != 0 && reset_.command == request.message.command &&
        reset_.source == request.source && load_le(request.body, reset_token_bytes) == reset_.token &&
        !elapsed(now, reset_.issued, reset_token_timeout_us);
    reset_ = {};
    if (!accepted) reply.status = Status::rejected;
    return accepted;
}

void PublicSysExService::identify(const PublicMidi::Session& session, Reply& reply) const {
    constexpr uint32_t features = identify_features_sub_mask | identify_features_acid_mask |
        identify_features_wavetable_mask | identify_features_fm_mask | identify_features_cable1_mask;
    static_assert(sizeof(editor_catalog::sha256) == identify_reply_session_generation_offset -
                                                     identify_reply_catalog_sha256_offset);
    reply.put_le(identify_reply_command_bitmap_offset, static_cast<uint32_t>(command_capability_bitmap), sizeof(uint32_t));
    reply.put_le(identify_reply_command_bitmap_offset + sizeof(uint32_t),
                 static_cast<uint32_t>(command_capability_bitmap >> (CHAR_BIT * sizeof(uint32_t))), sizeof(uint32_t));
    reply.put_le(identify_reply_max_body_bytes_offset, max_body_bytes, sizeof(uint16_t));
    reply.put_le(identify_reply_program_max_bytes_offset, program_transfer_max_bytes, sizeof(uint32_t));
    reply.put_le(identify_reply_pattern_max_bytes_offset, pattern_transfer_max_bytes, sizeof(uint32_t));
    reply.put_le(identify_reply_pattern_kind_mask_offset, preset::pattern_kind_mask(), sizeof(uint32_t));
    reply.put_le(identify_reply_feature_flags_offset, features, sizeof(uint32_t));
    std::memcpy(reply.body + identify_reply_catalog_sha256_offset, editor_catalog::sha256,
                sizeof(editor_catalog::sha256));
    reply.put_le(identify_reply_session_generation_offset, session.session_generation, sizeof(uint32_t));
    reply.size = identify_reply_bytes;
}

void PublicSysExService::live_status(Context& ctx, const PublicMidi::Session& session, Reply& reply) {
    const auto& transport = ctx.preset.synthesis.transport();
    const auto& sequencer = ctx.preset.synthesis.sequencer();
    auto* header = reply.body + live_status_reply_header_offset;
    const auto put = [&reply, header](uint16_t offset, uint32_t value, uint8_t bytes) {
        reply.put_le(static_cast<uint16_t>(header - reply.body + offset), value, bytes);
    };
    std::memset(reply.body, 0, live_status_reply_bytes);
    put(live_status_header_session_generation_offset, session.session_generation, sizeof(uint32_t));
    header[live_status_header_active_project_offset] = ctx.presets.active_project();
    put(live_status_header_media_epoch_offset, ctx.preset.storage.epoch(), sizeof(uint32_t));
    const auto media = ctx.preset.storage.status();
    header[live_status_header_media_status_offset] = media == FatStatus::ready ? media_status_mounted :
        media == FatStatus::absent || media == FatStatus::waiting ? media_status_absent : media_status_fault;
    header[live_status_header_transport_state_offset] = static_cast<uint8_t>(transport.state());
    header[live_status_header_clock_source_offset] = static_cast<uint8_t>(transport.source());
    slate_parameter_value tempo{};
    uint32_t tempo_bits = 0;
    if (transport.read_setting(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO, tempo))
        std::memcpy(&tempo_bits, &tempo.continuous, sizeof(tempo_bits));
    put(live_status_header_stored_bpm_offset, tempo_bits, sizeof(uint32_t));
    const auto audio = slate_platform_usb_audio_mode();
    header[live_status_header_device_flags_offset] = static_cast<uint8_t>(
        (audio.enabled ? live_status_device_usb_audio_enabled_mask : 0) |
        (audio.reconnecting ? live_status_device_usb_audio_reconnecting_mask : 0) |
        (audio.failed ? live_status_device_usb_audio_failed_mask : 0) |
        (ctx.presets.config_dirty(ctx.preset.config_revision) ? live_status_device_config_dirty_mask : 0));
    const auto capture_owner = sequencer.capture_owner();
    const bool capture_armed = capture_owner < timbre_count;
    header[live_status_header_capture_owner_offset] = capture_armed ? capture_owner : capture_owner_none;
    header[live_status_header_capture_flags_offset] = capture_armed ? static_cast<uint8_t>(
        live_status_capture_armed_mask |
        (sequencer.draft_length() >= linear_phrase_capacity ? live_status_capture_full_mask : 0u)) : 0u;
    header[live_status_header_capture_length_offset] = capture_armed ? sequencer.draft_length() : 0u;
    ctx.presets.service_confirmation(slate_platform_time_us(), ctx.preset.config_revision, ctx.preset.source(),
                                     ctx.preset.finish());
    if (ctx.preset.operation.confirm_active()) {
        const auto& confirm = ctx.preset.operation.confirm();
        put(live_status_header_pending_confirm_token_offset, confirm.token, sizeof(uint32_t));
        header[live_status_header_pending_confirm_reason_offset] = static_cast<uint8_t>(confirm.reason);
        header[live_status_header_pending_confirm_target_offset] = static_cast<uint8_t>(confirm.target);
    }
    header[live_status_header_asset_pending_offset] =
        ctx.preset.banks.edit_active() || ctx.preset.residency.status() == FatStatus::pending;
    put(live_status_header_config_revision_offset, ctx.preset.config_revision, sizeof(uint32_t));
    const auto revision = ctx.preset.synthesis.musical_revision();
    const bool project_dirty = ctx.presets.dirty(ctx.preset.synthesis, preset::Kind::project, all_timbres_mask, revision);
    static_assert(live_status_reply_bytes == live_status_reply_timbre_offset + timbre_count * live_status_timbre_bytes);
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        const auto offset = static_cast<uint16_t>(live_status_reply_timbre_offset + timbre * live_status_timbre_bytes);
        auto* record = reply.body + offset;
        const auto field = [&reply, offset](uint16_t at, uint32_t value, uint8_t bytes) {
            reply.put_le(static_cast<uint16_t>(offset + at), value, bytes);
        };
        slate_parameter_value mode{}, trigger{};
        (void)sequencer.read_setting(timbre, SLATE_PARAMETER_LINEAR_MODE, mode);
        (void)ctx.preset.synthesis.read_performance_setting(timbre, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger);
        record[live_status_timbre_active_engine_offset] = static_cast<uint8_t>(ctx.preset.synthesis.bound_engine(timbre));
        field(live_status_timbre_sound_incarnation_offset, ctx.preset.synthesis.sound_incarnation(timbre), sizeof(uint32_t));
        field(live_status_timbre_sound_revision_offset,
              static_cast<uint32_t>(ctx.preset.synthesis.sound_revision(timbre)), sizeof(uint32_t));
        const bool auditioning_timbre = ctx.preset.operation.audition_timbre() == timbre;
        record[live_status_timbre_state_flags_offset] = static_cast<uint8_t>(
            (ctx.preset.operation.category_dirty(timbre) ||
             ctx.presets.dirty(ctx.preset.synthesis, preset::Kind::program, timbre_bit(timbre), revision) ?
                 live_status_state_program_dirty_mask : 0) |
            (project_dirty ? live_status_state_project_dirty_mask : 0) |
            (auditioning_timbre ? live_status_state_audition_mask : 0) |
            (auditioning_timbre && ctx.preset.operation.audition().editor ?
                 live_status_state_editor_audition_mask : 0));
        record[live_status_timbre_seq_mode_offset] = static_cast<uint8_t>(mode.discrete);
        record[live_status_timbre_seq_trigger_offset] = static_cast<uint8_t>(trigger.discrete);
        const auto* working = sequencer.accepted_phrase(timbre);
        const auto* active = sequencer.committed_phrase(timbre);
        const bool linear = sequencer.linear_mode(timbre);
        record[live_status_timbre_working_length_offset] = working ? working->length : 0;
        record[live_status_timbre_active_length_offset] = linear && active ? active->length : 0;
        record[live_status_timbre_active_playhead_offset] = linear ? sequencer.position(timbre) : 0;
        record[live_status_timbre_pending_class_offset] = static_cast<uint8_t>(sequencer.pending_class(timbre));
        field(live_status_timbre_phrase_identity_offset, sequencer.phrase_identity(timbre), sizeof(uint32_t));
        field(live_status_timbre_source_steps_offset, sequencer.source_steps(timbre), sizeof(uint32_t));
        field(live_status_timbre_consumed_events_offset, sequencer.consumed_events(timbre), sizeof(uint32_t));
        const auto program_address = ctx.presets.program_address(timbre);
        record[live_status_timbre_program_bank_offset] = program_address.bank;
        record[live_status_timbre_program_slot_offset] = program_address.slot;
        static_assert(preset::program_name_bytes ==
                      live_status_timbre_wavetable_selections_offset - live_status_timbre_sound_name_offset);
        std::memcpy(record + live_status_timbre_sound_name_offset, ctx.presets.sound_name(timbre).text,
                    preset::program_name_bytes);
        static_assert(live_status_timbre_wavetable_selections_offset + maximum_engine_banks * asset_selection_bytes ==
                      live_status_timbre_morph_bank_offset);
        static_assert(live_status_timbre_morph_state_offset + 1u == live_status_timbre_bytes);
        const auto b_address = ctx.morph.b_address(timbre);
        record[live_status_timbre_morph_bank_offset] = b_address.bank;
        record[live_status_timbre_morph_slot_offset] = b_address.slot;
        record[live_status_timbre_morph_state_offset] = static_cast<uint8_t>(ctx.morph.state(timbre));
        const auto& prepared = ctx.preset.synthesis.active_controls(timbre)->prepared;
        const auto& banks = engine_bank_fields(ctx.preset.synthesis.bound_engine(timbre));
        for (uint8_t slot = 0; slot < banks.count; ++slot) {
            const auto& bank = *prepared_bank(banks, prepared, slot);
            auto* selection = record + live_status_timbre_wavetable_selections_offset + slot * asset_selection_bytes;
            selection[asset_selection_bank_number_offset] = bank.number;
            if (bank.pcm == nullptr) continue;
            selection[asset_selection_kind_offset] = bank.kind;
            selection[asset_selection_frame_count_offset] = bank.source_frames;
            selection[asset_selection_effective_frame_offset] = bank.source_frame;
        }
    }
    reply.size = live_status_reply_bytes;
}

void PublicSysExService::session_renew(Context& ctx, const Request& request, PublicMidi::Session& session,
                                         Reply& reply, uint32_t now) {
    auto& midi = ctx.preset.public_midi;
    const bool unresolved = (!ctx.public_object.idle() && ctx.public_object.source() == request.source) ||
                            ctx.public_editor.active_for(request.source) ||
                            (ctx.preset.operation.library_active() &&
                             ctx.preset.operation.library().source == request.source) ||
                            ctx.catalog.active_for(request.source);
    if (load_le(request.body + session_renew_request_expected_generation_offset, sizeof(uint32_t)) !=
        session.session_generation) { reply.status = Status::rejected; return; }
    if (unresolved) { reply.status = Status::busy; return; }
    if (ctx.preset.operation.confirm_active() && ctx.preset.operation.confirm().source == request.source) {
        ctx.presets.invalidate_confirmation(now, ctx.preset.config_revision, ctx.preset.source(), ctx.preset.finish());
    }
    midi.renew(session, now);
    reply.put_le(session_renew_reply_session_generation_offset, session.session_generation, sizeof(uint32_t));
    reply.size = session_renew_reply_bytes;
    midi.remember(request.source, PublicMidi::Mutation::of(request), reply, now);
}

void PublicSysExService::perform_panic(Context& ctx) {
    slate_midi_capture_epoch before[SLATE_MIDI_PORT_COUNT]{};
    const bool had_before = slate_midi_capture_epoch_snapshots(before);
    ctx.preset.synthesis.panic(ctx.preset.midi);
    MidiInputBoundary boundary{};
    if (begin_midi_input_boundary(ctx.preset.midi, boundary)) {
        for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
            (void)acknowledge_midi_recovery(ctx.preset.midi, boundary, static_cast<slate_midi_port>(port),
                                            boundary.generations[port]);
            ctx.presets.reset_program_source(port, boundary.generations[port]);
        }
        if (had_before) {
            ctx.preset.public_midi.renew_port_generations(before, boundary);
            ctx.public_object.renew_source(before, boundary);
            ctx.public_editor.renew_source(before, boundary);
            ctx.catalog.renew_source(before, boundary);
            ctx.preset.operation.renew_sources(before, boundary);
        }
    }
    ctx.preset.operation.mark_status_dirty();
}

bool PublicSysExService::execute_confirmed_action(Context& ctx, const ConfirmState& pending, const Request& request,
                                                    Reply& reply, uint32_t now, bool& remember_reply) {
    remember_reply = true;
    const auto finish_ctx = ctx.preset.finish();
    switch (pending.origin) {
    case ConfirmOrigin::public_import:
        ctx.presets.confirm_public_import(now, ctx.preset.config_revision, ctx.preset.midi, ctx.preset.midi_tx, finish_ctx);
        if (ctx.presets.active()) {
            ctx.public_object.set_commit(PublicMidi::Mutation::of(request));
            reply.status = Status::busy;
            remember_reply = false;
            return true;
        }
        reply.status = Status::cancelled;
        return true;
    case ConfirmOrigin::engine_switch: {
        slate_parameter_value choice{};
        choice.discrete = pending.engine_choice;
        auto ed_ctx = editor_context(ctx);
        return ctx.public_editor.confirm_engine_switch(request, timbre_for(pending.target), choice, now, ed_ctx, reply);
    }
    case ConfirmOrigin::library_program:
    case ConfirmOrigin::library_project:
        ctx.preset.operation.set_library_mutation(PublicMidi::Mutation::of(request));
        if (pending.library_action == LibraryPresetAction::save_overwrite) {
            ctx.presets.begin_library_save_capture();
            reply.status = Status::busy;
            remember_reply = false;
            return true;
        }
        if (pending.library_action == LibraryPresetAction::project_init) {
            ctx.presets.begin_project_initialization(now);
            reply.status = Status::busy;
            remember_reply = false;
            return true;
        }
        if (pending.library_action == LibraryPresetAction::recall) {
            const auto res = ctx.presets.start_recall(now, ctx.preset.admit());
            if (res == FatStatus::pending) {
                reply.status = Status::busy;
                remember_reply = false;
                return true;
            }
            ctx.presets.finish(res, finish_ctx);
            reply.status = res == FatStatus::loaded ? Status::ok : Status::rejected;
            return true;
        }
        ctx.presets.finish(FatStatus::recall_fault, finish_ctx);
        reply.status = Status::rejected;
        return true;
    case ConfirmOrigin::library_pattern: {
        ctx.preset.operation.set_library_mutation(PublicMidi::Mutation::of(request));
        const auto res = ctx.presets.confirm_pattern_operation(true, now, finish_ctx);
        if (res == FatStatus::pending) {
            reply.status = Status::busy;
            remember_reply = false;
            return true;
        }
        reply.status = res == FatStatus::loaded || res == FatStatus::saved || res == FatStatus::deleted ?
            Status::ok : Status::rejected;
        return true;
    }
    case ConfirmOrigin::device_maintenance:
        requested_reset_ = ResetKind::maintenance;
        return false;
    case ConfirmOrigin::none:
        break;
    }
    reply.status = Status::rejected;
    return true;
}

bool PublicSysExService::confirm_decision_request(Context& ctx, const Request& request, PublicMidi::Session& session,
                                                  Reply& reply, uint32_t now) {
    const auto [id, sequence, command, target] = request.message;
    if (sequence) { reply.status = Status::sequence; return true; }
    if (request.size != confirm_decision_request_bytes) { reply.status = Status::invalid; return true; }
    const auto token = load_le(request.body + confirm_decision_request_confirm_token_offset, sizeof(uint32_t));
    const auto decision_wire = request.body[confirm_decision_request_decision_offset];
    if (decision_wire > static_cast<uint8_t>(ConfirmDecision::confirm)) { reply.status = Status::invalid; return true; }
    if (!PublicMidi::admits(session, id)) { reply.status = Status::sequence; return true; }
    ctx.presets.service_confirmation(now, ctx.preset.config_revision, ctx.preset.source(), ctx.preset.finish());
    const auto perm = command_permission(ctx, request.source, Command::confirm_decision);
    if (!ctx.preset.operation.confirm_matches(request.source, session.session_generation, target, token)) {
        reply.status = Status::rejected;
        ctx.preset.public_midi.commit(session, request, reply, now, perm);
        return true;
    }
    const auto confirm_ctx = ctx.presets.confirm_context(
        ctx.preset.synthesis, ctx.preset.storage, ctx.preset.operation, ctx.preset.source(), ctx.preset.config_revision);
    const auto pending = ctx.preset.operation.take_confirm();
    ctx.preset.public_midi.advance_transaction(session, id);
    if (static_cast<ConfirmDecision>(decision_wire) == ConfirmDecision::cancel) {
        ctx.presets.apply_confirm_cancel(ctx.preset.operation.cancel_confirmed(pending, confirm_ctx), now,
                                         ctx.preset.finish());
        reply.status = Status::cancelled;
        ctx.preset.public_midi.commit(session, request, reply, now, pending.permission_group);
        ctx.preset.operation.mark_status_dirty();
        return true;
    }
    bool remember_reply = true;
    if (!execute_confirmed_action(ctx, pending, request, reply, now, remember_reply)) return false;
    if (remember_reply)
        ctx.preset.public_midi.remember(request.source, PublicMidi::Mutation::of(request), reply, now,
                                 pending.permission_group);
    return true;
}

void PublicSysExService::device_action_request(Context& ctx, const Request& request, PublicMidi::Session& session,
                                                 Reply& reply, uint32_t now) {
    DeviceAction action{};
    if (!decode_device_action(request, reply, action)) return;
    if (action == DeviceAction::save_config) {
        return public_library::save_config(ctx.presets, {ctx.preset.admit(), ctx.preset.finish(), ctx.morph},
                                           request, session, reply, now);
    }
    if (!PublicMidi::admits(session, request.message.transaction)) { reply.status = Status::sequence; return; }
    if (action == DeviceAction::panic) {
        perform_panic(ctx);
        ctx.preset.public_midi.commit(session, request, reply, now, editor_group);
        return;
    }
    if (!StorageArbiter::admits(StorageClass::device_maintenance, ctx.preset.activity.current())) {
        reply.status = Status::busy;
        return;
    }
    ctx.preset.operation.open_maintenance_confirm(request.source, session.session_generation, ctx.preset.config_revision,
                                                  ctx.preset.storage.epoch(), now);
    ctx.preset.operation.mark_status_dirty();
    ctx.preset.operation.write_confirm_reply(reply);
    ctx.preset.public_midi.commit(session, request, reply, now, editor_group);
}

void PublicSysExService::service(Context& ctx, uint32_t now) {
    using Transfer = PublicObjectTransfer::Phase;
    auto& midi = ctx.preset.public_midi;
    auto& object = ctx.public_object;
    switch (midi.frame_state()) {
    case Frame::State::decoding:
        midi.decode_slice();
        return;
    case Frame::State::encoding:
        midi.encode_slice(object.chunk_data());
        return;
    case Frame::State::ready:
        if (!public_allowed(ctx, midi.reply_source(), midi.reply_group()) ||
            ctx.preset.midi_tx.submit(midi.reply_source().port, midi.reply_source().cable, midi.reply_source().generation,
                               midi.reply_group(), now, midi.frame_data(), midi.frame_size()))
            midi.cancel_frame();
        return;
    case Frame::State::idle: break;
    }
    auto ed_ctx = editor_context(ctx);
    if (ctx.public_editor.service(now, ed_ctx)) return;
    ctx.presets.service_confirmation(now, ctx.preset.config_revision, ctx.preset.source(), ctx.preset.finish());
    ctx.catalog.service(now, public_allowed(ctx, ctx.catalog.source(), presets_group),
                        ctx.preset.storage, ctx.preset.banks, ctx.preset.storage_job, ctx.presets);
    if (midi.frame_state() != Frame::State::idle) return;
    object.expire_if_stale(now, public_allowed(ctx, object.source(), presets_group));
    if (!object.active()) ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
    if (object.phase() == Transfer::capture) {
        service_object_capture(ctx);
        return;
    }
    if (object.phase() == Transfer::prepare) {
        if (auto* codec = ctx.preset.storage_job.borrow_codec(StorageWorkspaceOwner::object_transfer))
            object.service_prepare(*codec);
        if (!object.active()) ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
        return;
    }
    if (object.active() && object.chunk_pending()) {
        PublicObjectTransfer::ChunkReply chunk{};
        auto* codec = ctx.preset.storage_job.borrow_codec(StorageWorkspaceOwner::object_transfer);
        if (codec == nullptr || !object.service_chunk(*codec, chunk) || ctx.preset.midi_tx.replying()) return;
        if (reply_public(ctx, object.source(), chunk.message, chunk.reply)) {
            object.finish_chunk(chunk, now);
            if (!object.active()) ctx.preset.storage_job.release(StorageWorkspaceOwner::object_transfer);
        }
        return;
    }
    if (!midi.has_queued_request() || ctx.preset.midi_tx.replying()) return;
    midi.consume_queued_request();
    const auto& request = midi.queued_request();
    const auto [id, sequence, command, target] = request.message;
    const auto permission = command_permission(ctx, request.source, command);
    if (!public_allowed(ctx, request.source, permission)) return;
    Reply reply{};
    auto& session = midi.session(request.source, now);
    const bool terminal_retry = command == Command::parameter_write || command == Command::import_commit ||
                                command == Command::sequencer_action || command == Command::session_renew ||
                                command == Command::library_action || command == Command::confirm_decision ||
                                command == Command::device_action;
    Status confirm_retry_status{};
    if (request.size < minimum_request_bytes(command) || request.size > maximum_request_bytes(command)) {
        reply.status = Status::invalid;
    } else if (usb_only(command) && request.source.port != SLATE_MIDI_USB) {
        reply.status = Status::unsupported;
    } else if (ctx.preset.operation.library_active() &&
               ctx.preset.operation.library().source == request.source &&
               ctx.preset.operation.library().mutation.message.transaction == id &&
               (command == Command::library_action || command == Command::confirm_decision ||
                command == Command::device_action)) {
        if (!ctx.preset.operation.library().mutation.matches(request)) reply.status = Status::sequence;
        else if (ctx.preset.operation.confirm_active() && ctx.preset.operation.confirm().source == request.source)
            ctx.preset.operation.write_confirm_reply(reply);
        else reply.status = Status::busy;
    } else if (command == Command::confirm_decision &&
               ctx.public_editor.matches_confirm_retry(request.source, id, request, confirm_retry_status)) {
        reply.status = confirm_retry_status;
    } else if (command == Command::confirm_decision &&
               object.matches_confirm_retry(request.source, id, request, confirm_retry_status)) {
        reply.status = confirm_retry_status;
    } else if (terminal_retry && midi.replay_terminal_reply(session, request, reply, now)) {
    } else if (session_bound(command) &&
               load_le(request.body, session_generation_bytes) != session.session_generation) {
        // A frame of another session, including one from before a reboot or renewal, never reaches its owner.
        reply.status = Status::sequence;
    } else if (command == Command::identify || command == Command::live_status ||
               command == Command::session_renew) {
        if (sequence) reply.status = Status::sequence;
        else if (target != Target::device) reply.status = Status::unsupported;
        else if (command == Command::identify) identify(session, reply);
        else if (command == Command::live_status) live_status(ctx, session, reply);
        else session_renew(ctx, request, session, reply, now);
    } else if (command == Command::asset_list) {
        ctx.catalog.handle_asset_list(request, reply, now, ctx.preset.storage, ctx.preset.banks,
                                      ctx.preset.activity.current());
    } else if (command == Command::catalog_list) {
        ctx.catalog.handle_catalog_list(request, reply, now, ctx.preset.storage, ctx.preset.banks, ctx.preset.storage_job,
                                        ctx.presets.active_project(),
                                        ctx.preset.activity.current());
    } else if (command == Command::library_action) {
        public_library::action(ctx.presets, {ctx.preset.admit(), ctx.preset.finish(), ctx.morph},
                               request, session, reply, now);
    } else if (command == Command::device_action) {
        device_action_request(ctx, request, session, reply, now);
    } else if (command == Command::confirm_decision) {
        if (!confirm_decision_request(ctx, request, session, reply, now)) return;
    } else if (command == Command::parameter_read) {
        if (!ctx.public_editor.read(request, reply, now, ed_ctx)) {
            midi.hold_queued_request();
            return;
        }
    } else if (command == Command::parameter_write) {
        if (!ctx.public_editor.write(request, reply, now, ed_ctx)) return;
    } else if (command == Command::pattern_status) {
        pattern_request(ctx, request, reply);
    } else if (command == Command::sequencer_action) {
        sequencer_request(ctx, request, reply, now);
    } else if (command == Command::rom_dfu || command == Command::reboot) {
        // An accepted reset has no reply; re-enumeration acknowledges it.
        if (reset_request(ctx, request, reply, now))
            requested_reset_ = command == Command::reboot ? ResetKind::reboot : ResetKind::rom_dfu;
        else (void)reply_public(ctx, request.source, request.message, reply);
        return;
    } else if (command == Command::usb_audio) {
        public_usb_audio_request(request, reply);
    } else if (command == Command::panel) {
        panel_request(ctx, request, reply, now);
    } else if (!object_request(ctx, request, reply, now)) return;
    (void)reply_public(ctx, request.source, request.message, reply, permission);
}
}
