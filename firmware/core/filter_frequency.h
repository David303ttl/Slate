/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FILTER_FREQUENCY_H
#define SLATE_FILTER_FREQUENCY_H
#include "audio_cadence.h"
#include "parameters.h"

namespace slate {
constexpr float filter_pi = 3.1415926535897932384626433832795f;
constexpr float filter_cutoff_rate_fraction = 0.45f;
constexpr float filter_native_ceiling_hz = filter_cutoff_rate_fraction * audio_native_rate_hz;
constexpr float filter_qualified_ceiling_hz = SLATE_PARAMETER_FILTER_CEILING_HZ;
static_assert(filter_qualified_ceiling_hz < filter_native_ceiling_hz, "qualified cutoff must fit native rate");
/* Padé [5/4] for tan; callers prepare validated native-rate frequencies. */
constexpr float filter_bilinear_g(float cutoff_hz) {
    constexpr float radians_per_hertz = filter_pi / audio_native_rate_hz;
    constexpr float tangent_scale = 945.0f;
    constexpr float numerator_quadratic = 105.0f;
    constexpr float denominator_quadratic = 420.0f;
    constexpr float denominator_quartic = 15.0f;
    const float angle = cutoff_hz * radians_per_hertz;
    const float squared = angle * angle;
    return angle * (tangent_scale + squared * (squared - numerator_quadratic)) /
        (tangent_scale + squared * (squared * denominator_quartic - denominator_quadratic));
}
}
#endif
