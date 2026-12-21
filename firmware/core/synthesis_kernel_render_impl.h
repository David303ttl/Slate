/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SYNTHESIS_KERNEL_RENDER_IMPL_H
#define SLATE_SYNTHESIS_KERNEL_RENDER_IMPL_H
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate {
template<class Registry> void BasicSynthesisKernel<Registry>::reconcile_lifecycle() {
    for (uint8_t index = 0; index < timbre_count; ++index) {
        auto& timbre = timbres_[index];
        if (timbre.entry == nullptr || timbre.quarantined) {
            continue;
        }
        auto& slot = slots_[index];
        if (!slot.occupied) continue;
        const auto lifecycle = timbre.entry->operations->query_voice_lifecycle(slot.data());
        if (lifecycle == VoiceLifecycle::quiescent) {
            if (!output_transition_active(slot, timbre))
                (void)retire_slot(slot, timbre, false);
        } else if (lifecycle == VoiceLifecycle::faulted) {
            (void)retire_slot(slot, timbre);
        }
    }
}

template<class Registry> void BasicSynthesisKernel<Registry>::prepare_block(
    ControlPublication& controls, uint16_t frames,
    const std::array<float, timbre_count>& pitch_bends, uint32_t block_frame_start, ModulationClockPoint clock,
    const std::array<ModulationControllers, timbre_count>& controllers, bool defer_bank_only) {
    if (frames != SLATE_AUDIO_BLOCK_FRAMES) {
        for (auto& timbre : timbres_) timbre.render_allowed = false;
        return;
    }
    for (uint8_t index = 0; index < timbre_count; ++index) {
        auto& timbre = timbres_[index];
        timbre.mute = {timbre.mute.target, timbre.mute_target ? muted_output_gain : unity_output_gain};
        const auto& active = controls.template active_for_block<Registry>(index);
        const auto* candidate = controls.pending_[index]
            ? controls.block_candidate(index, active, timbre.binding, timbre.pending_binding) : nullptr;
        if (candidate != nullptr && defer_bank_only && controls.defer_bank_only(index)) candidate = nullptr;
#if defined(SLATE_TIMING)
        timing_timbre_context(index, static_cast<uint32_t>(timbre.quarantined ? EngineId::unbound : timbre.binding),
                              slots_[index].occupied, timbre.transition_active);
#endif
        if (timbre.entry == nullptr || timbre.quarantined) {
            timbre.render_allowed = false;
            continue;
        }
        EngineOpStatus status = EngineOpStatus::rejected;
        const float bend = pitch_bends[index];
        const bool valid_bend = valid_normalized_pitch_bend(bend);
        const ModulationControllers timbre_controllers =
            valid_modulation_controllers(controllers[index]) ? controllers[index] : ModulationControllers{};
        const ControlSnapshot* compatible_snapshot = nullptr;
        const auto prepare = [&](const ControlSnapshot* snapshot) {
            const EngineBlockContext block{frames, 0, block_frame_start, clock};
            PreparedControls prepared = snapshot != nullptr
                ? snapshot->view(bend, block)
                : PreparedControls{0, nullptr, 0, nullptr, normalized_pitch_bend_center, nullptr, block};
            prepared.timbre_index = index;
            prepared.controllers = timbre_controllers;
            prepared.solo_layer = timbre.solo_layer;
#if defined(SLATE_TIMING)
            ProfileProbe probe(static_cast<slate_timing_scope>(SLATE_TIMING_A_PREPARE + index));
#endif
            return timbre.entry->operations->prepare_block(timbre.active_state(), prepared, frames, scratch());
        };
        if (candidate != nullptr && valid_bend) {
            status = prepare(candidate);
            if (status == EngineOpStatus::applied) {
                controls.publish_successor(index);
                compatible_snapshot = candidate;
#if defined(SLATE_TIMING)
                timing_block_flags(profile_control_publication);
#endif
            }
            else {
                controls.pending_[index] = false;
                if (status == EngineOpStatus::unsupported) status = EngineOpStatus::rejected;
            }
        }
        if (status == EngineOpStatus::rejected && valid_bend) {
            if (active.generation != 0 && active.modulation.engine_id == timbre.binding)
                compatible_snapshot = &active;
            status = prepare(compatible_snapshot);
        }
        timbre.render_allowed = status == EngineOpStatus::applied;
        if (timbre.render_allowed) {
            const float target = compatible_snapshot != nullptr
                ? compatible_snapshot->prepared.timbre_level.amplitude : timbre.level.target;
            timbre.level = {timbre.level.target, target};
            timbre.level_ramp_start = 0;
        }
        if (!timbre.render_allowed && timbre.transition_active) timbre.binding_fade.initialize();
        if (status == EngineOpStatus::invariant_fault) {
            if (timbre.transition_active) timbre.transition_fault = true;
            timbre.quarantined = true;
            slots_[index].handle_valid = false;
        }
    }
}

template<class Registry> void BasicSynthesisKernel<Registry>::advance_idle_modulation(
    const EngineBlockContext& block, uint16_t frames) {
    for (uint8_t index = 0; index < timbre_count; ++index) {
        auto& timbre = timbres_[index];
        if (!slots_[index].occupied && timbre.render_allowed) advance_idle_modulation(timbre, block, frames);
    }
}

template<class Registry> bool BasicSynthesisKernel<Registry>::set_timbre_muted(uint8_t timbre_id,
                                                                               bool muted) {
    if (timbre_id >= timbre_count) return false;
    timbres_[timbre_id].mute_target = muted;
    return true;
}

template<class Registry> bool BasicSynthesisKernel<Registry>::render_block(
    float* output_a, float* output_b, uint16_t frames, const EngineBlockContext& block) {
    if (output_a == nullptr || output_b == nullptr || frames == 0 || block.frames == 0 ||
        block.frames > SLATE_AUDIO_BLOCK_FRAMES || block.frame_offset >= block.frames ||
        frames > block.frames - block.frame_offset) return false;
    for (uint16_t frame = 0; frame < frames; ++frame) {
        output_a[frame] = 0;
        output_b[frame] = 0;
    }
    bool mixed = false;
    for (uint8_t index = 0; index < timbre_count; ++index) {
        auto& timbre = timbres_[index];
        if (timbre.entry == nullptr || timbre.quarantined || !timbre.render_allowed) continue;
        auto& slot = slots_[index];
        const bool continuity_active = slot.occupied && slot.continuity.active();
        const bool binding_fade_active = timbre.binding_fade.active();
        if (!slot.occupied) advance_idle_modulation(timbre, block, frames);
        if (!slot.occupied && !binding_fade_active) continue;
        const float* rendered = nullptr;
        if (slot.occupied) {
            const auto& engine_block = block;
#if defined(SLATE_TIMING)
            timing_timbre_context(index, static_cast<uint32_t>(timbre.binding), true,
                                  timbre.transition_active);
            ProfileProbe probe(static_cast<slate_timing_scope>(SLATE_TIMING_A_RENDER + index), frames);
#endif
            rendered = timbre.entry->operations->render_voice_block(
                slot.data(), timbre.active_state(), frames, engine_block, scratch());
            const auto level = timbre.entry->operations->modulation_level;
            if (rendered != nullptr && level != nullptr) {
                const float gain = level(timbre.active_state());
                if (gain >= 0 && gain != timbre.level.target) {
                    const uint16_t ramp_start = timbre.level_ramp_start;
                    const float previous = block.frame_offset <= ramp_start ? timbre.level.previous :
                        timbre.level.value(static_cast<uint16_t>(block.frame_offset - ramp_start - 1),
                                          static_cast<uint16_t>(block.frames - ramp_start));
                    timbre.level = {previous, gain};
                    timbre.level_ramp_start = block.frame_offset;
                }
            }
        }

        const bool level_ramping = timbre.level.previous != timbre.level.target;
        const uint16_t level_frames = static_cast<uint16_t>(block.frames - timbre.level_ramp_start);
        const float level_step = level_ramping ?
            (timbre.level.target - timbre.level.previous) * block_reciprocal(level_frames) : 0;
        const auto level_at = [&](uint16_t frame) {
            const uint16_t elapsed = static_cast<uint16_t>(block.frame_offset + frame - timbre.level_ramp_start + 1);
            return elapsed == level_frames ? timbre.level.target : timbre.level.previous + level_step * elapsed;
        };
        const bool mute_ramping = timbre.mute.previous != timbre.mute.target;
        const bool muted = timbre.mute.target == muted_output_gain && !mute_ramping;
        float* timbre_output = index == 0 ? output_a : output_b;
        if (!continuity_active && !binding_fade_active) {
            if (rendered == nullptr) {
                slot.last_output = 0;
                continue;
            }
            if (muted) {
                slot.last_output = rendered[frames - 1];
                mixed = true;
                continue;
            }
            const float level = timbre.level.target;
            if (!level_ramping && !mute_ramping) {
                for (uint16_t frame = 0; frame < frames; ++frame) {
                    const float sample = rendered[frame] * level;
                    timbre_output[frame] += sample;
                }
            } else {
                for (uint16_t frame = 0; frame < frames; ++frame) {
                    const uint16_t absolute_frame = static_cast<uint16_t>(block.frame_offset + frame);
                    float sample = rendered[frame];
                    sample *= level_ramping ? level_at(frame) : level;
                    if (mute_ramping) {
                        const float mute = timbre.mute.value(absolute_frame, SLATE_AUDIO_BLOCK_FRAMES);
                        if (mute == muted_output_gain) continue;
                        sample *= mute;
                    }
                    timbre_output[frame] += sample;
                }
            }
            slot.last_output = rendered[frames - 1];
            mixed = true;
            continue;
        }

        for (uint16_t frame = 0; frame < frames; ++frame) {
            float sample = rendered == nullptr ? 0 : rendered[frame];
            if (continuity_active) sample = slot.continuity.apply(sample);
            slot.last_output = sample;
            if (binding_fade_active) sample = timbre.binding_fade.apply(sample);
            const float level = level_ramping ? level_at(frame) : timbre.level.target;
            sample *= level;
            if (!muted) {
                if (mute_ramping) {
                    const float mute = timbre.mute.value(static_cast<uint16_t>(block.frame_offset + frame),
                                                         SLATE_AUDIO_BLOCK_FRAMES);
                    if (mute == muted_output_gain) continue;
                    sample *= mute;
                }
                timbre_output[frame] += sample;
            }
        }
        mixed = true;
    }
    return mixed;
}

template<class Registry> EngineId BasicSynthesisKernel<Registry>::bound_engine(uint8_t timbre_id) const {
    return timbre_id < timbre_count && !timbres_[timbre_id].quarantined
        ? timbres_[timbre_id].binding : EngineId::unbound;
}

template<class Registry> PhysicalVoiceHandle BasicSynthesisKernel<Registry>::primary_handle(
    uint8_t timbre_id) const {
    if (timbre_id >= timbre_count) return {};
    const auto& timbre = timbres_[timbre_id];
    if (timbre.entry == nullptr || timbre.quarantined || timbre.transition_active) return {};
    const auto& slot = slots_[timbre_id];
    if (slot.occupied && slot.handle_valid && !slot.quarantined)
        return {slot.incarnation, timbre.generation, timbre_id, timbre_id, timbre.binding, 0};
    return {};
}

template<class Registry> uint32_t BasicSynthesisKernel<Registry>::bound_generation(
    uint8_t timbre_id) const {
    if (timbre_id >= timbre_count) return 0;
    const auto& timbre = timbres_[timbre_id];
    return timbre.entry != nullptr && timbre.binding != EngineId::unbound && !timbre.quarantined
        ? timbre.generation : 0;
}

template<class Registry> uint8_t BasicSynthesisKernel<Registry>::member_count(
    uint8_t timbre_id) const {
    return timbre_id < timbre_count ? static_cast<uint8_t>(slots_[timbre_id].occupied) : 0;
}
} // namespace slate
#endif
