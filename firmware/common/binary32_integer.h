/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BINARY32_INTEGER_H
#define SLATE_BINARY32_INTEGER_H
#include <cstdint>
#include <limits>
#include "integer_division.h"
#if defined(_MSC_VER) && !defined(__clang__)
#include <cstring>
#include <intrin.h>
#endif

namespace slate {
/* Callers provide nonzero words. */
inline uint32_t count_leading_zeros(uint32_t word) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long highest;
    _BitScanReverse(&highest, word);
    return std::numeric_limits<uint32_t>::digits - 1 - highest;
#else
    return static_cast<uint32_t>(__builtin_clz(word));
#endif
}

inline uint32_t count_leading_zeros(uint64_t word) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long highest;
    _BitScanReverse64(&highest, word);
    return std::numeric_limits<uint64_t>::digits - 1 - highest;
#else
    return static_cast<uint32_t>(__builtin_clzll(word));
#endif
}

constexpr uint8_t binary32_fraction_bits = 23;
constexpr uint32_t binary32_fraction_mask = (UINT32_C(1) << binary32_fraction_bits) - 1;
constexpr uint32_t binary32_exponent_mask = 0xff;
constexpr int32_t binary32_exponent_bias = 127;
constexpr uint8_t integer_product_bits = std::numeric_limits<uint64_t>::digits;
constexpr uint32_t binary32_exact_integer_limit = UINT32_C(1) << (binary32_fraction_bits + 1);
struct Binary32Magnitude { uint32_t significand; int32_t exponent; };

inline uint32_t binary32_word(float value) {
    uint32_t bits;
#if defined(_MSC_VER) && !defined(__clang__)
    std::memcpy(&bits, &value, sizeof(bits));
#else
    __builtin_memcpy(&bits, &value, sizeof(bits));
#endif
    return bits;
}

inline float binary32_from_word(uint32_t bits) {
    float value;
#if defined(_MSC_VER) && !defined(__clang__)
    std::memcpy(&value, &bits, sizeof(value));
#else
    __builtin_memcpy(&value, &bits, sizeof(value));
#endif
    return value;
}

inline Binary32Magnitude binary32_magnitude(float value) {
    const uint32_t bits = binary32_word(value);
    const uint32_t exponent = (bits >> binary32_fraction_bits) & binary32_exponent_mask;
    return {(bits & binary32_fraction_mask) |
        (exponent == 0 ? 0 : UINT32_C(1) << binary32_fraction_bits),
        static_cast<int32_t>(exponent == 0 ? 1 : exponent) -
            binary32_exponent_bias - binary32_fraction_bits};
}

/* Exact ceil of a nonnegative finite binary32 product, saturated to uint32.
 * No binary32 multiplication may round an interval boundary first. */
inline uint32_t ceil_binary32_product(float a, float b) {
    const auto x = binary32_magnitude(a);
    const auto y = binary32_magnitude(b);
    const uint64_t product = static_cast<uint64_t>(x.significand) * y.significand;
    if (product == 0) return 0;
    const int32_t exponent = x.exponent + y.exponent;
    constexpr uint32_t maximum = UINT32_MAX;
    if (exponent >= 0) {
        if (exponent >= std::numeric_limits<uint32_t>::digits || product > (maximum >> exponent))
            return maximum;
        return static_cast<uint32_t>(product << exponent);
    }
    const uint32_t shift = static_cast<uint32_t>(-exponent);
    if (shift >= integer_product_bits) return 1;
    const uint64_t whole = product >> shift;
    if (whole >= maximum) return maximum;
    return static_cast<uint32_t>(whole + ((product & ((UINT64_C(1) << shift) - 1)) != 0));
}

/* Round the exact binary32 product plus an integral offset, with half ties
 * away from zero. Callers bound the product magnitude below 2^26 and the
 * integral result within int32; the product exponent is therefore negative. */
inline float round_binary32_product(float a, float b, int32_t offset = 0) {
    const auto x = binary32_magnitude(a);
    const auto y = binary32_magnitude(b);
    const uint64_t product = static_cast<uint64_t>(x.significand) * y.significand;
    const int32_t exponent = x.exponent + y.exponent;
    if (product == 0) return static_cast<float>(offset);
    const uint32_t shift = static_cast<uint32_t>(-exponent);
    if (shift >= integer_product_bits) return static_cast<float>(offset);
    const int32_t sign = (a < 0) != (b < 0) ? -1 : 1;
    int64_t whole = static_cast<int64_t>(product >> shift) * sign + offset;
    const uint64_t fraction = product & ((UINT64_C(1) << shift) - 1);
    const uint64_t half = UINT64_C(1) << (shift - 1);
    if (fraction > half || (fraction == half &&
        ((sign > 0 && whole >= 0) || (sign < 0 && whole <= 0)))) whole += sign;
    return static_cast<float>(static_cast<int32_t>(whole));
}

