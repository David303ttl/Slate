/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_NOISE_GENERATOR_H
#define SLATE_NOISE_GENERATOR_H

#include <cstdint>

namespace slate {
constexpr uint8_t noise_left_shift_first = 13;
constexpr uint8_t noise_right_shift = 17;
constexpr uint8_t noise_left_shift_last = 5;
/* Zero is the xorshift fixed point; a zero seed maps to this nonzero state. */
constexpr uint32_t noise_fallback_seed = 1;

constexpr uint32_t noise_seed(uint32_t seed) { return seed != 0 ? seed : noise_fallback_seed; }

[[gnu::always_inline]] inline uint32_t noise_advance(uint32_t word) {
    word ^= word << noise_left_shift_first;
    word ^= word >> noise_right_shift;
    word ^= word << noise_left_shift_last;
    return word;
}
}
#endif
