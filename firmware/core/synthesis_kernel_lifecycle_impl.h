/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SYNTHESIS_KERNEL_LIFECYCLE_IMPL_H
#define SLATE_SYNTHESIS_KERNEL_LIFECYCLE_IMPL_H

namespace slate {
template<class Registry> void BasicSynthesisKernel<Registry>::silence_members() {
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        timbres_[timbre].binding_fade.initialize();
        if (timbres_[timbre].entry != nullptr)
            timbres_[timbre].entry->operations->set_accent_latch(
                timbres_[timbre].active_state(), false);
        if (slots_[timbre].occupied) (void)retire_slot(slots_[timbre], timbres_[timbre], false);
    }
}

template<class Registry> void BasicSynthesisKernel<Registry>::silence_captured_member(
    uint8_t timbre, PhysicalVoiceHandle handle) {
    Slot* slot = nullptr;
    if (validate_handle(timbre, handle, slot, false) != CoreStatus::applied) return;
    timbres_[timbre].entry->operations->set_accent_latch(timbres_[timbre].active_state(), false);
    (void)retire_slot(*slot, timbres_[timbre], false);
}

template<class Registry> CoreStatus BasicSynthesisKernel<Registry>::validate_handle(
    uint8_t timbre_id, const PhysicalVoiceHandle& handle, Slot*& slot, bool require_open_gate) {
    slot = nullptr;
    if (timbre_id >= timbre_count) return CoreStatus::invalid_timbre;
    if (handle.reserved != 0 || handle.slot_index != timbre_id ||
        handle.timbre_id != timbre_id || handle.slot_incarnation == 0 ||
        handle.engine_generation == 0 || Registry::find(handle.engine_id) == nullptr)
        return CoreStatus::invalid_physical_voice_handle;
    auto& timbre = timbres_[timbre_id];
    if (handle.engine_generation != timbre.generation) return CoreStatus::stale_engine_generation;
    if (timbre.quarantined) return CoreStatus::quarantined;
    if (timbre.entry == nullptr) return CoreStatus::engine_unavailable;
    if (handle.engine_id != timbre.binding) return CoreStatus::stale_physical_voice_handle;
    auto& candidate = slots_[timbre_id];
    if (!candidate.occupied || (require_open_gate && !candidate.handle_valid) ||
        candidate.incarnation != handle.slot_incarnation)
        return CoreStatus::stale_physical_voice_handle;
    if (candidate.quarantined) return CoreStatus::quarantined;
    slot = &candidate;
    return CoreStatus::applied;
}

[[gnu::always_inline]] inline bool validate_note_input(uint8_t timbre_id, const TimedEngineNoteAction& action,
                                                      uint16_t block_frames, CoreResult& result) {
    if (timbre_id >= timbre_count) {
        result.status = CoreStatus::invalid_timbre;
        return false;
    }
    if (block_frames == 0 || block_frames > SLATE_AUDIO_BLOCK_FRAMES ||
        action.frame_offset >= block_frames || !valid_engine_note_action(action.action)) {
        result.status = CoreStatus::invalid_action;
        return false;
    }
    return true;
}