inline float round_binary32_decimal(float value, float scale) {
    if (value >= binary32_exact_integer_limit / scale ||
        value <= -static_cast<float>(binary32_exact_integer_limit) / scale) return value;
    return round_binary32_product(value, scale) / scale;
}

struct Binary32Term { uint64_t significand; int32_t exponent; };

/* Nonzero terms keep bit 63 set; shifting the significand lowers its exponent
 * by the same amount and preserves the exact binary value. */
inline Binary32Term binary32_normalized_term(uint64_t significand, int32_t exponent) {
    if (significand == 0) return {};
    const auto shift = static_cast<uint8_t>(count_leading_zeros(significand));
    return {significand << shift, exponent - shift};
}

inline int32_t binary32_term_compare(const Binary32Term& a, const Binary32Term& b) {
    if (a.significand == 0 || b.significand == 0)
        return a.significand == b.significand ? 0 : (a.significand ? 1 : -1);
    if (a.exponent != b.exponent) return a.exponent > b.exponent ? 1 : -1;
    return a.significand == b.significand ? 0 : (a.significand > b.significand ? 1 : -1);
}

/* Return sign(a+b-c) for nonnegative exact terms, with a>=b. If c<=a the
 * result is nonnegative; if c>2a it is negative. Otherwise compare b to c-a.
 * For a<c<=2a, normalized exponents differ by at most one, so c-a fits one
 * 64-bit significand at a's exponent. */
inline int32_t binary32_two_term_minus_one_sign(const Binary32Term& first,
        const Binary32Term& second, const Binary32Term& c) {
    Binary32Term a = first;
    Binary32Term b = second;
    if (binary32_term_compare(a, b) < 0) {
        const Binary32Term temporary = a;
        a = b;
        b = temporary;
    }
    const int32_t c_vs_a = binary32_term_compare(c, a);
    if (c_vs_a < 0) return 1;
    if (c_vs_a == 0) return b.significand == 0 ? 0 : 1;
    const Binary32Term twice_a{a.significand, a.exponent + 1};
    if (binary32_term_compare(c, twice_a) > 0) return -1;
    uint64_t delta_significand;
    if (c.exponent == a.exponent) {
        delta_significand = c.significand - a.significand;
    } else {
        delta_significand = c.significand - (a.significand - c.significand);
    }
    const Binary32Term delta = binary32_normalized_term(delta_significand, a.exponent);
    return binary32_term_compare(b, delta);
}

inline int32_t binary32_sign(float value) {
    const uint32_t bits = binary32_word(value);
    return (bits >> (std::numeric_limits<uint32_t>::digits - 1)) == 0 ? 1 : -1;
}

inline int32_t binary32_grid_sum_sign(float value, float index, float step, float minimum) {
    const Binary32Magnitude index_parts = binary32_magnitude(index);
    const Binary32Magnitude step_parts = binary32_magnitude(step);
    const Binary32Magnitude minimum_parts = binary32_magnitude(minimum);
    const Binary32Magnitude value_parts = binary32_magnitude(value);
    const Binary32Term minimum_term = binary32_normalized_term(
        minimum_parts.significand, minimum_parts.exponent);
    const Binary32Term product_term = binary32_normalized_term(
        static_cast<uint64_t>(index_parts.significand) * step_parts.significand,
        index_parts.exponent + step_parts.exponent);
    const Binary32Term value_term = binary32_normalized_term(
        value_parts.significand, value_parts.exponent);
    const int32_t minimum_sign = binary32_sign(minimum);
    const int32_t product_sign = binary32_sign(index) * binary32_sign(step);
    const int32_t negative_value_sign = -binary32_sign(value);
    if (minimum_parts.significand == 0 && product_term.significand == 0 &&
            value_parts.significand == 0) return 0;
    if (minimum_sign == product_sign && product_sign == negative_value_sign)
        return minimum_sign;
    if (minimum_sign == product_sign)
        return minimum_sign * binary32_two_term_minus_one_sign(
            minimum_term, product_term, value_term);
    if (minimum_sign == negative_value_sign)
        return minimum_sign * binary32_two_term_minus_one_sign(
            minimum_term, value_term, product_term);
    return product_sign * binary32_two_term_minus_one_sign(
        product_term, value_term, minimum_term);
}

/* The schema bounds half-indices to [0.5, 2^23]; every term keeps its own
 * binary exponent, so subnormals and products below the binary32 range remain exact. */
inline bool at_or_above_binary32_grid(float value, float index, float step, float minimum) {
    return binary32_grid_sum_sign(value, index, step, minimum) <= 0;
}
}
#endif
