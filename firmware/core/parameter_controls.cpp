/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "parameter_controls.h"

bool slate::PreparedControls::compatible_with(EngineId engine) const {
    const auto* layout = generated_parameter_layout_for_engine(engine);
    return generation != 0 && values != nullptr && layout != nullptr &&
        value_count == layout->count && modulation != nullptr &&
        modulation->compatible_with(engine, layout);
}

namespace slate {
bool control_composition(const PreparedControls& controls, uint32_t id, float& value) {
    const auto* authored = control_parameter(controls, id);
    return authored != nullptr && slate_parameter_validate(id, *authored) &&
        slate_parameter_to_composition(id, authored->continuous, &value);
}
}
