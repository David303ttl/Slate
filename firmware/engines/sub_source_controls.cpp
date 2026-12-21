/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "sub_source.h"
#include <algorithm>

namespace slate {
namespace {
constexpr uint32_t level_parameters[sub_source_lane_count]{SLATE_PARAMETER_ENGINE_SUB_OSC_SAW_LEVEL,
    SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_LEVEL, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_LEVEL,
    SLATE_PARAMETER_ENGINE_SUB_OSC_NOISE_LEVEL};
/* Modulated targets come from unstepped generated laws, so a range check is complete. */
bool within_range(uint32_t parameter, float value) {
    const auto& descriptor = slate_parameters[parameter];
    return value >= descriptor.minimum && value <= descriptor.maximum;
}
bool prepare_ramp(const PreparedControls& controls, uint16_t index,
                  const SubSourceRamp& active, bool initial, SubSourceRamp& output) {
    const auto* descriptor = generated_parameter_layout_for_engine(EngineId::subtractive)->parameters[index];
    const auto id = static_cast<uint32_t>(descriptor - slate_parameters);
    const auto value = controls.values[index];
    if (!slate_parameter_validate(id, value)) return false;
    const float target = value.continuous + float{};
    output = {initial ? target : active.target, target, 0};
    return true;
}

bool constant_ramp(const SubSourceRamp& ramp) {
    return ramp.previous == ramp.target;
}

void fill_moving_ramp_lane(const SubSourceRamp& ramp, uint16_t frame_offset, uint16_t frames,
                           SubSourceGains* gains, float SubSourceGains::* field) {
    const uint16_t last_frame = SLATE_AUDIO_BLOCK_FRAMES - 1u;
    const uint16_t ramp_frames = ramp.start_frame == 0 ? SLATE_AUDIO_BLOCK_FRAMES :
        static_cast<uint16_t>(last_frame - ramp.start_frame);
    const float step = ramp_frames == 0 ? 0 :
        (ramp.target - ramp.previous) / static_cast<float>(ramp_frames);
    const uint16_t end_position = static_cast<uint16_t>(frame_offset + frames);
    const uint16_t exclusive_end = end_position > last_frame ? last_frame : end_position;
    uint16_t position = frame_offset;
    if (ramp.start_frame != 0) {
        const uint16_t hold_end = ramp.start_frame + 1u < exclusive_end
            ? static_cast<uint16_t>(ramp.start_frame + 1u) : exclusive_end;
        for (; position < hold_end; ++position)
            gains[position - frame_offset].*field = ramp.previous;
        float k = static_cast<float>(position - ramp.start_frame);
        for (; position < exclusive_end; ++position, k += 1)
            gains[position - frame_offset].*field = ramp.previous + step * k;
    } else {
        float k = static_cast<float>(position + 1u);
        for (; position < exclusive_end; ++position, k += 1)
            gains[position - frame_offset].*field = ramp.previous + step * k;
    }
    if (end_position > last_frame) gains[last_frame - frame_offset].*field = ramp.target;
}

uint32_t duty_at_position(uint32_t target, int32_t step, uint16_t frame) {
    const uint16_t remaining = SLATE_AUDIO_BLOCK_FRAMES - frame - 1u;
    return target - static_cast<uint32_t>(step) * remaining;
}

int32_t duty_step(uint32_t from, uint32_t to, uint32_t divisor) {
    if (divisor <= 1u) return 0;
    const uint32_t distance = to >= from ? to - from : from - to;
    const uint32_t quotient = distance / divisor;
    const int32_t signed_quotient = static_cast<int32_t>(quotient);
    return to >= from ? signed_quotient : -signed_quotient;
}

uint32_t duty_word(float width, const slate_parameter_descriptor& descriptor) {
    const float duty = width == 1 ? descriptor.physical_maximum :
        descriptor.physical_minimum + width * (descriptor.physical_maximum - descriptor.physical_minimum);
    return static_cast<uint32_t>(duty * static_cast<float>(oscillator_phase_period));
}
}

bool SubSourceControls::prepare_block(const PreparedControls& input, uint16_t frames) {
    if (frames != SLATE_AUDIO_BLOCK_FRAMES || input.generation < generation_ ||
        !input.compatible_with(EngineId::subtractive) ||
        !valid_normalized_pitch_bend(input.pitch_bend)) return false;
    if (input.generation == generation_) {
        settle_block();
        return true;
    }
    SubSourceControls candidate = *this;
    const bool initial = generation_ == 0;
    if (!prepare_ramp(input, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL, saw_, initial, candidate.saw_) ||
        !prepare_ramp(input, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_LEVEL, pulse_, initial, candidate.pulse_) ||
        !prepare_ramp(input, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SUB_LEVEL, sub_, initial, candidate.sub_) ||
        !prepare_ramp(input, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_NOISE_LEVEL, noise_, initial, candidate.noise_) ||
        !prepare_ramp(input, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_WIDTH, width_, initial, candidate.width_))
        return false;
    const auto selector = input.values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SUB_SHAPE];
    if (!slate_parameter_validate(SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE, selector)) return false;
    const auto direct = input.values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SUB_DIRECT];
    if (!slate_parameter_validate(SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_DIRECT, direct)) return false;
    candidate.shape_ = static_cast<uint8_t>(selector.discrete);
    candidate.direct_ = direct.discrete == SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_DIRECT_ON;
    candidate.gains_moving_ = !(constant_ramp(candidate.saw_) && constant_ramp(candidate.pulse_) &&
        constant_ramp(candidate.sub_) && constant_ramp(candidate.noise_));
    candidate.prepare_duty();
    candidate.generation_ = input.generation;
    *this = candidate;
    return true;
}

