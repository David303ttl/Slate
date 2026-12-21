/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ACID_CONTROLS_H
#define SLATE_ACID_CONTROLS_H

#include "acid_control_values.h"
#include "control_preparation.h"

namespace slate {
template<class Sound> auto& acid_prepared(Sound& sound) { return engine_controls<AcidSoundControls>(sound); }
bool prepare_acid_controls(const PreparedControls& input, const PreparedControls*, const ParameterDelta* delta,
                           PreparedSoundControls& output);
}
#endif
