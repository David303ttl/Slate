/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DRIVE_SATURATOR_H
#define SLATE_DRIVE_SATURATOR_H
#include <cstdint>
#include "block_ramp.h"

namespace slate {
enum class DriveType : uint32_t { soft, warm, hard, fuzz, fold, square };

/* Post-filter Drive: static dry + wet blend. Soft uses a C2-continuous quintic saturator
 * q(t) = t (1 - 2/3 t^2 + 1/5 t^4) clamped at |t| = 1 (where q(+-1) = +-8/15).
 * At settled 0%, wet is zero and the filter sample passes unchanged. For every nonzero
 * input and every block-ramp state, y/x stays within [drive_minimum_magnitude_ratio,
 * drive_maximum_magnitude_ratio]. Non-finite inputs propagate because dry >= 0.40 > 0. */
constexpr float drive_maximum_wet_mix = 0.60f;
constexpr float drive_maximum_wet_slope = 1.70f;
constexpr float drive_wet_ceiling = 0.18f;
constexpr float drive_quintic_clamp = 1.0f;
constexpr float drive_quintic_ceiling_value = 8.0f / 15.0f;
constexpr float drive_quintic_inverse_ceiling = 15.0f / 8.0f;
constexpr float drive_quintic_cubic = 2.0f / 3.0f;
constexpr float drive_quintic_quintic = 1.0f / 5.0f;
constexpr float drive_minimum_magnitude_ratio = 1 - drive_maximum_wet_mix;
constexpr float drive_maximum_magnitude_ratio =
    drive_minimum_magnitude_ratio + drive_maximum_wet_mix * drive_maximum_wet_slope;
constexpr float drive_bypass_input_scale = drive_quintic_ceiling_value / drive_wet_ceiling;

/* The other types render y = dry x + wet c(scale x) with a per-type curve c, c(0) = 0, so silence maps
 * to silence. Wet mix rises as drive_shaped_wet_slope x amount and is wet-only from 50 %. The makeup
 * matches output RMS to input RMS for a drive_shaped_calibration_peak sine at 100 %. Dry stays above
 * zero below 50 %; at 100 % the dry term 0 x non-finite input still yields NaN. */
constexpr float drive_shaped_wet_slope = 2.0f;
constexpr float drive_shaped_calibration_peak = 0.25f;
struct DriveShape {
    float minimum_gain; /* Input scale towards 0 % and at 100 % amount. */
    float maximum_gain;
    float makeup;       /* Wet level per unit of curve output at full wet mix. */
};
constexpr float drive_warm_cubic = 1.0f / 3.0f;
constexpr float drive_warm_ceiling = 2.0f / 3.0f;
constexpr float drive_warm_floor = 0.25f;
constexpr float drive_fuzz_direct = 0.25f;
constexpr float drive_fuzz_ceiling = 1.0f;
/* Fold: sin(pi/2 t) from a triangle fold of t into [-1, 1] and a binary32 odd polynomial
 * (max error 1.6e-6). |t| is capped so the period reduction stays in integer range. */
constexpr float drive_fold_sine_1 = 1.57079237f;
constexpr float drive_fold_sine_3 = -0.645905931f;
constexpr float drive_fold_sine_5 = 0.0794646451f;
constexpr float drive_fold_sine_7 = -0.00435265501f;
constexpr float drive_fold_period = 4.0f;
constexpr float drive_fold_inverse_period = 1.0f / drive_fold_period;
constexpr float drive_fold_input_limit = 64.0f;
constexpr float drive_fold_phase_offset = drive_fold_input_limit + 1;
constexpr float drive_fold_half_period = 2.0f;
constexpr float drive_fold_mirror = 3.0f;
constexpr float drive_warm_minimum_gain = 1.5f;
constexpr float drive_warm_maximum_gain = 4.0f;
constexpr float drive_warm_makeup = 0.45239f;
constexpr DriveShape drive_warm_shape{drive_warm_minimum_gain, drive_warm_maximum_gain, drive_warm_makeup};
constexpr float drive_hard_minimum_gain = 3.0f;
constexpr float drive_hard_maximum_gain = 10.0f;
constexpr float drive_hard_makeup = 0.19435f;
constexpr DriveShape drive_hard_shape{drive_hard_minimum_gain, drive_hard_maximum_gain, drive_hard_makeup};
constexpr float drive_fuzz_minimum_gain = 2.0f;
constexpr float drive_fuzz_maximum_gain = 6.0f;
constexpr float drive_fuzz_makeup = 0.45516f;
constexpr DriveShape drive_fuzz_shape{drive_fuzz_minimum_gain, drive_fuzz_maximum_gain, drive_fuzz_makeup};
constexpr float drive_fold_minimum_gain = 2.0f;
constexpr float drive_fold_maximum_gain = 8.0f;
constexpr float drive_fold_makeup = 0.28312f;
constexpr DriveShape drive_fold_shape{drive_fold_minimum_gain, drive_fold_maximum_gain, drive_fold_makeup};
constexpr float drive_square_minimum_gain = 6.0f;
constexpr float drive_square_maximum_gain = 32.0f;
constexpr float drive_square_makeup = 0.18168f;
constexpr DriveShape drive_square_shape{drive_square_minimum_gain, drive_square_maximum_gain, drive_square_makeup};
constexpr DriveShape drive_shapes[] = {drive_warm_shape, drive_hard_shape, drive_fuzz_shape, drive_fold_shape,
                                       drive_square_shape};
constexpr const DriveShape& drive_shape(DriveType type) {
    return drive_shapes[static_cast<uint32_t>(type) - static_cast<uint32_t>(DriveType::warm)];
}
/* Asymmetric curves add DC that the filter removes after Drive. */
constexpr bool drive_adds_dc(DriveType type) { return type == DriveType::warm || type == DriveType::fuzz; }

struct DriveWarmCurve {
    [[gnu::always_inline]] static float apply(float t) {
        if (t >= 1) return drive_warm_ceiling;
        if (t >= 0) return t * (1 - drive_warm_cubic * t * t);
        return t > -drive_warm_floor ? t : -drive_warm_floor;
    }
};
struct DriveHardCurve {
    [[gnu::always_inline]] static float apply(float t) { return t > 1 ? 1 : (t < -1 ? -1 : t); }
};
struct DriveFuzzCurve {
    [[gnu::always_inline]] static float apply(float t) {
        const float magnitude = __builtin_fabsf(t);
        const float even = magnitude < 1 ? t * t : magnitude + magnitude - 1;
        const float value = even + drive_fuzz_direct * t;
        return value < drive_fuzz_ceiling ? value : drive_fuzz_ceiling;
    }
};
struct DriveFoldCurve {
    [[gnu::always_inline]] static float apply(float t) {
        /* Non-finite t maps into range; the dry term carries it to the output. */
        const float bounded = !(t < drive_fold_input_limit) ? drive_fold_input_limit
                            : (!(t > -drive_fold_input_limit) ? -drive_fold_input_limit : t);
        const float phase = bounded + drive_fold_phase_offset;
        const float wrapped = phase - drive_fold_period *
            static_cast<float>(static_cast<int32_t>(phase * drive_fold_inverse_period));
        const float u = wrapped < drive_fold_half_period ? wrapped - 1 : drive_fold_mirror - wrapped;
        const float square = u * u;
        return u * (drive_fold_sine_1 + square * (drive_fold_sine_3 + square * (drive_fold_sine_5 +
                                                                                square * drive_fold_sine_7)));
    }
};

struct DriveSaturator {
    float dry = 1;
    float wet = 0;
    float input_scale = drive_bypass_input_scale;
    DriveType type = DriveType::soft;