bool SubSourceControls::modulate_width(const SubSourceControls& base, float target,
                                      uint16_t frame_offset) {
    if (frame_offset >= SLATE_AUDIO_BLOCK_FRAMES) return false;
    if (!within_range(SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH, target)) return false;
    if (width_.target != target) {
        width_ = {width_.value(frame_offset, SLATE_AUDIO_BLOCK_FRAMES), target, frame_offset};
        retarget_duty(frame_offset);
    }
    shape_ = base.shape_;
    direct_ = base.direct_;
    generation_ = base.generation_;
    return true;
}

bool SubSourceControls::modulate_levels(const SubSourceControls& base,
                                       const float targets[sub_source_lane_count],
                                       uint16_t frame_offset) {
    if (targets == nullptr || frame_offset >= SLATE_AUDIO_BLOCK_FRAMES) return false;
    for (uint8_t lane = 0; lane < sub_source_lane_count; ++lane)
        if (!within_range(level_parameters[lane], targets[lane])) return false;
    SubSourceRamp* ramps[sub_source_lane_count]{&saw_, &pulse_, &sub_, &noise_};
    for (uint8_t lane = 0; lane < sub_source_lane_count; ++lane) {
        auto& ramp = *ramps[lane];
        if (ramp.target != targets[lane])
            ramp = {ramp.value(frame_offset, SLATE_AUDIO_BLOCK_FRAMES), targets[lane], frame_offset};
    }
    shape_ = base.shape_;
    direct_ = base.direct_;
    generation_ = base.generation_;
    gains_moving_ = !(constant_ramp(saw_) && constant_ramp(pulse_) &&
        constant_ramp(sub_) && constant_ramp(noise_));
    return true;
}

void SubSourceControls::settle_block() {
    saw_.settle();
    pulse_.settle();
    sub_.settle();
    noise_.settle();
    width_.settle();
    gains_moving_ = false;
    duty_target_ = duty_word(width_.target, slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH]);
    duty_step_ = 0;
}

void SubSourceControls::prepare_duty() {
    const auto& descriptor = slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH];
    duty_target_ = duty_word(width_.target, descriptor);
    duty_step_ = 0;
    if (!constant_ramp(width_)) {
        duty_step_ = duty_step(duty_word(width_.previous, descriptor), duty_target_,
                               SLATE_AUDIO_BLOCK_FRAMES);
    }
}

void SubSourceControls::retarget_duty(uint16_t frame_offset) {
    const uint32_t current = duty_at_position(duty_target_, duty_step_, frame_offset);
    const auto& descriptor = slate_parameters[SLATE_PARAMETER_ENGINE_SUB_OSC_PULSE_WIDTH];
    duty_target_ = duty_word(width_.target, descriptor);
    const uint16_t remaining = SLATE_AUDIO_BLOCK_FRAMES - frame_offset - 1u;
    duty_step_ = duty_step(current, duty_target_, remaining);
}

