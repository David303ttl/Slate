/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_CHARACTER_FILTER_H
#define SLATE_CHARACTER_FILTER_H
#include <cstdint>
#include "state_variable_filter.h"

namespace slate {
enum class CharacterFilterType : uint8_t { clean12, ladder24, ms20, diode18 };

constexpr float character_saturation_level = 0.5f;
constexpr float character_saturation_clamp_ratio = 1.5f;
constexpr float character_saturation_clamp = character_saturation_clamp_ratio * character_saturation_level;
constexpr float character_saturation_curve = 4.0f / (27.0f * character_saturation_level * character_saturation_level);

constexpr float ladder_oscillation_feedback = 4.0f;
constexpr float ms20_oscillation_feedback = 2.0f;
constexpr float character_feedback_overdrive = 1.1f;
constexpr float ladder_maximum_feedback = ladder_oscillation_feedback * character_feedback_overdrive;
constexpr float ms20_maximum_feedback = ms20_oscillation_feedback * character_feedback_overdrive;
/* Diode 18: three poles at the cutoff and a feedback high-pass at sqrt(3)/8 of it. The fixed
 * ratio keeps the loop shape; its -180 degree crossing needs k = 9.89 at 1.89 x cutoff. */
constexpr float diode_feedback_highpass_ratio = 0.21650635095f;
constexpr float diode_oscillation_feedback = 9.89f;
constexpr float diode_maximum_feedback = diode_oscillation_feedback * character_feedback_overdrive;

/* Free-oscillation RMS of each loop at unit output scale, resonance 1 and a 4 kHz cutoff. The loop
 * saturator alone sets it. The output scales bring every type to character_oscillation_rms (-18 dBFS). */
constexpr float character_oscillation_rms = 0.12589254f;
constexpr float ladder_oscillation_rms = 0.07244f;
constexpr float ms20_oscillation_rms = 0.2371f;
constexpr float diode_oscillation_rms = 0.02851f;
constexpr float ladder_output_scale = character_oscillation_rms / ladder_oscillation_rms;
constexpr float ms20_output_scale = character_oscillation_rms / ms20_oscillation_rms;
constexpr float diode_output_scale = character_oscillation_rms / diode_oscillation_rms;
constexpr float character_oscillation_onset = 0.9f;
constexpr float character_oscillation_level_droop = 0.25f;
constexpr float ms20_passband_gain = 1.115f;
constexpr float diode_compensated_passband_gain = 1.06f;
/* Without compensation the diode loop loses level in proportion to resonance, and the share of a program
 * above its feedback high-pass corner grows as the cutoff falls. The loss gain stops at the floor. */
constexpr float diode_uncompensated_loss = 0.4f;
constexpr float diode_uncompensated_cutoff_floor_g = 0.05f;
/* Keep the uncompensated shelf below the resonant peak and in the bass range as the filter opens.
 * Reduce makeup at low cutoffs where the peak contributes more of the program level. */
constexpr float ladder_bass_highpass_ratio = 0.29f;
constexpr float ladder_bass_open_corner_hz = 230.0f;
constexpr float ladder_bass_corner_range = 2.0f;
constexpr float ladder_bass_loss_slope = 1.6f;
constexpr float ladder_makeup_minimum_share = 0.10f;
constexpr float ladder_makeup_maximum_share = 0.47f;
constexpr float ladder_full_makeup_cutoff_hz = 4000.0f;

/* Each TPT stage grows a bounded input by at most max(1, g). */
constexpr float character_stage_growth = filter_bilinear_g(filter_qualified_ceiling_hz) > 1 ?
    filter_bilinear_g(filter_qualified_ceiling_hz) : 1.0f;
constexpr float ladder_state_limit = filter_roundoff_margin * character_stage_growth * character_stage_growth *
    character_stage_growth * character_stage_growth * character_saturation_level;
constexpr float ms20_input_state_limit = filter_roundoff_margin * character_stage_growth * utility_lowpass_state_limit;
constexpr float ms20_loop_state_limit = filter_roundoff_margin * character_stage_growth * character_stage_growth *
    ms20_maximum_feedback * character_saturation_level;
constexpr float ms20_state_limit = ms20_input_state_limit > ms20_loop_state_limit ?
    ms20_input_state_limit : ms20_loop_state_limit;
constexpr float diode_state_limit = ladder_state_limit;

struct LadderCoefficients {
    float stage = 0;
    float input = 0;
    float weight0 = 0, weight1 = 0, weight2 = 0, weight3 = 0;
    float highpass = 0;
    float feed_forward = 0;
    float output_scale = 1;
    bool bass_loss = false;
};
struct Ms20Coefficients {
    float stage = 0;
    float loop_input = 0;
    float weight2 = 0;
    float weight3 = 0;
    float feedback = 0;
    float output_scale = 1;
};

/* NaN maps to the positive clamp. */
[[gnu::always_inline]] inline float character_saturate(float u) {
    if (__builtin_expect(!(__builtin_fabsf(u) < character_saturation_clamp), 0))
        u = u < 0 ? -character_saturation_clamp : character_saturation_clamp;
    return u * (1 - character_saturation_curve * u * u);
}

struct DiodeCoefficients {
    float stage = 0;
    float input = 0;
    float weight0 = 0, weight1 = 0, weight2 = 0, weight_highpass = 0;
    float highpass = 0;
    float compensation = 0;
    float output_scale = 1;
    bool bass_compensation = false;
};

LadderCoefficients prepare_ladder(float g, float resonance, bool bass_compensation);
Ms20Coefficients prepare_ms20(float g, float resonance);
DiodeCoefficients prepare_diode(float g, float resonance, bool bass_compensation);

[[gnu::always_inline]] inline float split_input_highpass(float input, float coefficient, float& state) {
    const float v = (input - state) * coefficient, low = v + state;
    state = low + v;
    return input - low;
}

struct LadderHistory {
    float s0 = 0, s1 = 0, s2 = 0, s3 = 0, input_highpass = 0;
    bool within_bounds(float limit) const {
        return filter_within_limit(s0, limit) && filter_within_limit(s1, limit) &&
            filter_within_limit(s2, limit) && filter_within_limit(s3, limit) &&
            filter_within_limit(input_highpass, limit);
    }
};
struct DiodeHistory {
    float s0 = 0, s1 = 0, s2 = 0, highpass = 0, input_highpass = 0;
    bool within_bounds(float limit) const {
        return filter_within_limit(s0, limit) && filter_within_limit(s1, limit) &&
            filter_within_limit(s2, limit) && filter_within_limit(highpass, limit) &&
            filter_within_limit(input_highpass, limit);
    }
};
struct Ms20History {
    float lowpass1 = 0, lowpass2 = 0, highpass = 0;
    bool within_bounds(float limit) const {
        return filter_within_limit(lowpass1, limit) && filter_within_limit(lowpass2, limit) &&
            filter_within_limit(highpass, limit);
    }
};

template<bool bass_loss>
[[gnu::always_inline]] inline void render_ladder(const float* input, float* output, uint16_t frames,
                                                 const LadderCoefficients& c, LadderHistory& history) {
    const float stage = c.stage, in = c.input, feed_forward = c.feed_forward, highpass = c.highpass;
    const float w0 = c.weight0, w1 = c.weight1, w2 = c.weight2, w3 = c.weight3, scale = c.output_scale;
    float s0 = history.s0, s1 = history.s1, s2 = history.s2, s3 = history.s3, sx = history.input_highpass;
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const float x = input[frame];
        float sum = in * x + w0 * s0 + w1 * s1 + w2 * s2 + w3 * s3;
        if constexpr (bass_loss) sum += feed_forward * split_input_highpass(x, highpass, sx);
        const float u = character_saturate(sum);
        const float v0 = (u - s0) * stage, y0 = v0 + s0;
        s0 = y0 + v0;
        const float v1 = (y0 - s1) * stage, y1 = v1 + s1;
        s1 = y1 + v1;
        const float v2 = (y1 - s2) * stage, y2 = v2 + s2;
        s2 = y2 + v2;
        const float v3 = (y2 - s3) * stage, y3 = v3 + s3;
        s3 = y3 + v3;
        output[frame] = y3 * scale;
    }
    history.s0 = s0;
    history.s1 = s1;
    history.s2 = s2;
    history.s3 = s3;
    history.input_highpass = sx;
}

