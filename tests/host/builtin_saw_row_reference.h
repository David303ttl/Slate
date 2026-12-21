/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BUILTIN_SAW_ROW_REFERENCE_H
#define SLATE_BUILTIN_SAW_ROW_REFERENCE_H
#include <cstdint>
#include "builtin_saw_rows.h"

/* Independent binary64 readers of the generated built-in saw rows. */
namespace builtin_saw_row_reference {
constexpr double phase_period = 4294967296.0;
constexpr double tolerance_codes = 2;
constexpr double tolerance = tolerance_codes / slate::builtin_saw_unit_codes;
constexpr uint32_t half_cycle_word = UINT32_C(0x80000000);
constexpr uint32_t quarter_cycle_word = UINT32_C(0x40000000);

/* Linear interpolation of one row at a phase word, in unit waveform levels. */
inline double saw(uint32_t phase_word, uint8_t row = 0) {
    const uint32_t samples = slate::builtin_saw_row_samples[row];
    const uint32_t* packed = slate::builtin_saw_packed + slate::builtin_saw_row_pcm_offset[row];
    const double position = static_cast<double>(phase_word) / phase_period * samples;
    const auto index = static_cast<uint32_t>(position);
    const double first = static_cast<int16_t>(packed[index]);
    const double next = static_cast<int16_t>(packed[(index + 1) % samples]);
    return (first + (next - first) * (position - index)) / slate::builtin_saw_unit_codes;
}

/* Positive-first pulse saw(p - d) - saw(p) + 2d - 1 of the duty word `duty`. */
inline double pulse(uint32_t phase_word, uint32_t duty, uint8_t row = 0) {
    return saw(phase_word - duty, row) - saw(phase_word, row) + 2.0 * duty / phase_period - 1.0;
}

inline double bounded(double value) { return value > 1 ? 1 : (value < -1 ? -1 : value); }
}
#endif
