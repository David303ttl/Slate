/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_STATE_VARIABLE_FILTER_H
#define SLATE_STATE_VARIABLE_FILTER_H
#include <cstdint>
#include <limits>
#include "filter_frequency.h"

namespace slate {
constexpr float filter_butterworth_damping = 1.41421356237f;
constexpr float filter_roundoff_margin = 2.0f;
constexpr float filter_source_input_limit = 2.0f;
/* Fixed Butterworth damping admits P with diagonal 1 and off-diagonal k/2.
 * The Cayley map contracts exactly in P; sqrt(lambda_min(P)) > 1/2. */
constexpr float utility_storage_radius_per_input = filter_roundoff_margin * 2 *
    (filter_bilinear_g(filter_qualified_ceiling_hz) + 1) / filter_butterworth_damping;
constexpr float utility_component_from_storage_bound = 2.0f;
constexpr float utility_highpass_storage_output_gain = 3.0f / 2;
constexpr float utility_highpass_state_limit = utility_component_from_storage_bound *
    utility_storage_radius_per_input * filter_source_input_limit;
constexpr float utility_highpass_output_limit = filter_source_input_limit +
    utility_highpass_storage_output_gain * utility_storage_radius_per_input * filter_source_input_limit;
constexpr float utility_lowpass_state_limit = utility_component_from_storage_bound *
    utility_storage_radius_per_input * utility_highpass_output_limit;

struct FilterCoefficients {
    float a1, a2, a3, damping;
    float g = 0;
};
inline FilterCoefficients prepare_filter(float g, float damping) {
    const float a1 = 1 / (1 + g * (g + damping));
    const float a2 = g * a1;
    return {a1, a2, g * a2, damping, g};
}

inline uint32_t filter_bits(float value) {
    static_assert(sizeof(float) == sizeof(uint32_t) && std::numeric_limits<float>::is_iec559,
                  "filter bounds require binary32");
    uint32_t value_bits;
    __builtin_memcpy(&value_bits, &value, sizeof(value_bits));
    return value_bits;
}

inline bool filter_within_limit(float value, float limit) {
    // Drop the sign bit. NaN and infinity sort above any finite bound.
    return (filter_bits(value) << 1) <= (filter_bits(limit) << 1);
}

// The storage norm is less than twice the largest component. A quarter of the
// rejection limit places the entry state inside the bounded-input invariant.
constexpr float filter_bounded_input_entry_fraction = 0.25f;

template<class Process>
[[gnu::always_inline]] inline uint16_t render_bounded_filter_prefix(const float* input, float* output, uint16_t frames,
                                                                   float input_limit, Process process) {
    uint16_t frame = 0;
    for (; frame < frames; ++frame) {
        const float sample = input[frame];
        if (!filter_within_limit(sample, input_limit)) break;
        output[frame] = process(sample);
    }
    return frame;
}

struct FilterHistory {
    float band = 0;
    float low = 0;
    bool within_bounds(float limit) const {
        return filter_within_limit(band, limit) && filter_within_limit(low, limit);
    }
    template<bool highpass = false, bool ramping = false, bool bandpass = false>
    float advance(float input, const FilterCoefficients& c) {
        const float drive = input - low;
        const float band_output = c.a1 * band + c.a2 * drive;
        const float low_output = ramping ? low + c.a2 * band + c.a3 * drive : low + c.g * band_output;
        band = band_output + (band_output - band);
        low = low_output + (low_output - low);
        if constexpr (bandpass) return c.damping * band_output;
        if constexpr (highpass) return drive - (c.g + c.damping) * band_output;
        return low_output;
    }
};
}
#endif
