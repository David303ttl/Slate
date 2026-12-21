/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FALLING_CURVE_H
#define SLATE_FALLING_CURVE_H

#include <cmath>
#include "octave_ratio.h"

namespace slate {
struct FallingCurve {
    float curvature, inverse_span, mean;

    static FallingCurve prepare(float k) {
        constexpr float linear_mean = 0.5f;
        if (k == 0) return {0, 0, linear_mean};
        const float span = exponential_delta(-k);
        constexpr float small_curve = 0.25f;
        constexpr float linear_term = 1.0f / 12;
        constexpr float cubic_term = 1.0f / 720;
        const float average = std::fabs(k) < small_curve ?
            linear_mean + k * (k * k * cubic_term - linear_term) :
            1 / k + (1 + span) / span;
        return {k, 1 / span, average};
    }

    float weight(float x) const {
        return curvature == 0 ? 1 - x : 1 - exponential_delta(-curvature * x) * inverse_span;
    }
};
}
#endif
