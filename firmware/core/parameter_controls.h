/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_CONTROL_PARAMETER_VIEW_H
#define SLATE_CONTROL_PARAMETER_VIEW_H
#include "engine_controls.h"
#include "modulation_program.h"

namespace slate {
/* Call after structural control-view validation. IDs refer to the shared
 * generated catalog, independently of each engine's dense layout order. */
inline const slate_parameter_value* control_parameter(const PreparedControls& controls, uint32_t id) {
    if (id >= SLATE_PARAMETER_COUNT) return nullptr;
    const auto* layout = controls.modulation->layout;
    const auto index = layout->local_indices[id];
    return index < layout->count ? &controls.values[index] : nullptr;
}
inline bool parameter_inactive(const PreparedControls& controls, uint32_t id, bool cc_only = false) {
    if (id >= SLATE_PARAMETER_COUNT) return false;
    const auto& descriptor = slate_parameters[id];
    for (uint8_t i = 0; i < descriptor.inactive_condition_count; ++i) {
        const auto& condition = slate_parameter_inactive_conditions[descriptor.inactive_condition_offset + i];
        if (cc_only && !condition.ignore_cc) continue;
        const auto* current = control_parameter(controls, condition.parameter);
        if (current == nullptr) continue;
        bool matched = false;
        if (condition.kind == SLATE_PARAMETER_CONDITION_ENUM_MASK) {
            const uint32_t bit = current->discrete >= 0 ? (uint32_t{1} << static_cast<uint32_t>(current->discrete)) : 0u;
            matched = (condition.choice_mask & bit) != 0;
        } else {
            matched = current->continuous == condition.value;
        }
        if (condition.invert ? !matched : matched) return true;
    }
    return false;
}
bool control_composition(const PreparedControls& controls, uint32_t id, float& value);
}
#endif