    bool operator==(const DriveSaturator& other) const {
        return dry == other.dry && wet == other.wet && input_scale == other.input_scale &&
            type == other.type;
    }
    bool operator!=(const DriveSaturator& other) const { return !(*this == other); }
};

inline DriveSaturator prepare_drive_saturator(float amount, DriveType type = DriveType::soft) {
    if (!(amount > 0)) return {};
    const float clamped = amount > 1 ? 1 : amount;
    if (type != DriveType::soft) {
        const DriveShape& shape = drive_shape(type);
        const float wet_mix = drive_shaped_wet_slope * clamped;
        const float mix = wet_mix < 1 ? wet_mix : 1;
        return {1 - mix, mix * shape.makeup,
                shape.minimum_gain + (shape.maximum_gain - shape.minimum_gain) * clamped, type};
    }
    const float mix = drive_maximum_wet_mix * clamped;
    const float slope = 1 + (drive_maximum_wet_slope - 1) * clamped;
    return {1 - mix, mix * drive_wet_ceiling * drive_quintic_inverse_ceiling,
            drive_quintic_ceiling_value * slope / drive_wet_ceiling, DriveType::soft};
}

[[gnu::always_inline]] inline float drive_saturate_quintic(float scaled) {
    if (__builtin_expect(!(__builtin_fabsf(scaled) < drive_quintic_clamp), 0))
        return scaled < 0 ? -drive_quintic_ceiling_value : drive_quintic_ceiling_value;
    const float square = scaled * scaled;
    return scaled * (1 - square * (drive_quintic_cubic - drive_quintic_quintic * square));
}

template<typename Curve>
[[gnu::always_inline]] inline void render_drive_curve(const float* input, float* output, uint16_t frames,
                                                      const DriveSaturator& state) {
    const float dry = state.dry, wet = state.wet, scale = state.input_scale;
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const float sample = input[frame];
        output[frame] = dry * sample + wet * Curve::apply(scale * sample);
    }
}

