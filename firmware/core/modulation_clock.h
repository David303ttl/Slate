/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MODULATION_CLOCK_H
#define SLATE_MODULATION_CLOCK_H

#include <cstdint>
#include "audio_cadence.h"

namespace slate {
constexpr uint32_t grid_ticks_per_quarter_note = 192;
constexpr uint32_t quarter_notes_per_whole_note = 4;
constexpr uint32_t grid_ticks_per_whole_note = grid_ticks_per_quarter_note * quarter_notes_per_whole_note;
constexpr uint32_t seconds_per_minute = 60;
constexpr uint64_t core_cycles_per_minute = uint64_t{SLATE_CORE_CLOCK_HZ} * seconds_per_minute;
static_assert(core_cycles_per_minute % grid_ticks_per_quarter_note == 0);
constexpr uint32_t grid_sub_ticks_per_tick = core_cycles_per_minute / grid_ticks_per_quarter_note;

struct GridPosition {
    uint64_t tick;
    uint32_t sub_tick;
};

struct ModulationClockPoint {
    GridPosition position{};
    float ticks_per_sample{}; // Zero while the selected clock awaits a tempo.
    uint32_t position_revision{};
    bool running{};
};

struct ModulationClockWindow {
    const void* transport;
    uint64_t block_sample;
    ModulationClockPoint (*read)(const void*, uint64_t);

    ModulationClockPoint at(uint16_t frame) const { return read(transport, block_sample + frame); }
};
}
#endif
