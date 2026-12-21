/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include <algorithm>
#include "sub_source.h"
#include "instrument_limits.h"
#include "noise_generator.h"
#include "oscillator_waveforms.h"

namespace slate {
namespace {
constexpr uint32_t noise_binding_seed = UINT32_C(0x6D2B79F5);
constexpr uint32_t noise_slot_multiplier = UINT32_C(0x9E3779B9);
constexpr float sub_pulse_source_polarity = -1.0f;
constexpr float sub_pulse_mix_scale = sub_source_mix_scale * sub_pulse_source_polarity;
constexpr float noise_mix_scale = oscillator_unit_saw_scale * sub_source_mix_scale;
constexpr float shape_weight_step = 1 / static_cast<float>(sub_shape_transition_frames);

constexpr uint8_t one_octave_divider_bits = 1;
constexpr uint8_t two_octave_divider_bits = 2;

/* Phase word of the sub: the low divider bits above the undivided phase. `divider_bits` is 1 or 2, so
 * shifting left by (32 - divider_bits) masks out higher divider bits automatically. */
[[gnu::always_inline]] inline uint32_t divided_phase_word(uint32_t divider, uint32_t phase, uint8_t divider_bits) {
    return (divider << (oscillator_phase_word_bits - divider_bits)) | (phase >> divider_bits);
}

[[gnu::always_inline]] inline void advance_oscillator(uint32_t& phase, uint32_t& divider, uint32_t& duty,
                                                      uint32_t increment, uint32_t duty_step) {
    const uint32_t next_phase = phase + increment;
    if (next_phase < phase) ++divider;
    phase = next_phase;
    duty += duty_step;
}

[[gnu::always_inline]] inline void route_sub(float& sub, float& direct, float& weight, bool enabled) {
    weight = direct_weight_next(weight, enabled);
    direct = sub * weight;
    sub *= direct_unit_weight - weight;
}

struct SubLane {
    uint8_t divider_bits;
    uint8_t duty_log2;
    float duty_offset;
    bool sine;
    bool silent;
};

constexpr SubLane silent_sub_lane{0, 0, 0, false, true};
constexpr uint8_t sub_shape_count = 1 + std::max({
    SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_1OCT, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_2OCT,
    SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_2OCT_NARROW, SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SINE_1OCT,
    SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SINE_2OCT});

struct SubLaneTable {
    SubLane lanes[sub_shape_count];
};

constexpr SubLaneTable make_sub_lanes() {
    SubLaneTable table{};
    for (SubLane& lane : table.lanes) lane = silent_sub_lane;
    table.lanes[SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_1OCT] =
        {one_octave_divider_bits, row_half_duty_log2, row_half_duty_offset, false, false};
    table.lanes[SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_2OCT] =
        {two_octave_divider_bits, row_half_duty_log2, row_half_duty_offset, false, false};
    table.lanes[SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SUB_2OCT_NARROW] =
        {two_octave_divider_bits, row_quarter_duty_log2, row_quarter_duty_offset, false, false};
    table.lanes[SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SINE_1OCT] = {one_octave_divider_bits, 0, 0, true, false};
    table.lanes[SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SINE_2OCT] = {two_octave_divider_bits, 0, 0, true, false};
    return table;
}

constexpr SubLaneTable sub_lanes = make_sub_lanes();

inline SubLane sub_lane(uint8_t shape) {
    return shape < sub_shape_count ? sub_lanes.lanes[shape] : silent_sub_lane;
}

/* Unit-amplitude sub lane at the divider state and phase of the main cycle. Squares read the main
 * cycle's row, band-limited for the higher main pitch, and saturate to the unit bound. */
inline float sub_wave(const SubLane& lane, uint32_t divider, uint32_t phase, const PackedRowBlend& rows,
                      float position) {
    if (lane.silent) return 0;
    const uint32_t sub_phase = divided_phase_word(divider, phase, lane.divider_bits);
    if (lane.sine) return oscillator_sine_word(sub_phase);
    return row_pulse_fraction(rows, sub_phase, lane.duty_log2, lane.duty_offset, position);
}

inline SubSourceGains scale_gains(const SubSourceGains& gains) {
    return {gains.saw * sub_source_mix_scale,
        gains.pulse * sub_pulse_mix_scale,
        gains.sub * sub_source_mix_scale, gains.noise * noise_mix_scale};
}

inline bool active_lanes(const SubSourceGains& gains) {
    return gains.saw > 0 && gains.pulse > 0 && gains.sub > 0 && gains.noise > 0;
}
}

bool SubSource::initialize(const VoiceInitializationContext& identity, const SubSourceControls& controls) {
    if (identity.slot_incarnation == 0 || identity.engine_generation == 0 ||
        identity.slot_index >= voice_allocation_timbre_count || controls.generation_ == 0) return false;
    SubSource candidate{};
    candidate.noise_ = noise_seed(noise_binding_seed ^ static_cast<uint32_t>(identity.slot_incarnation) ^
        (static_cast<uint32_t>(identity.slot_index) * noise_slot_multiplier) ^ identity.engine_generation);
    candidate.shape_ = controls.shape_;
    candidate.target_shape_ = controls.shape_;
    candidate.direct_weight_ = controls.direct_ ? direct_unit_weight : 0;
    candidate.shape_position_ = sub_shape_transition_frames;
    candidate.rows_ = row_level_unheld;
    *this = candidate;
    return true;
}

bool SubSource::render(const SubSourceSpan& span, const PhaseIncrementSpan& trajectory, const RowHint& hint,
                       float* output, DirectLane* direct) {
    if (output == nullptr || span.frames_ == 0 || noise_ == 0) return false;
    const PackedRowBlend rows = builtin_saw_span(rows_, hint, span.frames_);
    float* lane = nullptr;
    if (direct != nullptr) {
        direct->active = direct_routed(direct_weight_, span.direct_);
        if (direct->active) lane = direct->samples;
    }
    if (!trajectory.moving()) return render_prepared<false>(span, trajectory, output, lane, rows);
    return render_prepared<true>(span, trajectory, output, lane, rows);
}

template<bool moving_pitch>
bool SubSource::render_prepared(const SubSourceSpan& span, const PhaseIncrementSpan& trajectory,
                                float* output, float* direct, const PackedRowBlend& rows) {
    PhaseIncrementCursor pitch{};
    if constexpr (moving_pitch) pitch = trajectory.cursor();
    uint16_t offset = 0;
    while (offset < span.frames_) {
        if (!transitioning() && target_shape_ != span.shape_) {
            target_shape_ = span.shape_;
            shape_position_ = 0;
        }
        if (transitioning()) {
            const auto remaining = static_cast<uint16_t>(sub_shape_transition_frames - shape_position_);
            const auto end = static_cast<uint16_t>(std::min<unsigned>(span.frames_, offset + remaining));
            render_transition_span(span, output, direct, offset, end, trajectory, pitch, rows);
            if (!transitioning()) shape_ = target_shape_;
            offset = end;
        } else {
            const SubLane lane = sub_lane(shape_);
            const bool all_active = active_lanes(span.gains_[offset * span.gain_stride_]) &&
                (span.gain_stride_ == 0 || active_lanes(span.gains_[(span.frames_ - 1u) * span.gain_stride_]));
            const auto render_steady_tail = [&](uint16_t start) {
                if (span.gain_stride_ == 0) {
                    if (lane.sine)
                        render_full_row<true, true, moving_pitch>(span, output, start, span.frames_,
                                                                  trajectory, pitch, rows.current);
                    else
                        render_full_row<true, false, moving_pitch>(span, output, start, span.frames_,
                                                                   trajectory, pitch, rows.current);
                } else {
                    if (lane.sine)
                        render_full_row<false, true, moving_pitch>(span, output, start, span.frames_,
                                                                   trajectory, pitch, rows.current);
                    else
                        render_full_row<false, false, moving_pitch>(span, output, start, span.frames_,
                                                                    trajectory, pitch, rows.current);
                }
            };
            if (direct == nullptr && all_active && !lane.silent && span.gain_stride_ <= 1u) {
                if (!rows.fading) {
                    render_steady_tail(offset);
                } else {
                    const uint16_t progress = static_cast<uint16_t>(rows.progress);
                    const uint16_t fade_limit = progress < row_fade_frames - 1u
                        ? static_cast<uint16_t>(row_fade_frames - 1u - progress) : uint16_t{0};
                    const uint16_t fade_end = span.frames_ < fade_limit ? span.frames_ : fade_limit;
                    if (offset < fade_end) {
                        if (lane.sine)
                            render_full_row_fade<true, moving_pitch>(span, output, offset, fade_end,
                                                                     trajectory, pitch, rows);
                        else
                            render_full_row_fade<false, moving_pitch>(span, output, offset, fade_end,
                                                                      trajectory, pitch, rows);
                    }
                    if (fade_end < span.frames_) render_steady_tail(fade_end > offset ? fade_end : offset);
                }
            } else {
                render_general_span(span, output, direct, offset, span.frames_, trajectory, pitch, rows);
            }
            break;
        }
    }
    return true;
}

[[gnu::always_inline]] inline void SubSource::publish_oscillator(uint32_t phase, uint32_t divider,
                                                                  uint32_t noise_word) {
    phase_ = phase;
    divider_ = static_cast<uint8_t>(divider & sub_divider_mask);
    noise_ = noise_word;
}

template<bool steady_gains_only, bool sub_sine, bool moving_pitch>
void SubSource::render_full_row(const SubSourceSpan& span, float* output, uint16_t offset, uint16_t end,
                                const PhaseIncrementSpan& trajectory, PhaseIncrementCursor& pitch,
                                const PackedSawRow& row_state) {
    const PackedSawRow row = row_state;
    const SubLane lane = sub_lane(shape_);
    const uint32_t sub_back = sub_sine ? 0u : row.back_offset(lane.duty_log2);
    const uint8_t divider_bits = lane.divider_bits;
    const float duty_offset = lane.duty_offset;
    uint32_t phase = phase_;
    uint32_t divider = divider_;
    uint32_t noise_word = noise_;
    const auto steady_gains = scale_gains(span.gains_[0]);
    uint32_t duty = span.duty_phase_at(offset);
    const uint32_t duty_step = static_cast<uint32_t>(span.duty_step_);
    const uint32_t fixed_increment = trajectory.target();
    for (uint16_t i = offset; i < end; ++i) {
        const auto gains = steady_gains_only ? steady_gains : scale_gains(span.gains_[i]);
        const float ramp = row.sample(phase);
        const float saw = ramp * gains.saw;
        const float pulse = (row.sample(phase - duty) - ramp + oscillator_saw_word(duty)) * gains.pulse;
        const uint32_t sub_phase = divided_phase_word(divider, phase, divider_bits);
        float sub;
        if constexpr (sub_sine) {
            sub = oscillator_sine_word(sub_phase) * gains.sub;
        } else {
            sub = row_unit_bound(row.delayed_difference(sub_phase, sub_back) + duty_offset) * gains.sub;
        }
        noise_word = noise_advance(noise_word);
        const float noise = oscillator_bipolar_word(noise_word) * gains.noise;
        output[i] = ((saw + pulse) + sub) + noise;
        const uint32_t increment = moving_pitch ? trajectory.next(i, pitch) : fixed_increment;
        advance_oscillator(phase, divider, duty, increment, duty_step);
    }
    publish_oscillator(phase, divider, noise_word);
}

template<bool sub_sine, bool moving_pitch>
void SubSource::render_full_row_fade(const SubSourceSpan& span, float* output, uint16_t offset, uint16_t end,
                                     const PhaseIncrementSpan& trajectory, PhaseIncrementCursor& pitch,
                                     const PackedRowBlend& row_state) {
    const PackedSawRow current = row_state.current;
    const PackedSawRow retiring = row_state.retiring;
    const float progress = row_state.progress;
    const SubLane lane = sub_lane(shape_);
    const uint32_t current_sub_back = sub_sine ? 0u : current.back_offset(lane.duty_log2);
    const uint32_t retiring_sub_back = sub_sine ? 0u : retiring.back_offset(lane.duty_log2);
    const uint8_t divider_bits = lane.divider_bits;
    const float duty_offset = lane.duty_offset;
    uint32_t phase = phase_;
    uint32_t divider = divider_;
    uint32_t noise_word = noise_;
    uint32_t duty = span.duty_phase_at(offset);
    const uint32_t duty_step = static_cast<uint32_t>(span.duty_step_);
    const uint32_t fixed_increment = trajectory.target();
    const uint8_t gain_stride = span.gain_stride_;
    float weight = (progress + static_cast<float>(offset)) * row_fade_weight_step;
    for (uint16_t i = offset; i < end; ++i) {
        const auto gains = scale_gains(span.gains_[i * gain_stride]);
        const uint32_t delayed_phase = phase - duty;
        const uint32_t sub_phase = divided_phase_word(divider, phase, divider_bits);
        const float ramp = PackedRowBlend::blend_q14(current.sample_q14(phase),
                                                     retiring.sample_q14(phase), weight);
        const float delayed = PackedRowBlend::blend_q14(current.sample_q14(delayed_phase),
                                                        retiring.sample_q14(delayed_phase), weight);
        const float saw = ramp * gains.saw;
        const float pulse = (delayed - ramp + oscillator_saw_word(duty)) * gains.pulse;
        float sub;
        if constexpr (sub_sine) {
            sub = oscillator_sine_word(sub_phase) * gains.sub;
        } else {
            const float diff = PackedRowBlend::blend_q14(
                current.delayed_difference_q14(sub_phase, current_sub_back),
                retiring.delayed_difference_q14(sub_phase, retiring_sub_back), weight);
            sub = row_unit_bound(diff + duty_offset) * gains.sub;
        }
        noise_word = noise_advance(noise_word);
        const float noise = oscillator_bipolar_word(noise_word) * gains.noise;
        output[i] = ((saw + pulse) + sub) + noise;
        const uint32_t increment = moving_pitch ? trajectory.next(i, pitch) : fixed_increment;
        advance_oscillator(phase, divider, duty, increment, duty_step);
        weight = (progress + static_cast<float>(i + 1u)) * row_fade_weight_step;
    }
    publish_oscillator(phase, divider, noise_word);
}

void SubSource::render_general_span(const SubSourceSpan& span, float* output, float* direct, uint16_t offset,
                                    uint16_t end, const PhaseIncrementSpan& trajectory, PhaseIncrementCursor& pitch,
                                    const PackedRowBlend& row_state) {
    const PackedSawRow current = row_state.current;
    const PackedSawRow retiring = row_state.retiring;
    const float progress = row_state.progress;
    const bool row_fading = row_state.fading;
    const SubLane lane = sub_lane(shape_);
    const uint32_t current_sub_back = lane.silent || lane.sine ? 0u : current.back_offset(lane.duty_log2);
    const uint32_t retiring_sub_back =
        !row_fading || lane.silent || lane.sine ? 0u : retiring.back_offset(lane.duty_log2);
    uint32_t phase = phase_;
    uint32_t divider = divider_;
    uint32_t noise_word = noise_;
    float direct_weight = direct_weight_;
    uint32_t duty = span.duty_phase_at(offset);
    const uint32_t duty_step = static_cast<uint32_t>(span.duty_step_);
    for (uint16_t i = offset; i < end; ++i) {
        const auto& raw = span.gains_[i * span.gain_stride_];
        const auto gains = scale_gains(raw);
        float weight = 0;
        bool blend_retiring = false;
        if (row_fading) {
            weight = (progress + static_cast<float>(i)) * row_fade_weight_step;
            blend_retiring = weight < oscillator_bipolar_positive;
        }
        const bool saw_on = raw.saw != 0;
        const bool pulse_on = raw.pulse != 0;
        float ramp = 0;
        if (saw_on || pulse_on) {
            const int32_t current_ramp = current.sample_q14(phase);
            ramp = blend_retiring ? PackedRowBlend::blend_q14(current_ramp, retiring.sample_q14(phase), weight)
                                  : static_cast<float>(current_ramp) * builtin_saw_sample_scale;
        }
        const float saw = saw_on ? ramp * gains.saw : 0;
        float pulse = 0;
        if (pulse_on) {
            const uint32_t delayed_phase = phase - duty;
            const int32_t current_delayed = current.sample_q14(delayed_phase);
            const float delayed = blend_retiring
                ? PackedRowBlend::blend_q14(current_delayed, retiring.sample_q14(delayed_phase), weight)
                : static_cast<float>(current_delayed) * builtin_saw_sample_scale;
            pulse = (delayed - ramp + oscillator_saw_word(duty)) * gains.pulse;
        }
        float sub = 0;
        if (raw.sub != 0 && !lane.silent) {
            const uint32_t sub_phase = divided_phase_word(divider, phase, lane.divider_bits);
            if (lane.sine) {
                sub = oscillator_sine_word(sub_phase) * gains.sub;
            } else {
                const int32_t current_diff = current.delayed_difference_q14(sub_phase, current_sub_back);
                const float difference = blend_retiring
                    ? PackedRowBlend::blend_q14(current_diff,
                                                retiring.delayed_difference_q14(sub_phase, retiring_sub_back),
                                                weight)
                    : static_cast<float>(current_diff) * builtin_saw_sample_scale;
                sub = row_unit_bound(difference + lane.duty_offset) * gains.sub;
            }
        }
        float noise = 0;
        if (raw.noise != 0) {
            noise_word = noise_advance(noise_word);
            noise = oscillator_bipolar_word(noise_word) * gains.noise;
        }
        if (direct != nullptr) route_sub(sub, direct[i], direct_weight, span.direct_);
        output[i] = ((saw + pulse) + sub) + noise;
        const uint32_t increment = trajectory.next(i, pitch);
        advance_oscillator(phase, divider, duty, increment, duty_step);
    }
    publish_oscillator(phase, divider, noise_word);
    direct_weight_ = direct_weight;
}

void SubSource::render_transition_span(const SubSourceSpan& span, float* output, float* direct, uint16_t offset,
                                       uint16_t end, const PhaseIncrementSpan& trajectory, PhaseIncrementCursor& pitch,
                                       const PackedRowBlend& row_state) {
    const PackedRowBlend rows = row_state;
    const SubLane lane = sub_lane(shape_);
    const SubLane target_lane = sub_lane(target_shape_);
    uint32_t phase = phase_;
    uint32_t divider = divider_;
    uint32_t noise_word = noise_;
    uint8_t shape_position = shape_position_;
    float direct_weight = direct_weight_;
    uint32_t duty = span.duty_phase_at(offset);
    const uint32_t duty_step = static_cast<uint32_t>(span.duty_step_);
    for (uint16_t i = offset; i < end; ++i) {
        const auto& raw = span.gains_[i * span.gain_stride_];
        const auto gains = scale_gains(raw);
        const auto position = static_cast<float>(i);
        const bool saw_on = raw.saw != 0;
        const bool pulse_on = raw.pulse != 0;
        const float ramp = saw_on || pulse_on ? rows.sample(phase, position) : 0;
        const float saw = saw_on ? ramp * gains.saw : 0;
        const float pulse = pulse_on ? row_pulse(rows, phase, duty, position, ramp) * gains.pulse : 0;
        float sub = raw.sub != 0 ? sub_wave(lane, divider, phase, rows, position) * gains.sub : 0;
        ++shape_position;
        if (raw.sub != 0) {
            const float target = sub_wave(target_lane, divider, phase, rows, position) * gains.sub;
            sub = shape_position == sub_shape_transition_frames ? target :
                sub + (target - sub) * (static_cast<float>(shape_position) * shape_weight_step);
        }
        float noise = 0;
        if (raw.noise != 0) {
            noise_word = noise_advance(noise_word);
            noise = oscillator_bipolar_word(noise_word) * gains.noise;
        }
        if (direct != nullptr) route_sub(sub, direct[i], direct_weight, span.direct_);
        output[i] = ((saw + pulse) + sub) + noise;
        const uint32_t increment = trajectory.next(i, pitch);
        advance_oscillator(phase, divider, duty, increment, duty_step);
    }
    publish_oscillator(phase, divider, noise_word);
    direct_weight_ = direct_weight;
    shape_position_ = shape_position;
}
}
