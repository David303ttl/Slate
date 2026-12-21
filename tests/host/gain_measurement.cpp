/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "gain_measurement.h"
#include <cmath>

slate::test::GainReading* slate::test::gain_readings = nullptr;

void slate::test::measure_gain(GainStage stage, const float* samples, std::size_t count) {
    if (gain_readings == nullptr) return;
    auto& reading = gain_readings[static_cast<std::size_t>(stage)];
    reading.samples += count;
    for (std::size_t i = 0; i < count; ++i) {
        const float amplitude = std::fabs(samples[i]);
        if (amplitude > reading.peak) reading.peak = amplitude;
        reading.squares += static_cast<double>(amplitude) * amplitude;
    }
}
