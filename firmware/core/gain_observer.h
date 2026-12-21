/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_GAIN_OBSERVER_H
#define SLATE_GAIN_OBSERVER_H

#if defined(SLATE_GAIN_ANALYSIS)
#include <cstddef>

namespace slate::test {
enum class GainStage { source, filter, amplifier, timbre_a, timbre_b, pre_safety, count };
void measure_gain(GainStage stage, const float* samples, std::size_t count);
}
#endif
#endif
