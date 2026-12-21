/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ACID_SQUARE_WAVEFORM_H
#define SLATE_ACID_SQUARE_WAVEFORM_H

#include <cstdint>
#include "audio_cadence.h"
#include "oscillator_phase.h"
#include "oscillator_waveforms.h"

namespace slate {
constexpr float acid_square_low_anchor_hz = 10.0f;
constexpr float acid_square_mid_anchor_hz = 85.0f;
constexpr float acid_square_high_anchor_hz = 1000.0f;
constexpr float acid_square_low_anchor_span_hz =
    acid_square_mid_anchor_hz - acid_square_low_anchor_hz;
constexpr float acid_square_high_anchor_span_hz =
    acid_square_high_anchor_hz - acid_square_mid_anchor_hz;
constexpr float acid_square_low_span_reciprocal_hz = 1.0f / acid_square_low_anchor_span_hz;
constexpr float acid_square_high_span_reciprocal_hz = 1.0f / acid_square_high_anchor_span_hz;
constexpr float acid_square_low_threshold = -0.4f;
constexpr float acid_square_high_threshold = 0.5f;
constexpr float acid_square_low_reciprocal_transition_width = 1.25f;
constexpr float acid_square_mid_reciprocal_transition_width = 12.5f;
constexpr float acid_square_high_reciprocal_transition_width = 25.0f;
constexpr float acid_square_step_slope = 2.0f;
constexpr float acid_square_step_curve = 3.0f;
constexpr float acid_square_transition_center = 0.5f;
constexpr float hz_per_phase_increment =
    audio_native_rate_hz * oscillator_phase_to_cycles;

/* Every anchor-interpolated shape saturates at both ramp ends, so the shaped ramp's reset step equals
 * the ramp's: (1 - |threshold|) * reciprocal width >= 1/2 at the widest, most offset shape. */
static_assert((oscillator_bipolar_positive + acid_square_low_threshold) * acid_square_low_reciprocal_transition_width >=
              acid_square_transition_center &&
              (oscillator_bipolar_positive - acid_square_high_threshold) * acid_square_mid_reciprocal_transition_width >=
              acid_square_transition_center, "Acid square saturates at the ramp reset");

struct AcidSawSquareShape {
    float threshold;
    float reciprocal_transition_width;
};

inline float acid_square_unit_interval(float value) {
    if (value < 0) return 0;
    if (value > oscillator_bipolar_positive) return oscillator_bipolar_positive;
    return value;
}

inline float acid_square_smooth_step(float value) {
    const float unit = acid_square_unit_interval(value);
    return unit * unit * (acid_square_step_curve - acid_square_step_slope * unit);
}

inline AcidSawSquareShape acid_saw_square_shape(float frequency_hz) {
    if (frequency_hz <= acid_square_mid_anchor_hz) {
        const float position = acid_square_smooth_step(
            (frequency_hz - acid_square_low_anchor_hz) * acid_square_low_span_reciprocal_hz);
        return {
            acid_square_low_threshold * (oscillator_bipolar_positive - position),
            acid_square_low_reciprocal_transition_width +
                (acid_square_mid_reciprocal_transition_width -
                 acid_square_low_reciprocal_transition_width) * position
        };
    }

    const float position = acid_square_smooth_step(
        (frequency_hz - acid_square_mid_anchor_hz) * acid_square_high_span_reciprocal_hz);
    return {
        acid_square_high_threshold * position,
        acid_square_mid_reciprocal_transition_width +
            (acid_square_high_reciprocal_transition_width -
             acid_square_mid_reciprocal_transition_width) * position
    };
}

inline AcidSawSquareShape acid_saw_square_shape_for_increment(uint32_t phase_increment) {
    const float frequency_hz = static_cast<float>(phase_increment) *
        hz_per_phase_increment;
    return acid_saw_square_shape(frequency_hz);
}

inline float raw_acid_saw_derived_square(float saw, AcidSawSquareShape shape) {
    const float position = acid_square_transition_center +
        (saw - shape.threshold) * shape.reciprocal_transition_width;
    if (position <= 0) return oscillator_bipolar_negative + shape.threshold;
    if (position >= oscillator_bipolar_positive)
        return oscillator_bipolar_positive + shape.threshold;
    const float curved = position * position * (acid_square_step_curve -
        acid_square_step_slope * position);
    return oscillator_bipolar_span * curved + oscillator_bipolar_negative + shape.threshold;
}

/* The shaped ramp falls by the ramp's own reset step at every anchor-interpolated shape, so shaped minus
 * ramp is continuous at the reset; adding the band-limited saw `saw` of the same phase restores a
 * band-limited reset edge. */
inline float acid_band_limited_square(uint32_t phase, float saw, const AcidSawSquareShape& shape) {
    const float ramp = raw_bipolar_saw(static_cast<float>(phase) * oscillator_phase_to_cycles);
    return raw_acid_saw_derived_square(ramp, shape) - ramp + saw;
}
}

#endif