template<class Registry> CoreResult BasicSynthesisKernel<Registry>::admit_note(
    uint8_t timbre_id, const TimedEngineNoteAction& action,
    uint16_t block_frames) {
    CoreResult result{CoreStatus::engine_unavailable, {}};
    if (!validate_note_input(timbre_id, action, block_frames, result)) return result;
    auto& timbre = timbres_[timbre_id];
    if (timbre.quarantined) { result.status = CoreStatus::quarantined; return result; }
    if (timbre.transition_active) {
        result.status = CoreStatus::invalid_action; return result;
    }
    if (timbre.entry == nullptr) return result;
    if (action.action.engine_generation != timbre.generation) {
        result.status = CoreStatus::stale_engine_generation; return result;
    }
    const bool acid_note = action.action.kind == EngineActionKind::step &&
                           action.action.step_kind == StepKind::note;
    if ((action.action.kind != EngineActionKind::note_on && !acid_note) ||
        !timbre.entry->capabilities.note_on) {
        if (action.action.kind == EngineActionKind::note_on || acid_note)
            result.engine_status = EngineOpStatus::unsupported;
        result.status = CoreStatus::invalid_action; return result;
    }
    const EngineBlockContext block{block_frames, action.frame_offset, action.block_frame_start, action.clock};
    timbre.entry->operations->set_accent_latch(timbre.active_state(), (action.action.flags & accent) != 0);
    auto& slot = slots_[timbre_id];
    result.retired_handle = primary_handle(timbre_id);
    if (slot.quarantined || slot.incarnation == UINT64_MAX) {
        if (slot.occupied) (void)retire_slot(slot, timbre);
        result.status = CoreStatus::quarantined;
        return result;
    }
    const bool retained = slot.occupied;
    const uint64_t next_incarnation = slot.incarnation + 1;
    if (!retained) {
        const VoiceInitializationContext identity{next_incarnation, timbre.generation, timbre_id};
        result.engine_status = timbre.entry->operations->initialize_voice(
            slot.data(), timbre.active_state(), identity, block, scratch());
        if (result.engine_status != EngineOpStatus::applied) {
            result.status = CoreStatus::engine_initialization_failed;
            return result;
        }
        slot.occupied = true;
        slot.continuity.initialize();
    } else if (!timbre.entry->capabilities.continuous_retrigger) {
        slot.continuity.begin(slot.last_output, voice_handoff_frames);
    }
    slot.incarnation = next_incarnation;
    result.engine_status = timbre.entry->operations->apply_note_action(
        slot.data(), timbre.active_state(), action.action, block, scratch());
    if (result.engine_status != EngineOpStatus::applied) {
        result.status = retire_slot(slot, timbre) == CoreStatus::quarantined
            ? CoreStatus::quarantined : CoreStatus::engine_initialization_failed;
        return result;
    }
    slot.handle_valid = true;
    result.handle = {next_incarnation, timbre.generation, timbre_id, timbre_id, timbre.binding, 0};
    result.status = CoreStatus::applied;
    return result;
}

template<class Registry> CoreResult BasicSynthesisKernel<Registry>::apply_to_handle(
    uint8_t timbre_id, PhysicalVoiceHandle handle, const TimedEngineNoteAction& action,
    uint16_t block_frames) {
    CoreResult result{CoreStatus::engine_unavailable, {}};
    if (!validate_note_input(timbre_id, action, block_frames, result)) return result;
    auto& timbre = timbres_[timbre_id];
    if (action.action.engine_generation != timbre.generation) {
        result.status = CoreStatus::stale_engine_generation; return result;
    }
    Slot* slot = nullptr;
    result.status = validate_handle(timbre_id, handle, slot);
    if (result.status != CoreStatus::applied) return result;
    if (timbre.transition_active) {
        result.status = CoreStatus::invalid_action; return result;
    }
    const bool semantic_action = action.action.kind == EngineActionKind::step;
    if (action.action.kind != EngineActionKind::note_off && !semantic_action) {
        result.status = CoreStatus::invalid_action; return result;
    }
    const EngineBlockContext block{block_frames, action.frame_offset, action.block_frame_start, action.clock};
    if (semantic_action && action.action.step_kind == StepKind::note)
        timbre.entry->operations->set_accent_latch(timbre.active_state(), (action.action.flags & accent) != 0);
    if (!semantic_action) slot->handle_valid = false;
    result.engine_status = !semantic_action && !timbre.entry->capabilities.note_off
        ? EngineOpStatus::unsupported : timbre.entry->operations->apply_note_action(
            slot->data(), timbre.active_state(), action.action, block, scratch());
    if (result.engine_status != EngineOpStatus::applied) {
        result.status = retire_slot(*slot, timbre);
        return result;
    }
    if (!semantic_action) {
        const auto lifecycle = timbre.entry->operations->query_voice_lifecycle(slot->data());
        if (lifecycle != VoiceLifecycle::release_tail &&
            (lifecycle != VoiceLifecycle::quiescent || !output_transition_active(*slot, timbre))) {
            result.status = retire_slot(*slot, timbre, lifecycle != VoiceLifecycle::quiescent);
        }
    }
    return result;
}

template<class Registry> CoreStatus BasicSynthesisKernel<Registry>::retire_slot(
    Slot& slot, Timbre& timbre, bool forced_cleanup) {
    slot.handle_valid = false;
    slot.occupied = false;
    slot.quarantined = timbre.entry == nullptr ||
        timbre.entry->operations->reset_voice(slot.data(), timbre.active_state(), scratch()) !=
            EngineOpStatus::applied;
    if (slot.quarantined) return CoreStatus::quarantined;
    return forced_cleanup ? CoreStatus::forced_cleanup : CoreStatus::applied;
}

} // namespace slate
#endif
