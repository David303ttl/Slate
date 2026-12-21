/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_INTEGER_DIVISION_H
#define SLATE_INTEGER_DIVISION_H

#include "word_size.h"
#include <limits>

namespace slate {
template<class Whole>
struct IntegerDivision { Whole whole; uint32_t remainder; };

// Exact reciprocal division with a single correction. Narrow callers bound their quotient.
template<uint32_t divisor, class Whole = uint32_t>
inline IntegerDivision<Whole> divide_u64_constant(uint64_t numerator) {
    static_assert(divisor > 1 && divisor < (UINT32_C(1) << (word_bits - 1)),
                  "constant divisor must be greater than one and below 2^31");
    static_assert(sizeof(Whole) == sizeof(uint32_t) || sizeof(Whole) == sizeof(uint64_t), "quotient width");
    constexpr uint64_t reciprocal = UINT64_MAX / divisor + 1;
    constexpr uint32_t reciprocal_low = static_cast<uint32_t>(reciprocal);
    constexpr uint32_t reciprocal_high = static_cast<uint32_t>(reciprocal >> word_bits);
    const uint32_t low = static_cast<uint32_t>(numerator);
    const uint32_t high = static_cast<uint32_t>(numerator >> word_bits);
    const uint64_t low_product = static_cast<uint64_t>(low) * reciprocal_low;
    const uint64_t middle = static_cast<uint64_t>(high) * reciprocal_low + (low_product >> word_bits);
    const uint64_t upper_middle = static_cast<uint64_t>(low) * reciprocal_high + static_cast<uint32_t>(middle);
    uint64_t quotient = static_cast<uint64_t>(high) * reciprocal_high +
        (middle >> word_bits) + (upper_middle >> word_bits);
    uint64_t product = quotient * divisor;
    // An estimate one above the exact quotient can wrap the product at the unsigned limit.
    const bool wrapped = sizeof(Whole) == sizeof(uint64_t) && product < quotient;
    if (product > numerator || wrapped) {
        --quotient;
        product -= divisor;
    }
    return {static_cast<Whole>(quotient), static_cast<uint32_t>(numerator - product)};
}

inline IntegerDivision<uint64_t> divide_u64_by_u32(uint64_t numerator, uint32_t divisor) {
    const auto low = static_cast<uint32_t>(numerator);
    const auto high = static_cast<uint32_t>(numerator >> word_bits);
    if (high == 0) {
        const uint32_t whole = low / divisor;
        return {whole, low - whole * divisor};
    }
    const uint32_t upper = high / divisor;
    uint64_t remainder = (uint64_t{high - upper * divisor} << word_bits) | low;
    uint64_t scaled_divisor = uint64_t{divisor} << (word_bits - 1);
    uint32_t lower = 0;
    for (uint32_t bit = UINT32_C(1) << (word_bits - 1); bit != 0; bit >>= 1) {
        if (remainder >= scaled_divisor) {
            remainder -= scaled_divisor;
            lower |= bit;
        }
        scaled_divisor >>= 1;
    }
    return {(uint64_t{upper} << word_bits) | lower, static_cast<uint32_t>(remainder)};
}
}
#endif
