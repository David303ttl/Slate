/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MODULATION_CONTROLLERS_H
#define SLATE_MODULATION_CONTROLLERS_H

#include <cmath>
#include <cstdint>
#include "parameters.h"

namespace slate {
/* Unipolar MIDI controller sources occupy the tail of the generated source catalog:
 * Mod Wheel, Channel Pressure, Breath, Expression, then the assigned CC slots. */
template<uint32_t... ids> constexpr bool consecutive_identities() {
    constexpr uint32_t ordered[] = {ids...};
    for (uint32_t index = 1; index < sizeof...(ids); ++index)
        if (ordered[index] != ordered[index - 1] + 1) return false;
    return true;
}

constexpr uint8_t modulation_controller_first_source = SLATE_MODULATION_SOURCE_MOD_WHEEL;
constexpr uint8_t modulation_controller_count =
    SLATE_MODULATION_SOURCE_COUNT - modulation_controller_first_source;
constexpr uint8_t modulation_assigned_cc_count =
    SLATE_MODULATION_SOURCE_COUNT - SLATE_MODULATION_SOURCE_ASSIGNED_CC_A;
static_assert(consecutive_identities<SLATE_MODULATION_SOURCE_MOD_WHEEL, SLATE_MODULATION_SOURCE_CHANNEL_PRESSURE,
                                     SLATE_MODULATION_SOURCE_BREATH, SLATE_MODULATION_SOURCE_EXPRESSION,
                                     SLATE_MODULATION_SOURCE_ASSIGNED_CC_A, SLATE_MODULATION_SOURCE_ASSIGNED_CC_B,
                                     SLATE_MODULATION_SOURCE_ASSIGNED_CC_C, SLATE_MODULATION_SOURCE_ASSIGNED_CC_D,
                                     SLATE_MODULATION_SOURCE_COUNT>(),
              "controller sources are contiguous at the end of the source catalog");
static_assert(consecutive_identities<SLATE_PARAMETER_MIDI_SOURCE_CC_A, SLATE_PARAMETER_MIDI_SOURCE_CC_B,
                                     SLATE_PARAMETER_MIDI_SOURCE_CC_C, SLATE_PARAMETER_MIDI_SOURCE_CC_D>(),
              "one assigned CC setting per assigned CC source");

constexpr uint8_t modulation_controller_index(uint8_t source) {
    return static_cast<uint8_t>(source - modulation_controller_first_source);
}
constexpr float modulation_controller_rest = 0.0f;
constexpr float modulation_controller_full = 1.0f;

struct ModulationControllers {
    float values[modulation_controller_count]{};
};

inline bool valid_modulation_controllers(const ModulationControllers& controllers) {
    for (const float value : controllers.values)
        if (!std::isfinite(value) || value < modulation_controller_rest ||
            value > modulation_controller_full) return false;
    return true;
}
}
#endif
