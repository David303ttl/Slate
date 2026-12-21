/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_SIGNED_MULTIPLY_H
#define SLATE_PLATFORM_SIGNED_MULTIPLY_H

#include <limits.h>
#include <stdint.h>

static inline __attribute__((always_inline)) int32_t slate_multiply_high_accumulate(
    int32_t left, int32_t right, int32_t accumulator) {
#if defined(__ARM_FEATURE_DSP)
    int32_t result;
    __asm__("smmla %0, %1, %2, %3" : "=r"(result) : "r"(left), "r"(right), "r"(accumulator));
    return result;
#else
    const uint32_t high = (uint32_t)(((int64_t)left * right) >> (sizeof(int32_t) * CHAR_BIT));
    return (int32_t)((uint32_t)accumulator + high);
#endif
}

#endif
