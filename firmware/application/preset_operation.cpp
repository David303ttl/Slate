/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "preset_operation.h"
#include "elapsed_time.h"
#include "synthesis_runtime.h"
#include "wavetable_residency.h"

namespace slate {
namespace {
using namespace public_sysex;

bool owns_banks(EngineId engine) { return engine_bank_fields(engine).count != 0; }

bool valid_engine_switch(const ConfirmState& confirm, const PublicLibraryJob&, const ConfirmContext& ctx) {
    return ctx.sound_incarnation == confirm.observed_revision &&
           ctx.sound_generation == confirm.expected_sound_revision &&
           ctx.capture_revision == confirm.expected_capture_revision;
}

bool valid_public_import(const ConfirmState&, const PublicLibraryJob&, const ConfirmContext& ctx) {
    return ctx.job_phase_confirm && ctx.job_portable && ctx.job_revision_current_recall &&
           ctx.job_phrase_draft_current;
}

bool valid_library_program(const ConfirmState& confirm, const PublicLibraryJob& library, const ConfirmContext& ctx) {
    return library.active && confirm.media_epoch == ctx.media_epoch && ctx.job_phase_confirm &&
           (confirm.library_action == LibraryPresetAction::save_overwrite ?
                ctx.job_revision_current_save : ctx.job_revision_current_recall);
}

bool valid_library_project(const ConfirmState& confirm, const PublicLibraryJob& library, const ConfirmContext& ctx) {
    return valid_library_program(confirm, library, ctx) && ctx.job_phrase_draft_current;
}

bool valid_library_pattern(const ConfirmState& confirm, const PublicLibraryJob& library, const ConfirmContext& ctx) {
    return library.active && confirm.media_epoch == ctx.media_epoch && ctx.job_phase_confirm &&
           ctx.job_pattern_active && (!ctx.job_pattern_resident || ctx.job_pattern_revision_current);
}

bool valid_always(const ConfirmState&, const PublicLibraryJob&, const ConfirmContext&) { return true; }

ConfirmCancel cancel_public_import(const ConfirmContext& ctx, bool explicit_cancel) {
    if (explicit_cancel || (ctx.job_phase_confirm && ctx.job_portable))
        return {ConfirmOrigin::public_import, FatStatus::stale};
    return {};
}

ConfirmCancel cancel_library_preset(ConfirmOrigin origin, const ConfirmContext& ctx, bool explicit_cancel) {
    if (explicit_cancel) return {origin, FatStatus::ready};
    if (ctx.job_phase_confirm) return {origin, FatStatus::stale};
    return {};
}

ConfirmCancel cancel_library_pattern(const ConfirmContext& ctx, bool explicit_cancel) {
    if (explicit_cancel || (ctx.job_phase_confirm && ctx.job_pattern_active))
        return {ConfirmOrigin::library_pattern, FatStatus::ready};
    return {};
}

bool confirm_valid(const ConfirmState& confirm, const PublicLibraryJob& library, const ConfirmContext& ctx) {
    switch (confirm.origin) {
    case ConfirmOrigin::public_import: return valid_public_import(confirm, library, ctx);
    case ConfirmOrigin::engine_switch: return valid_engine_switch(confirm, library, ctx);
    case ConfirmOrigin::library_program: return valid_library_program(confirm, library, ctx);
    case ConfirmOrigin::library_project: return valid_library_project(confirm, library, ctx);
    case ConfirmOrigin::library_pattern: return valid_library_pattern(confirm, library, ctx);
    case ConfirmOrigin::device_maintenance: return valid_always(confirm, library, ctx);
    case ConfirmOrigin::none: return false;
    }
    return false;
}

ConfirmCancel cancel_action_for(ConfirmOrigin origin, const ConfirmContext& ctx, bool explicit_cancel) {
    switch (origin) {
    case ConfirmOrigin::public_import: return cancel_public_import(ctx, explicit_cancel);
    case ConfirmOrigin::library_program:
    case ConfirmOrigin::library_project: return cancel_library_preset(origin, ctx, explicit_cancel);
    case ConfirmOrigin::library_pattern: return cancel_library_pattern(ctx, explicit_cancel);
    case ConfirmOrigin::engine_switch:
    case ConfirmOrigin::device_maintenance:
    case ConfirmOrigin::none: return {};
    }
    return {};
}
}

void PresetOperation::open_public_import_confirm(Source source, uint32_t session_generation, ConfirmReason reason,
                                                 Target target, uint32_t observed_revision, uint32_t media_epoch,
                                                 uint32_t now) {
    open_confirm(source, session_generation, presets_group, ConfirmOrigin::public_import, reason, target,
                 static_cast<uint8_t>(preset::Kind::program), 0, 0, observed_revision, media_epoch, now);
}

void PresetOperation::open_engine_switch_confirm(Source source, uint32_t session_generation, ConfirmReason reason,
                                                 Target target, uint32_t observed_revision, uint32_t media_epoch,
                                                 uint64_t expected_sound_revision, uint32_t expected_capture_revision,
                                                 int32_t engine_choice, uint32_t now) {
    open_confirm(source, session_generation, editor_group, ConfirmOrigin::engine_switch, reason, target, 0, 0, 0,
                 observed_revision, media_epoch, now);
    confirm_.expected_sound_revision = expected_sound_revision;
    confirm_.expected_capture_revision = expected_capture_revision;
    confirm_.engine_choice = engine_choice;
}

void PresetOperation::open_library_preset_confirm(Source source, uint32_t session_generation, bool project,
                                                  LibraryPresetAction action, ConfirmReason reason, Target target,
                                                  uint8_t kind, uint8_t bank, uint8_t slot_or_project,
                                                  uint32_t observed_revision, uint32_t media_epoch, uint32_t now) {
    open_confirm(source, session_generation, presets_group,
                 project ? ConfirmOrigin::library_project : ConfirmOrigin::library_program,
                 reason, target, kind, bank, slot_or_project, observed_revision, media_epoch, now);
    confirm_.library_action = action;
}

void PresetOperation::open_library_pattern_confirm(Source source, uint32_t session_generation, ConfirmReason reason,
                                                   uint8_t kind, uint8_t bank, uint8_t slot,
                                                   uint32_t observed_revision, uint32_t media_epoch, uint32_t now) {
    open_confirm(source, session_generation, presets_group, ConfirmOrigin::library_pattern, reason,
                 Target::pattern, kind, bank, slot, observed_revision, media_epoch, now);
}

void PresetOperation::open_maintenance_confirm(Source source, uint32_t session_generation,
                                               uint32_t observed_revision, uint32_t media_epoch, uint32_t now) {
    open_confirm(source, session_generation, editor_group, ConfirmOrigin::device_maintenance,
                 ConfirmReason::enter_maintenance, Target::device, 0, 0, 0, observed_revision, media_epoch, now);
}

void PresetOperation::open_confirm(Source source, uint32_t session_generation, uint16_t permission_group,
                                   ConfirmOrigin origin, ConfirmReason reason, Target target, uint8_t kind,
                                   uint8_t bank, uint8_t slot_or_project, uint32_t observed_revision,
                                   uint32_t media_epoch, uint32_t now) {
    uint32_t token = last_confirm_token_;
    do { token = next_token(now, token); } while (token == last_confirm_token_);
    last_confirm_token_ = token;
    confirm_ = {};
    confirm_.source = source;
    confirm_.session_generation = session_generation;
    confirm_.token = token;
    confirm_.issued_us = now;
    confirm_.observed_revision = observed_revision;
    confirm_.media_epoch = media_epoch;
    confirm_.permission_group = permission_group;
    confirm_.reason = reason;
    confirm_.target = target;
    confirm_.kind = kind;
    confirm_.bank = bank;
    confirm_.slot_or_project = slot_or_project;
    confirm_.origin = origin;
    confirm_.active = true;
}

void PresetOperation::write_confirm_reply(Reply& reply) const {
    reply.status = Status::confirm;
    reply.put_le(confirm_confirm_token_offset, confirm_.token, sizeof(uint32_t));
    reply.body[confirm_reason_offset] = static_cast<uint8_t>(confirm_.reason);
    reply.body[confirm_target_offset] = static_cast<uint8_t>(confirm_.target);
    reply.body[confirm_kind_offset] = confirm_.kind;
    reply.body[confirm_bank_offset] = confirm_.bank;
    reply.body[confirm_slot_or_project_offset] = confirm_.slot_or_project;
    reply.put_le(confirm_observed_revision_offset, confirm_.observed_revision, sizeof(uint32_t));
    reply.put_le(confirm_media_epoch_offset, confirm_.media_epoch, sizeof(uint32_t));
    reply.size = confirm_bytes;
}

bool PresetOperation::confirm_matches(Source source, uint32_t session_generation, Target target, uint32_t token) const {
    return confirm_.active && confirm_.source == source && confirm_.session_generation == session_generation &&
           confirm_.target == target && confirm_.token == token;
}

ConfirmState PresetOperation::take_confirm() {
    const auto pending = confirm_;
    confirm_ = {};
    return pending;
}

ConfirmCancel PresetOperation::invalidate_confirm(bool cancel_job, const ConfirmContext& ctx) {
    if (!confirm_.active) return {};
    const auto origin = confirm_.origin;
    confirm_ = {};
    return cancel_job ? cancel_action_for(origin, ctx, false) : ConfirmCancel{};
}

ConfirmCancel PresetOperation::service_confirm(uint32_t now, const ConfirmContext& ctx) {
    if (!confirm_.active) return {};
    const bool valid = !elapsed(now, confirm_.issued_us, confirm_timeout_us) && ctx.session_allowed &&
                       confirm_valid(confirm_, library_, ctx);
    return valid ? ConfirmCancel{} : invalidate_confirm(true, ctx);
}

ConfirmCancel PresetOperation::cancel_confirmed(const ConfirmState& pending, const ConfirmContext& ctx) {
    library_ = {};
    return cancel_action_for(pending.origin, ctx, true);
}

bool PresetOperation::hold_audition(uint8_t timbre, const preset::Sound& captured, uint32_t media_epoch,
                                    bool program_clean, bool project_sound_clean,
                                    WavetableResidency& residency, SynthesisRuntime& synthesis) {
    if (owns_banks(captured.engine) && !residency.hold_original()) return false;
    audition_.original = captured;
    audition_.timbre = timbre;
    synthesis.held_timbre = timbre;
    synthesis.held_engine = captured.engine;
    audition_.epoch = media_epoch;
    audition_.heard_generation = 0;
    audition_.program_clean = program_clean;
    audition_.project_sound_clean = project_sound_clean;
    return true;
}

void PresetOperation::bind_editor_audition(Source source, uint32_t editor_session,
                                           const preset::ProgramName& original_name) {
    audition_.editor = true;
    audition_.editor_source = source;
    audition_.editor_session = editor_session;
    audition_.original_name = original_name;
}

bool PresetOperation::editor_audition_matches(uint8_t timbre, Source source, uint32_t editor_session) const {
    return audition_.timbre == timbre && audition_.editor && audition_.editor_source == source &&
           audition_.editor_session == editor_session;
}

void PresetOperation::record_heard_audition(uint64_t generation, const preset::ProgramName& name,
                                            preset::CatalogAddress address) {
    audition_.heard_generation = generation;
    audition_.heard_name = name;
    audition_.heard_address = address;
}

void PresetOperation::end_audition(WavetableResidency& residency, SynthesisRuntime& synthesis) {
    audition_.timbre = timbre_count;
    audition_.editor = false;
    synthesis.held_timbre = timbre_count;
    synthesis.held_engine = EngineId::unbound;
    residency.release_original();
}

void PresetOperation::keep_audition(uint64_t (&saved_programs)[timbre_count],
                                    preset::ProgramName (&sound_names)[timbre_count],
                                    preset::CatalogAddress (&program_addresses)[timbre_count],
                                    WavetableResidency& residency, SynthesisRuntime& synthesis) {
    const auto timbre = audition_.timbre;
    saved_programs[timbre] = audition_.heard_generation;
    sound_names[timbre] = audition_.heard_name;
    program_addresses[timbre] = audition_.heard_address;
    end_audition(residency, synthesis);
}

bool PresetOperation::restore_needed(const PublicMidi& midi, uint32_t media_epoch, bool panel_browsing,
                                     bool editor_allowed) const {
    if (audition_.timbre >= timbre_count) return false;
    if (audition_.epoch != media_epoch) return true;
    if (audition_.editor)
        return !midi.session_current(audition_.editor_source, audition_.editor_session) || !editor_allowed;
    return !panel_browsing || !audition_mode() || audition_.session != panel_audition_session_;
}

void PresetOperation::begin_library(Source source, const PublicMidi::Mutation& mutation,
                                    const preset::ProgramName& program_name, uint32_t session_generation,
                                    uint16_t permission_group, LibraryJobKind kind) {
    library_ = {source, mutation, program_name, session_generation, permission_group, kind, true};
}

void PresetOperation::finish_library(FatStatus result, bool restore_audition, PublicMidi& midi, uint32_t now) {
    if (!library_.active) return;
    const bool ok = result == FatStatus::loaded || result == FatStatus::located ||
                    result == FatStatus::saved || result == FatStatus::deleted ||
                    (restore_audition && result == FatStatus::ready);
    const Reply reply{ok ? Status::ok :
                      result == FatStatus::stale || result == FatStatus::timeout || result == FatStatus::ready ?
                          Status::cancelled : Status::rejected};
    const auto perm = library_.permission_group ? library_.permission_group : midi_group_bit(preset::MidiGroup::presets);
    midi.remember(library_.source, library_.mutation, reply, now, perm);
    if (confirm_.active && (confirm_.origin == ConfirmOrigin::library_program ||
                            confirm_.origin == ConfirmOrigin::library_project ||
                            confirm_.origin == ConfirmOrigin::library_pattern))
        confirm_ = {};
    library_ = {};
}

void PresetOperation::renew_sources(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                                    const MidiInputBoundary& boundary) {
    const auto renew = [&](Source& src) {
        const auto p = static_cast<uint8_t>(src.port);
        if (p < SLATE_MIDI_PORT_COUNT && src.generation == before[p].generation)
            src.generation = boundary.generations[p];
    };
    renew(library_.source);
    renew(confirm_.source);
    renew(audition_.editor_source);
}
}
