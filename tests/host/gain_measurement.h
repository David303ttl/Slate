/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TEST_GAIN_MEASUREMENT_H
#define SLATE_TEST_GAIN_MEASUREMENT_H

#include "gain_observer.h"

namespace slate::test {
struct GainReading {
    float peak = 0;
    double squares = 0;
    std::size_t samples = 0;
};

extern GainReading* gain_readings;
}
#endif
