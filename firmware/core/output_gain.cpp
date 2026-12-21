/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "output_gain.h"

#include <cmath>

namespace slate {
bool PreparedGain::matches(float value) const {
    return decibels == value && std::isfinite(amplitude) && amplitude > 0;
}

bool prepare_output_gain(uint32_t parameter, float decibels, PreparedGain& output) {
    if (parameter != SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL &&
        parameter != SLATE_PARAMETER_OUTPUT_MASTER_GAIN) return false;
    if (!slate_parameter_validate(parameter, {decibels})) return false;
    if (output.matches(decibels)) return true;
    float amplitude = 0;
    if (!slate_parameter_to_physical(parameter, decibels, &amplitude) ||
        !std::isfinite(amplitude) || amplitude <= 0) return false;
    output = {decibels, amplitude};
    return true;
}

void MasterOutputGain::initialize() {
    target_ = {SLATE_PARAMETER_OUTPUT_MASTER_GAIN_DEFAULT_STARTUP, 1};
    ramp_ = {target_.amplitude, target_.amplitude};
}
}