/* Steady render: exact bit-for-bit bypass when wet is zero; in-place is allowed.
 * Factors y = dry*x + wet*q(scale*x) into x*(g0 - t^2*(q3 - q5*t^2)) for |t| < 1
 * so the inner loop needs no per-sample dry multiply or add on the unclamped path. */
[[gnu::always_inline]] inline void render_drive_saturator(const float* input, float* output, uint16_t frames,
                                   const DriveSaturator& state) {
    const float dry = state.dry, wet = state.wet, scale = state.input_scale;
    if (wet == 0) {
        if (output != input)
            for (uint16_t frame = 0; frame < frames; ++frame) output[frame] = input[frame];
        return;
    }
    /* Branches, not a switch: the audio recurrence admits no jump table. */
    if (state.type == DriveType::warm) return render_drive_curve<DriveWarmCurve>(input, output, frames, state);
    if (state.type == DriveType::fuzz) return render_drive_curve<DriveFuzzCurve>(input, output, frames, state);
    if (state.type == DriveType::fold) return render_drive_curve<DriveFoldCurve>(input, output, frames, state);
    if (state.type != DriveType::soft) return render_drive_curve<DriveHardCurve>(input, output, frames, state);
    const float wet_slope = wet * scale;
    const float linear_gain = dry + wet_slope;
    const float cubic_term = wet_slope * drive_quintic_cubic;
    const float quintic_term = wet_slope * drive_quintic_quintic;
    const float wet_ceiling = wet * drive_quintic_ceiling_value;
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const float sample = input[frame];
        const float scaled = scale * sample;
        if (__builtin_expect(!(__builtin_fabsf(scaled) < drive_quintic_clamp), 0)) {
            output[frame] = dry * sample + (scaled < 0 ? -wet_ceiling : wet_ceiling);
        } else {
            const float square = scaled * scaled;
            output[frame] = sample * (linear_gain - square * (cubic_term - quintic_term * square));
        }
    }
}

template<typename Saturate>
[[gnu::always_inline]] inline DriveSaturator render_drive_ramp(const float* input, float* output, uint16_t frames,
                                                               const DriveSaturator& from, const DriveSaturator& to,
                                                               uint16_t offset, uint16_t ramp_frames,
                                                               const Saturate& saturate) {
    const float reciprocal = block_reciprocal(ramp_frames);
    const float dry_delta = to.dry - from.dry;
    const float wet_delta = to.wet - from.wet;
    const float scale_delta = to.input_scale - from.input_scale;
    const float dry_step = dry_delta * reciprocal;
    const float wet_step = wet_delta * reciprocal;
    const float scale_step = scale_delta * reciprocal;
    const float start = static_cast<float>(offset);
    float dry = from.dry + dry_step * start;
    float wet = from.wet + wet_step * start;
    float scale = from.input_scale + scale_step * start;
    const bool finishes = offset + frames >= ramp_frames;
    const uint16_t ramp_count = finishes ? static_cast<uint16_t>(frames - 1) : frames;
    for (uint16_t frame = 0; frame < ramp_count; ++frame) {
        dry += dry_step;
        wet += wet_step;
        scale += scale_step;
        const float sample = input[frame];
        output[frame] = dry * sample + wet * saturate(scale * sample);
    }
    if (finishes && frames != 0) {
        const float sample = input[frames - 1];
        output[frames - 1] = to.wet == 0 ? sample
            : to.dry * sample + to.wet * saturate(to.input_scale * sample);
        return to;
    }
    return {dry, wet, scale, to.type};
}

[[gnu::always_inline]] inline DriveSaturator render_drive_saturator_ramp(const float* input, float* output, uint16_t frames,
                                                  const DriveSaturator& from, const DriveSaturator& to,
                                                  uint16_t offset = 0,
                                                  uint16_t ramp_frames = SLATE_AUDIO_BLOCK_FRAMES) {
    const auto ramp = [&](auto curve) {
        return render_drive_ramp(input, output, frames, from, to, offset, ramp_frames,
                                 [](float scaled) { return decltype(curve)::apply(scaled); });
    };
    if (to.type == DriveType::warm) return ramp(DriveWarmCurve{});
    if (to.type == DriveType::fuzz) return ramp(DriveFuzzCurve{});
    if (to.type == DriveType::fold) return ramp(DriveFoldCurve{});
    if (to.type != DriveType::soft) return ramp(DriveHardCurve{});
    return render_drive_ramp(input, output, frames, from, to, offset, ramp_frames,
                             [](float scaled) { return drive_saturate_quintic(scaled); });
}
}
#endif
