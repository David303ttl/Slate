/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SYNTHESIS_KERNEL_BINDING_IMPL_H
#define SLATE_SYNTHESIS_KERNEL_BINDING_IMPL_H

namespace slate {
template<class Registry> void BasicSynthesisKernel<Registry>::initialize() {
    replacement_mask_ = 0;
    for (auto& timbre : timbres_) {
        timbre.binding = EngineId::unbound;
        timbre.entry = nullptr;
        timbre.pending_binding = EngineId::unbound;
        timbre.pending_entry = nullptr;
        timbre.solo_layer = 0;
        timbre.generation = 0;
        timbre.second_bank_active = false;
        timbre.quarantined = false;
        timbre.render_allowed = false;
        timbre.candidate_quarantined = false;
        timbre.binding_pending = false;
        timbre.transition_active = false;
        timbre.old_actions_drained = false;
        timbre.candidate_prepared = false;
        timbre.active_reset = false;
        timbre.transition_fault = false;
        timbre.binding_fade.initialize();
        timbre.level = {unity_output_gain, unity_output_gain};
        timbre.level_ramp_start = 0;
        timbre.mute = {unity_output_gain, unity_output_gain};
        timbre.mute_target = false;
    }
    for (auto& slot : slots_) {
        slot.occupied = false;
        slot.handle_valid = false;
        slot.quarantined = false;
        slot.incarnation = 0;
        slot.continuity.initialize();
    slot.last_output = 0;
    }
}

template<class Registry> CoreStatus BasicSynthesisKernel<Registry>::request_binding(uint8_t timbre_id, EngineId id) {
    if (timbre_id >= timbre_count) return CoreStatus::invalid_timbre;
    const auto* next = Registry::find(id);
    if (next == nullptr) return CoreStatus::engine_unavailable;
    auto& timbre = timbres_[timbre_id];
    if (timbre.binding_pending)
        return timbre.pending_binding == id ? CoreStatus::applied
                                            : CoreStatus::incompatible_engine_voice_state;
    if (!timbre.quarantined && timbre.entry != nullptr && timbre.binding == id)
        return CoreStatus::applied;
    for (uint8_t other = 0; other < timbre_count; ++other)
        if (other != timbre_id &&
            (!compatible_engine_pair<Registry>(id, timbres_[other].binding) ||
             (timbres_[other].binding_pending &&
              !compatible_engine_pair<Registry>(id, timbres_[other].pending_binding))))
            return CoreStatus::incompatible_engine_voice_state;
    if (timbre.entry == nullptr) {
        if (timbre.candidate_quarantined) return CoreStatus::quarantined;
        PreparedControls empty_controls{};
        empty_controls.timbre_index = timbre_id;
        if (next->operations->initialize_timbre(timbre.candidate_state(), empty_controls, scratch()) !=
            EngineOpStatus::applied) {
            return CoreStatus::engine_initialization_failed;
        }
        timbre.second_bank_active = !timbre.second_bank_active;
        timbre.binding = id;
        timbre.entry = next;
        timbre.generation = 1;
        timbre.render_allowed = false;
        return CoreStatus::applied;
    }
    if (timbre.candidate_quarantined) return CoreStatus::quarantined;

    timbre.pending_binding = id;
    timbre.pending_entry = next;
    timbre.binding_pending = true;
    timbre.transition_active = false;
    timbre.old_actions_drained = false;
    return CoreStatus::applied;
}

template<class Registry> CoreStatus BasicSynthesisKernel<Registry>::begin_binding_transition(
    uint8_t timbre_id, bool old_actions_drained, ControlPublication& controls) {
    if (!old_actions_drained) {
        const auto status = binding_preflight(timbre_id, controls);
        return status == CoreStatus::applied ? CoreStatus::generation_actions_not_drained : status;
    }
    const auto status = prepare_binding_transition(timbre_id, controls);
    if (status == CoreStatus::applied) start_binding_fade(timbre_id);
    return status;
}

template<class Registry> CoreStatus BasicSynthesisKernel<Registry>::binding_preflight(
    uint8_t timbre_id, const ControlPublication& controls) const {
    if (timbre_id >= timbre_count) return CoreStatus::invalid_timbre;
    const auto& timbre = timbres_[timbre_id];
    if (!timbre.binding_pending) return CoreStatus::binding_transition_not_pending;
    if (timbre.transition_active) return CoreStatus::binding_transition_active;
    if (timbre.pending_entry == nullptr ||
        !controls.has_successor(timbre_id, timbre.pending_binding,
                                timbre.pending_entry->parameter_layout))
        return CoreStatus::binding_controls_not_staged;
    return CoreStatus::applied;
}

template<class Registry> CoreStatus BasicSynthesisKernel<Registry>::prepare_binding_transition(
    uint8_t timbre_id, ControlPublication& controls) {
    const auto status = binding_preflight(timbre_id, controls);
    if (status != CoreStatus::applied) return status;
    auto& timbre = timbres_[timbre_id];
    if (timbre.candidate_prepared) return CoreStatus::applied;
    const auto* candidate_controls = controls.pending(timbre_id);
    auto prepared = candidate_controls->view();
    prepared.timbre_index = timbre_id;
    const auto* candidate = timbre.pending_entry;
    if (candidate->operations->initialize_timbre(timbre.candidate_state(), prepared, scratch()) !=
        EngineOpStatus::applied) {
        cancel_binding_request(timbre_id, controls);
        return CoreStatus::engine_initialization_failed;
    }
    if (candidate->operations->prepare_block(timbre.candidate_state(), prepared,
                                             SLATE_AUDIO_BLOCK_FRAMES, scratch()) !=
        EngineOpStatus::applied) {
        const auto reset_status = candidate->operations->reset_timbre(timbre.candidate_state(), scratch());
        if (reset_status != EngineOpStatus::applied) timbre.candidate_quarantined = true;
        cancel_binding_request(timbre_id, controls);
        return reset_status == EngineOpStatus::applied ? CoreStatus::engine_initialization_failed
                                                       : CoreStatus::quarantined;
    }
    timbre.candidate_prepared = true;
    return CoreStatus::applied;
}

template<class Registry> void BasicSynthesisKernel<Registry>::start_binding_fade(uint8_t timbre_id) {
    auto& timbre = timbres_[timbre_id];
    auto& slot = slots_[timbre_id];
    slot.handle_valid = false;
    timbre.old_actions_drained = true;
    timbre.transition_active = true;
    timbre.transition_fault = false;
    timbre.binding_fade.initialize();
    if (slot.occupied && !timbre.quarantined) timbre.binding_fade.begin();
}

template<class Registry> CoreStatus BasicSynthesisKernel<Registry>::finish_binding_transition(
    uint8_t timbre_id, ControlPublication& controls) {
    if (timbre_id >= timbre_count) return CoreStatus::invalid_timbre;
    auto& timbre = timbres_[timbre_id];
    if (!timbre.binding_pending) return CoreStatus::binding_transition_not_pending;
    if (!timbre.transition_active) return CoreStatus::binding_transition_active;
    if (!timbre.old_actions_drained) return CoreStatus::generation_actions_not_drained;
    if (timbre.binding_fade.active()) return CoreStatus::binding_transition_active;
    if (timbre.pending_entry == nullptr ||
        !controls.has_successor(timbre_id, timbre.pending_binding,
                                timbre.pending_entry->parameter_layout))
        return CoreStatus::binding_controls_not_staged;

    if (!retire_binding(timbre_id)) {
        quarantine_binding(timbre_id);
        cancel_binding_request(timbre_id, controls);
        return CoreStatus::quarantined;
    }
    publish_binding(timbre_id, controls);
    return CoreStatus::applied;
}

template<class Registry> bool BasicSynthesisKernel<Registry>::retire_binding(uint8_t timbre_id) {
    auto& timbre = timbres_[timbre_id];
    bool cleanup_failed = timbre.transition_fault;
    const auto* old_entry = timbre.entry;
    auto& slot = slots_[timbre_id];
    if (slot.occupied || slot.quarantined)
        cleanup_failed = retire_slot(slot, timbre, false) == CoreStatus::quarantined;
    if (!timbre.active_reset)
        timbre.active_reset = old_entry != nullptr &&
            old_entry->operations->reset_timbre(timbre.active_state(), scratch()) == EngineOpStatus::applied;
    return !cleanup_failed && timbre.active_reset;
}

template<class Registry> void BasicSynthesisKernel<Registry>::quarantine_binding(uint8_t timbre_id) {
    auto& timbre = timbres_[timbre_id];
    timbre.quarantined = true;
    timbre.render_allowed = false;
}

template<class Registry> void BasicSynthesisKernel<Registry>::publish_binding(
    uint8_t timbre_id, ControlPublication& controls) {
    auto& timbre = timbres_[timbre_id];

    const bool generation_exhausted = timbre.generation == UINT32_MAX;
    if (generation_exhausted) {
        /* Old actions and handles were fenced before the fade, and all old
           state has now been reset. Rebase only in this quiescent unbound step. */
        timbre.binding = EngineId::unbound;
        timbre.entry = nullptr;
        timbre.generation = 0;
    }
    timbre.second_bank_active = !timbre.second_bank_active;
    timbre.solo_layer = 0;
    timbre.binding = timbre.pending_binding;
    timbre.entry = timbre.pending_entry;
    if (generation_exhausted || timbre.generation == 0)
        timbre.generation = 1;
    else
        ++timbre.generation;
    timbre.quarantined = false;
    timbre.candidate_quarantined = false;
    timbre.render_allowed = false;
    timbre.binding_pending = false;
    timbre.pending_binding = EngineId::unbound;
    timbre.pending_entry = nullptr;
    timbre.transition_active = false;
    timbre.old_actions_drained = false;
    timbre.candidate_prepared = false;
    timbre.active_reset = false;
    controls.publish_successor(timbre_id);
}

template<class Registry> CoreStatus BasicSynthesisKernel<Registry>::stage_replacement(
    uint8_t timbre_id, EngineId id, const slate_parameter_value* values,
    uint16_t count, ControlPublication& controls,
    const WavetableSet* banks, bool defer_prepare) {
    if (timbre_id >= timbre_count) return CoreStatus::invalid_timbre;
    const auto* next = Registry::find(id);
    if (next == nullptr) return CoreStatus::engine_unavailable;
    auto& timbre = timbres_[timbre_id];
    const bool resuming = timbre.binding_pending && timbre.pending_binding == id && controls.successor_in_progress(timbre_id);
    if (!resuming && (timbre.binding_pending || controls.pending(timbre_id) != nullptr))
        return CoreStatus::binding_transition_active;
    if (timbre.entry == nullptr || timbre.candidate_quarantined || timbre.generation == UINT32_MAX ||
        slots_[timbre_id].incarnation == UINT64_MAX)
        return CoreStatus::quarantined;
    timbre.pending_binding = id;
    timbre.pending_entry = next;
    timbre.binding_pending = true;
    const auto staged = stage_binding_successor(controls, timbre_id, values, count, banks, defer_prepare);
    if (staged != ControlStageStatus::staged && staged != ControlStageStatus::prepare_pending)
        return CoreStatus::binding_controls_not_staged;
    replacement_mask_ |= timbre_bit(timbre_id);
    return staged == ControlStageStatus::staged ? CoreStatus::applied : CoreStatus::staging_continues;
}

template<class Registry> void BasicSynthesisKernel<Registry>::discard_replacements(ControlPublication& controls) {
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if ((replacement_mask_ & timbre_bit(timbre)) != 0) cancel_binding_request(timbre, controls);
    replacement_mask_ = 0;
}

template<class Registry> bool BasicSynthesisKernel<Registry>::start_replacements() {
    if (replacement_mask_ == 0) return false;
    const auto resulting_engine = [&](uint8_t timbre_id) {
        const auto& timbre = timbres_[timbre_id];
        return timbre.binding_pending ? timbre.pending_binding : timbre.binding;
    };
    if (!compatible_engine_pair<Registry>(resulting_engine(0), resulting_engine(1))) return false;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if ((replacement_mask_ & timbre_bit(timbre)) == 0 &&
            !compatible_engine_pair<Registry>(timbres_[timbre].binding, resulting_engine(timbre_count - 1 - timbre)))
            return false;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if ((replacement_mask_ & timbre_bit(timbre)) != 0 &&
            (!timbres_[timbre].candidate_prepared || timbres_[timbre].transition_active))
            return false;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if ((replacement_mask_ & timbre_bit(timbre)) != 0) start_binding_fade(timbre);
    return true;
}

template<class Registry> CoreStatus BasicSynthesisKernel<Registry>::finish_replacements(ControlPublication& controls) {
    if (replacement_mask_ == 0) return CoreStatus::binding_transition_not_pending;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if ((replacement_mask_ & timbre_bit(timbre)) != 0 &&
            (!timbres_[timbre].transition_active || timbres_[timbre].binding_fade.active()))
            return CoreStatus::binding_transition_active;
    bool retired = true;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if ((replacement_mask_ & timbre_bit(timbre)) != 0 && !retire_binding(timbre)) retired = false;
    if (!retired) {
        for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
            if ((replacement_mask_ & timbre_bit(timbre)) != 0) quarantine_binding(timbre);
        discard_replacements(controls);
        return CoreStatus::quarantined;
    }
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if ((replacement_mask_ & timbre_bit(timbre)) != 0) publish_binding(timbre, controls);
    replacement_mask_ = 0;
    return CoreStatus::applied;
}

template<class Registry> ControlStageStatus BasicSynthesisKernel<Registry>::stage_binding_successor(
    ControlPublication& controls, uint8_t timbre_id,
    const slate_parameter_value* values, uint16_t count,
    const WavetableSet* banks, bool defer_prepare) {
    if (timbre_id >= timbre_count) return ControlStageStatus::invalid_timbre;
    auto& timbre = timbres_[timbre_id];
    if (!timbre.binding_pending || timbre.pending_entry == nullptr)
        return ControlStageStatus::binding_transition_not_pending;
    if (timbre.transition_active || timbre.candidate_prepared) return ControlStageStatus::binding_successor_pending;
    const bool successor_staged = controls.has_successor(timbre_id, timbre.pending_binding,
                                                          timbre.pending_entry->parameter_layout);
    const auto status = controls.stage_successor(timbre_id, *timbre.pending_entry, values, count, banks,
                                                 defer_prepare);
    if (status != ControlStageStatus::staged && status != ControlStageStatus::unchanged &&
        status != ControlStageStatus::prepare_pending && !successor_staged)
        cancel_binding_request(timbre_id, controls);
    return status;
}

template<class Registry> bool BasicSynthesisKernel<Registry>::bank_transition_active(
    uint8_t timbre_id, uint8_t slot) const {
    if (timbre_id >= timbre_count) return false;
    const auto& timbre = timbres_[timbre_id];
    return timbre.entry != nullptr && slot < timbre.entry->banks->count &&
        timbre.entry->operations->bank_transition_active != nullptr &&
        timbre.entry->operations->bank_transition_active(timbre.active_state(), slot);
}

template<class Registry> bool BasicSynthesisKernel<Registry>::banks_settled(const ControlPublication& controls) const {
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        if (controls.pending(timbre) != nullptr || binding_transition_pending(timbre)) return false;
        for (uint8_t slot = 0; slot < maximum_engine_banks; ++slot)
            if (bank_transition_active(timbre, slot)) return false;
    }
    return true;
}

