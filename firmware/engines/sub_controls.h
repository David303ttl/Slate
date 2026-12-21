/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SUB_CONTROLS_H
#define SLATE_SUB_CONTROLS_H
#include "control_preparation.h"
#include "sub_control_values.h"
namespace slate {
template<class Sound> auto& sub_prepared(Sound& sound) { return engine_controls<SubSourceControls>(sound); }
inline void settle_sub_controls(PreparedSoundControls& sound) { sub_prepared(sound).settle_block(); }
bool prepare_sub_controls(const PreparedControls& input, const PreparedControls* cached,
                          const ParameterDelta* delta, PreparedSoundControls& output);
}
#endif