bool SubSourceControls::prepare_span(const PhaseIncrementSpan& increments, uint16_t frames,
    const EngineBlockContext& block, SubSourceSpan& output) const {
    output.frames_ = 0;
    if (generation_ == 0 || frames == 0 || block.frames != SLATE_AUDIO_BLOCK_FRAMES ||
        block.frame_offset >= block.frames || frames > block.frames - block.frame_offset ||
        increments.moving_frames_ > frames || increments.start_ > sub_maximum_phase_increment ||
        increments.target_ > sub_maximum_phase_increment) return false;
    output.gain_stride_ = gains_moving_;
    output.duty_step_ = duty_step_;
    // Anchor at the block endpoint so every split reaches the same final duty.
    const uint32_t remaining = block.frames - block.frame_offset - 1;
    output.duty_ = duty_target_ - static_cast<uint32_t>(duty_step_) * remaining;
    if (output.gain_stride_) {
        const SubSourceGains targets{saw_.target, pulse_.target, sub_.target, noise_.target};
        const bool pulse_fixed = constant_ramp(pulse_);
        const bool sub_fixed = constant_ramp(sub_);
        const bool noise_fixed = constant_ramp(noise_);
        if (pulse_fixed && sub_fixed && noise_fixed && !constant_ramp(saw_)) {
            const uint16_t last_frame = SLATE_AUDIO_BLOCK_FRAMES - 1u;
            const uint16_t ramp_frames = saw_.start_frame == 0 ? SLATE_AUDIO_BLOCK_FRAMES :
                static_cast<uint16_t>(last_frame - saw_.start_frame);
            const float step = ramp_frames == 0 ? 0 :
                (saw_.target - saw_.previous) / static_cast<float>(ramp_frames);
            const uint16_t end_position = static_cast<uint16_t>(block.frame_offset + frames);
            const uint16_t exclusive_end = end_position > last_frame ? last_frame : end_position;
            uint16_t position = block.frame_offset;
            if (saw_.start_frame != 0) {
                const uint16_t hold_end = saw_.start_frame + 1u < exclusive_end
                    ? static_cast<uint16_t>(saw_.start_frame + 1u) : exclusive_end;
                const SubSourceGains held{saw_.previous, targets.pulse, targets.sub, targets.noise};
                for (; position < hold_end; ++position)
                    output.gains_[position - block.frame_offset] = held;
                float k = static_cast<float>(position - saw_.start_frame);
                for (; position < exclusive_end; ++position, k += 1)
                    output.gains_[position - block.frame_offset] = {
                        saw_.previous + step * k, targets.pulse, targets.sub, targets.noise};
            } else {
                float k = static_cast<float>(position + 1u);
                for (; position < exclusive_end; ++position, k += 1)
                    output.gains_[position - block.frame_offset] = {
                        saw_.previous + step * k, targets.pulse, targets.sub, targets.noise};
            }
            if (end_position > last_frame) output.gains_[last_frame - block.frame_offset] = targets;
        } else {
            for (uint16_t i = 0; i < frames; ++i) output.gains_[i] = targets;
            if (!constant_ramp(saw_))
                fill_moving_ramp_lane(saw_, block.frame_offset, frames, output.gains_, &SubSourceGains::saw);
            if (!pulse_fixed)
                fill_moving_ramp_lane(pulse_, block.frame_offset, frames, output.gains_, &SubSourceGains::pulse);
            if (!sub_fixed)
                fill_moving_ramp_lane(sub_, block.frame_offset, frames, output.gains_, &SubSourceGains::sub);
            if (!noise_fixed)
                fill_moving_ramp_lane(noise_, block.frame_offset, frames, output.gains_, &SubSourceGains::noise);
        }
    } else {
        output.gains_[0] = {saw_.target, pulse_.target, sub_.target, noise_.target};
    }
    output.shape_ = shape_;
    output.direct_ = direct_;
    output.frames_ = frames;
    return true;
}
}
