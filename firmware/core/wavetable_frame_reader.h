/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_FRAME_READER_H
#define SLATE_WAVETABLE_FRAME_READER_H

#include <cstdint>
#include "byte_order.h"
#include "oscillator_phase.h"
#include "signed_multiply.h"
#include "wavetable_format.h"

namespace slate {
constexpr int32_t pcm16_sign_bit = -INT16_MIN;
constexpr int32_t pcm_interpolation_scale = pcm16_sign_bit / 2;
constexpr uint8_t pcm_fraction_bits = oscillator_phase_word_bits - 1;
constexpr uint32_t pcm_fraction_scale = UINT32_C(1) << pcm_fraction_bits;
constexpr int32_t pcm_high_word_scale = 1 << (oscillator_phase_word_bits - pcm_fraction_bits);
static_assert(static_cast<int64_t>(INT16_MAX - INT16_MIN) * pcm_interpolation_scale *
              pcm_high_word_scale <= INT32_MAX);

struct WavetableCycleTaps { uint32_t index; uint32_t next; int32_t fraction; };

[[gnu::always_inline]] inline WavetableCycleTaps wavetable_phase_taps(
    uint32_t phase, uint8_t shift, uint8_t fraction_shift, uint32_t cycle_mask) {
    const uint32_t index = phase >> shift;
    return {index, (index + 1) & cycle_mask, static_cast<int32_t>((phase << fraction_shift) >> 1)};
}

[[gnu::always_inline]] inline int32_t wavetable_pcm_code(const uint8_t* pcm, uint32_t index) {
    const auto* sample = pcm + index * wavetable_format::pcm_sample_bytes;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    int16_t code;
    __builtin_memcpy(&code, sample, sizeof(code));
    return code;
#else
    const uint16_t code = le16(sample);
    return (code ^ pcm16_sign_bit) - pcm16_sign_bit;
#endif
}

// The Q14 PCM range permits doubling a difference for a signed high-word multiply.
[[gnu::always_inline]] inline int32_t wavetable_interpolate(int32_t first, int32_t difference,
                                                            int32_t fraction) {
    return slate_multiply_high_accumulate(difference * pcm_high_word_scale, fraction, first);
}

[[gnu::always_inline]] inline int32_t wavetable_cycle_sample(const uint8_t* pcm, uint32_t index,
                                                             uint32_t next, int32_t fraction) {
    const int32_t first = wavetable_pcm_code(pcm, index);
    const int32_t difference = wavetable_pcm_code(pcm, next) - first;
    return wavetable_interpolate(first * pcm_interpolation_scale,
                                 difference * pcm_interpolation_scale, fraction);
}
}

#endif