template<class Registry> void BasicSynthesisKernel<Registry>::cancel_binding_request(
    uint8_t timbre_id, ControlPublication& controls) {
    auto& timbre = timbres_[timbre_id];
    if (timbre.candidate_prepared &&
        timbre.pending_entry->operations->reset_timbre(timbre.candidate_state(), scratch()) != EngineOpStatus::applied)
        timbre.candidate_quarantined = true;
    timbre.candidate_prepared = false;
    controls.discard_successor(timbre_id);
    timbre.binding_pending = false;
    timbre.pending_binding = EngineId::unbound;
    timbre.pending_entry = nullptr;
    timbre.transition_active = false;
    timbre.old_actions_drained = false;
    timbre.binding_fade.initialize();
}

template<class Registry> bool BasicSynthesisKernel<Registry>::binding_transition_pending(
    uint8_t timbre_id) const {
    return timbre_id < timbre_count && timbres_[timbre_id].binding_pending;
}

template<class Registry> EngineId BasicSynthesisKernel<Registry>::pending_engine(uint8_t timbre_id) const {
    return timbre_id < timbre_count && timbres_[timbre_id].binding_pending
        ? timbres_[timbre_id].pending_binding : EngineId::unbound;
}

template<class Registry> bool BasicSynthesisKernel<Registry>::binding_transition_active(
    uint8_t timbre_id) const {
    return timbre_id < timbre_count && timbres_[timbre_id].transition_active;
}
} // namespace slate
#endif
