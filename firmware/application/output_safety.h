/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_OUTPUT_SAFETY_H
#define SLATE_OUTPUT_SAFETY_H

#include <cfloat>
#include <cmath>
#include <cstdint>
#include "audio_output.h"
#include "saturating_counter.h"

namespace slate {
constexpr float output_normalized_minimum = -1.0f;
constexpr float output_normalized_maximum = 1.0f;
constexpr float output_normalized_silence = 0.0f;
constexpr uint32_t output_negative_code_span = SLATE_AUDIO_SILENCE;
constexpr uint32_t output_positive_code_span = SLATE_AUDIO_CODE_MAX - SLATE_AUDIO_SILENCE;
constexpr float output_rounding_offset = 0.5f;
constexpr uint32_t output_safety_counter_count = 3;
constexpr uint32_t output_stereo_channel_count = 2;

struct OutputSafetyCounters {
    uint32_t clipped_samples;
    uint32_t non_finite_samples;
    uint32_t conversion_saturations;
};
static_assert(sizeof(OutputSafetyCounters) ==
              output_safety_counter_count * sizeof(uint32_t),
              "output safety counters must remain a compact resource record");

class OutputSafety {
public:
    void initialize() { counters_ = {}; }
    uint32_t convert(float sample) { return convert_sample(sample, 1); }
    uint32_t convert_mono(float sample) { return convert_sample(sample, output_stereo_channel_count); }
    OutputSafetyCounters counters() const { return counters_; }

private:
    friend struct OutputSafetyTestAccess;
    uint32_t convert_sample(float sample, uint32_t channels) {
        float amplitude = std::fabs(sample);
        if (!(amplitude <= output_normalized_maximum)) {
            if (!(amplitude <= FLT_MAX)) {
                counters_.non_finite_samples = slate_saturating_add(counters_.non_finite_samples, channels);
                return SLATE_AUDIO_SILENCE;
            }
            amplitude = output_normalized_maximum;
            counters_.clipped_samples = slate_saturating_add(counters_.clipped_samples, channels);
        }
        const bool positive = !std::signbit(sample);
        const uint32_t span = positive ? output_positive_code_span : output_negative_code_span;
        const uint32_t magnitude = guard_conversion(static_cast<uint32_t>(
            amplitude * static_cast<float>(span) + output_rounding_offset), span, channels);
        return positive ? SLATE_AUDIO_SILENCE + magnitude : SLATE_AUDIO_SILENCE - magnitude;
    }
    uint32_t guard_conversion(uint32_t magnitude, uint32_t span, uint32_t channels = 1) {
        if (magnitude <= span) return magnitude;
        counters_.conversion_saturations = slate_saturating_add(counters_.conversion_saturations, channels);
        return span;
    }
    OutputSafetyCounters counters_;
};
}
#endif
