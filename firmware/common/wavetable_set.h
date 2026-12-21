/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_SET_H
#define SLATE_WAVETABLE_SET_H

#include "wavetable_assets.h"

namespace slate {
inline constexpr uint8_t maximum_engine_banks = 4;

struct WavetableSet {
    WavetableBank banks[maximum_engine_banks];
};
}
#endif
