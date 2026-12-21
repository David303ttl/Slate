/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_OSCILLATOR_PHASE_H
#define SLATE_OSCILLATOR_PHASE_H

#include <cmath>
#include <cstdint>
#include <limits>
#include "audio_cadence.h"
#include "binary32_integer.h"
#include "pitch_math.h"

namespace slate {
constexpr uint8_t oscillator_phase_word_bits = std::numeric_limits<uint32_t>::digits;
constexpr uint64_t oscillator_phase_period = UINT64_C(1) << oscillator_phase_word_bits;
constexpr float oscillator_phase_to_cycles = 1.0f / static_cast<float>(oscillator_phase_period);
constexpr float oscillator_phase_multiplier_unity = 1.0f;
constexpr int32_t oscillator_phase_scaling_bits =
    binary32_fraction_bits + oscillator_phase_word_bits;
constexpr uint32_t oscillator_maximum_frequency_percent = 45;
constexpr uint32_t oscillator_percent_scale = 100;
/* Magnitude bound of a signed through-zero increment, below the native-rate Nyquist limit. */
constexpr uint32_t oscillator_maximum_signed_increment = static_cast<uint32_t>(
    oscillator_phase_period * oscillator_maximum_frequency_percent / oscillator_percent_scale);

constexpr float oscillator_maximum_signed_step = static_cast<float>(oscillator_maximum_signed_increment);
inline uint32_t oscillator_limited_increment(float increment) {
    return static_cast<uint32_t>(increment > oscillator_maximum_signed_step ? oscillator_maximum_signed_step : increment);
}

inline uint32_t oscillator_signed_increment(float increment) {
    constexpr float maximum = oscillator_maximum_signed_step;
    const float bounded = std::fabs(increment) > maximum ? std::copysign(maximum, increment) : increment;
    return static_cast<uint32_t>(static_cast<int32_t>(bounded));
}

/* The register is an exact power of two. Its binary32 significand is omitted
 * from the product and accounted for by oscillator_phase_scaling_bits. */
inline uint32_t oscillator_phase_increment(float frequency_hz, float bend_multiplier,
                                           float register_multiplier,
                                           uint32_t maximum_increment) {
    if (!(frequency_hz > 0 && std::isfinite(frequency_hz) &&
          bend_multiplier > 0 && std::isfinite(bend_multiplier) &&
          register_multiplier > 0 && std::isfinite(register_multiplier)) ||
        maximum_increment == 0) return 0;

    const auto frequency = binary32_magnitude(frequency_hz);
    const auto bend = binary32_magnitude(bend_multiplier);
    const auto reg = binary32_magnitude(register_multiplier);
    if (reg.significand != (UINT32_C(1) << binary32_fraction_bits)) return 0;

    uint64_t numerator = static_cast<uint64_t>(frequency.significand) *
        bend.significand * SLATE_AUDIO_FRAME_CYCLES;
    const int32_t exponent = frequency.exponent + bend.exponent + reg.exponent +
        oscillator_phase_scaling_bits;
    if (exponent >= 0) {
        if (exponent >= integer_product_bits ||
            numerator > (std::numeric_limits<uint64_t>::max() >> exponent))
            return maximum_increment;
        numerator <<= exponent;
    } else {
        const uint32_t shift = static_cast<uint32_t>(-exponent);
        if (shift >= integer_product_bits) return 0;
        numerator >>= shift;
    }

    const uint64_t maximum_numerator = static_cast<uint64_t>(maximum_increment) * SLATE_CORE_CLOCK_HZ;
    if (numerator >= maximum_numerator) return maximum_increment;
    return divide_u64_constant<SLATE_CORE_CLOCK_HZ>(numerator).whole;
}

inline uint32_t oscillator_phase_increment(const ResolvedPitch& pitch, float bend_multiplier,
                                           float register_multiplier,
                                           uint32_t maximum_increment) {
    return oscillator_phase_increment(pitch.reference_hz, bend_multiplier,
                                     register_multiplier, maximum_increment);
}

inline uint32_t oscillator_phase_increment(float frequency_hz, uint32_t maximum_increment) {
    return oscillator_phase_increment(frequency_hz, oscillator_phase_multiplier_unity,
                                     oscillator_phase_multiplier_unity, maximum_increment);
}
}
#endif
