/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_OCTAVE_RATIO_H
#define SLATE_OCTAVE_RATIO_H

#include <cstdint>
#include "binary32_integer.h"

namespace slate {
constexpr float octave_ratio_minimum_octaves = -126.0f;
constexpr float octave_ratio_maximum_octaves = 127.0f;
constexpr float octave_ratio_rounding = 0.5f;
/* Minimax 2^f - 1 = f * P(f) over |f| <= 0.5; relative error below 2 ulp. */
constexpr float octave_ratio_degree6 = 1.535336188319500e-4f;
constexpr float octave_ratio_degree5 = 1.339887440266574e-3f;
constexpr float octave_ratio_degree4 = 9.618437357674640e-3f;
constexpr float octave_ratio_degree3 = 5.550332471162809e-2f;
constexpr float octave_ratio_degree2 = 2.402264791363012e-1f;
constexpr float octave_ratio_degree1 = 6.931472028550421e-1f;

inline float octave_ratio_fraction_delta(float fraction) {
    float polynomial = octave_ratio_degree6 * fraction + octave_ratio_degree5;
    polynomial = polynomial * fraction + octave_ratio_degree4;
    polynomial = polynomial * fraction + octave_ratio_degree3;
    polynomial = polynomial * fraction + octave_ratio_degree2;
    polynomial = polynomial * fraction + octave_ratio_degree1;
    return polynomial * fraction;
}

inline float octave_ratio(float octaves) {
    if (octaves != octaves) return octaves;
    if (octaves < octave_ratio_minimum_octaves) octaves = octave_ratio_minimum_octaves;
    if (octaves > octave_ratio_maximum_octaves) octaves = octave_ratio_maximum_octaves;
    const int32_t whole = static_cast<int32_t>(
        octaves + (octaves >= 0 ? octave_ratio_rounding : -octave_ratio_rounding));
    const float fraction = octaves - static_cast<float>(whole);
    const uint32_t bits = static_cast<uint32_t>(whole + binary32_exponent_bias) << binary32_fraction_bits;
    const float scale = binary32_from_word(bits);
    return (1 + octave_ratio_fraction_delta(fraction)) * scale;
}

constexpr float octaves_per_natural_log = 1.4426950408889634f;
inline float exponential_delta(float exponent) {
    const float octaves = exponent * octaves_per_natural_log;
    return octaves >= -octave_ratio_rounding && octaves <= octave_ratio_rounding ?
        octave_ratio_fraction_delta(octaves) : octave_ratio(octaves) - 1;
}

constexpr float octave_count_sqrt_two = 1.41421356237309505f;
constexpr float octave_count_half = 0.5f;
constexpr float octaves_per_natural_log_doubled = 2 * octaves_per_natural_log;
/* atanh series 1/3, 1/5, 1/7 and 1/9 for |s| <= 3 - 2*sqrt(2); truncation below 1e-9. */
constexpr float octave_count_series3 = 1.0f / 3.0f;
constexpr float octave_count_series5 = 1.0f / 5.0f;
constexpr float octave_count_series7 = 1.0f / 7.0f;
constexpr float octave_count_series9 = 1.0f / 9.0f;

inline float octave_count(float ratio) {
    const auto magnitude = binary32_magnitude(ratio);
    const uint32_t shift = count_leading_zeros(magnitude.significand) -
        (std::numeric_limits<uint32_t>::digits - 1 - binary32_fraction_bits);
    const uint32_t significand = magnitude.significand << shift;
    int32_t exponent = magnitude.exponent - static_cast<int32_t>(shift) + binary32_fraction_bits;
    const uint32_t bits = (significand & binary32_fraction_mask) |
        (static_cast<uint32_t>(binary32_exponent_bias) << binary32_fraction_bits);
    float mantissa = binary32_from_word(bits);
    if (mantissa > octave_count_sqrt_two) {
        mantissa *= octave_count_half;
        ++exponent;
    }
    const float s = (mantissa - 1) / (mantissa + 1);
    const float square = s * s;
    const float series = ((octave_count_series9 * square + octave_count_series7) * square +
        octave_count_series5) * square + octave_count_series3;
    return static_cast<float>(exponent) + octaves_per_natural_log_doubled * s * (1 + square * series);
}
}
#endif
