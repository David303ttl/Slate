/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_OSCILLATOR_WAVEFORMS_H
#define SLATE_OSCILLATOR_WAVEFORMS_H

#include <cstdint>
#include "oscillator_phase.h"

namespace slate {
constexpr float oscillator_bipolar_span = 2.0f;
constexpr float oscillator_bipolar_positive = 1.0f;
constexpr float oscillator_bipolar_negative = -1.0f;
constexpr uint32_t oscillator_half_cycle_phase_word =
    UINT32_C(1) << (oscillator_phase_word_bits - 1);

inline float raw_bipolar_saw(float phase_cycles) {
    return oscillator_bipolar_span * phase_cycles + oscillator_bipolar_negative;
}

inline float oscillator_bipolar_word(uint32_t word) {
    return static_cast<float>(static_cast<int32_t>(word ^ oscillator_half_cycle_phase_word));
}

constexpr float oscillator_unit_saw_scale = oscillator_bipolar_span * oscillator_phase_to_cycles;

inline float oscillator_saw_word(uint32_t word) {
    return oscillator_bipolar_word(word) * oscillator_unit_saw_scale;
}

constexpr uint32_t oscillator_quarter_cycle_phase_word = oscillator_half_cycle_phase_word >> 1;
/* Minimax odd polynomial of sin(2*pi*x) through x^7; |error| < 2e-6 on the folded quarter cycle. */
constexpr float oscillator_sine_c1 = 6.283179408f;
constexpr float oscillator_sine_c3 = -41.338942592f;
constexpr float oscillator_sine_c5 = 81.395366912f;
constexpr float oscillator_sine_c7 = -71.474806784f;

inline float oscillator_folded_quarter_word(uint32_t word) {
    const uint32_t outer = (word + oscillator_quarter_cycle_phase_word) & oscillator_half_cycle_phase_word;
    const uint32_t folded = outer != 0 ? oscillator_half_cycle_phase_word - word : word;
    return static_cast<float>(static_cast<int32_t>(folded)) * oscillator_phase_to_cycles;
}

constexpr float oscillator_triangle_slope = 4.0f;

inline float oscillator_triangle_word(uint32_t word) {
    return oscillator_triangle_slope * oscillator_folded_quarter_word(word);
}

inline float oscillator_sine_word(uint32_t word) {
    const float x = oscillator_folded_quarter_word(word);
    const float square = x * x;
    return x * (oscillator_sine_c1 + square * (oscillator_sine_c3 + square * (oscillator_sine_c5 +
        square * oscillator_sine_c7)));
}
}
#endif
