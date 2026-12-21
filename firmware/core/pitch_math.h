/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PITCH_MATH_H
#define SLATE_PITCH_MATH_H

#include <cmath>
#include <cstdint>
#include "octave_ratio.h"
#include "pitch_types.h"

namespace slate {
constexpr float safe_oscillator_frequency_fraction = 0.45f;
constexpr float pitch_settle_tolerance_semitones = 0.001f;
constexpr uint32_t slide_settle_intervals = 5;
constexpr float pitch_bend_range_semitones = 2.0f;
constexpr float slide_t95_residual = 0.05f;
inline float slide_response_for_frames(uint32_t frames) {
    if (frames == 0) return 0;
    const float decay = -octave_count(slide_t95_residual) * (1 / octaves_per_natural_log) /
        static_cast<float>(frames);
    return -exponential_delta(-decay);
}
struct ExponentialSlide {
    float residual;
    float response;
    uint32_t remaining;

    void reset() { residual = 0; remaining = 0; }
    bool active() const { return remaining != 0; }
    bool start(float initial_residual, uint32_t frames, float slide_response, float unit_to_semitones = 1) {
        residual = initial_residual;
        if (frames == 0 || std::fabs(residual * unit_to_semitones) <= pitch_settle_tolerance_semitones) {
            reset();
            return false;
        }
        const uint32_t maximum_frames = UINT32_MAX / slide_settle_intervals;
        response = slide_response;
        remaining = frames > maximum_frames ? UINT32_MAX : frames * slide_settle_intervals;
        return true;
    }
    bool step(float& delta, float unit_to_semitones = 1) {
        delta = residual * response;
        residual -= delta;
        if (--remaining == 0 || std::fabs(residual * unit_to_semitones) <= pitch_settle_tolerance_semitones) {
            reset();
            return true;
        }
        return false;
    }
    void advance(uint16_t frames, float unit_to_semitones = 1) {
        float delta;
        for (; frames && remaining; --frames) step(delta, unit_to_semitones);
    }
};
inline float pitch_ratio_for_semitones(float semitones) {
    return semitones == 0 ? 1 : octave_ratio(semitones / static_cast<float>(midi_keys_per_octave));
}
}
#endif