[[gnu::always_inline]] inline void render_ms20(const float* input, float* output, uint16_t frames,
                                               const Ms20Coefficients& c, Ms20History& history) {
    const float stage = c.stage, loop = c.loop_input, w2 = c.weight2, w3 = c.weight3;
    const float feedback = c.feedback, scale = c.output_scale;
    float s1 = history.lowpass1, s2 = history.lowpass2, s3 = history.highpass;
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const float v1 = (input[frame] - s1) * stage, y1 = v1 + s1;
        s1 = y1 + v1;
        const float u = character_saturate(loop * y1 + w2 * s2 + w3 * s3);
        const float v2 = (u - s2) * stage, y2 = v2 + s2;
        s2 = y2 + v2;
        const float v3 = (feedback * y2 - s3) * stage;
        s3 += v3 + v3;
        output[frame] = y2 * scale;
    }
    history.lowpass1 = s1;
    history.lowpass2 = s2;
    history.highpass = s3;
}

template<bool bass_compensation>
[[gnu::always_inline]] inline void render_diode(const float* input, float* output, uint16_t frames,
                                                const DiodeCoefficients& c, DiodeHistory& history) {
    const float stage = c.stage, in = c.input, compensation = c.compensation, scale = c.output_scale;
    const float w0 = c.weight0, w1 = c.weight1, w2 = c.weight2, wh = c.weight_highpass;
    const float highpass = c.highpass;
    float s0 = history.s0, s1 = history.s1, s2 = history.s2, sh = history.highpass;
    float sx = history.input_highpass;
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const float x = input[frame];
        float sum = in * x + w0 * s0 + w1 * s1 + w2 * s2 + wh * sh;
        if constexpr (bass_compensation) sum += compensation * split_input_highpass(x, highpass, sx);
        const float u = character_saturate(sum);
        const float v0 = (u - s0) * stage, y0 = v0 + s0;
        s0 = y0 + v0;
        const float v1 = (y0 - s1) * stage, y1 = v1 + s1;
        s1 = y1 + v1;
        const float v2 = (y1 - s2) * stage, y2 = v2 + s2;
        s2 = y2 + v2;
        const float vh = (y2 - sh) * highpass;
        sh += vh + vh;
        output[frame] = y2 * scale;
    }
    history.s0 = s0;
    history.s1 = s1;
    history.s2 = s2;
    history.highpass = sh;
    history.input_highpass = sx;
}
}
#endif
