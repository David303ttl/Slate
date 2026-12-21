/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FLOAT32_TEST_SUPPORT_H
#define SLATE_FLOAT32_TEST_SUPPORT_H
#include <cmath>
#include <limits>
#include <xmmintrin.h>
namespace float32_test {
constexpr unsigned host_rounding_mode_mask = 0x6000u;
constexpr unsigned host_flush_denormals_mask = 0x8040u;
inline void target_float_mode() {
    // Qualified Windows x86-64: nearest/even, denormals-are-zero, flush-to-zero.
    _mm_setcsr((_mm_getcsr() & ~host_rounding_mode_mask) | host_flush_denormals_mask);
}
inline float rounded(float value) {
    volatile float binary32 = value;
    return std::fabs(binary32) < std::numeric_limits<float>::min() ? std::copysign(0.0f, binary32) : binary32;
}
inline float add(float a, float b) { return rounded(rounded(a) + rounded(b)); }
inline float subtract(float a, float b) { return rounded(rounded(a) - rounded(b)); }
inline float multiply(float a, float b) { return rounded(rounded(a) * rounded(b)); }
inline float divide(float a, float b) { return rounded(rounded(a) / rounded(b)); }
}
#endif
