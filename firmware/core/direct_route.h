/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DIRECT_ROUTE_H
#define SLATE_DIRECT_ROUTE_H

#include <algorithm>
#include "audio_cadence.h"

namespace slate {
constexpr float direct_unit_weight = 1.0f;
constexpr float direct_zero_weight = 0.0f;
constexpr float direct_weight_step = direct_unit_weight / static_cast<float>(SLATE_AUDIO_BLOCK_FRAMES);

struct DirectLane {
    float samples[SLATE_AUDIO_BLOCK_FRAMES];
    bool active;
};

/* Share of the sub lane routed Direct. The step is a power of two, so the weight reaches either end
 * exactly after one block of rendered samples regardless of how renders are split. */
inline float direct_weight_next(float weight, bool direct) {
    return direct ? std::min(weight + direct_weight_step, direct_unit_weight)
                  : std::max(weight - direct_weight_step, direct_zero_weight);
}

inline bool direct_routed(float weight, bool direct) { return direct || weight > direct_zero_weight; }
}
#endif
