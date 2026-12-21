/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_CYCLE_STATISTICS_H
#define SLATE_CYCLE_STATISTICS_H
#include "saturating_counter.h"
#include <stdint.h>
#if defined(SLATE_TIMING)
namespace slate {
struct CycleStatistics {
    uint32_t current;
    uint32_t maximum;
    uint32_t samples;
    uint32_t sequence;
};
constexpr uint32_t cycle_statistics_bytes = 16;
static_assert(sizeof(CycleStatistics) == cycle_statistics_bytes, "snapshot cycle statistics layout");

/* Callback cycles/counts/frames are folded once per nominal producer block.
 * Foreground maxima instead describe one service invocation. */
struct ProfileStatistics {
    uint64_t total_cycles;
    uint32_t invocations;
    uint32_t active_blocks;
    uint32_t maximum_cycles;
    uint32_t processed_frames;
};
constexpr uint32_t profile_statistics_bytes = 24;
static_assert(sizeof(ProfileStatistics) == profile_statistics_bytes, "bounded profile statistics");
inline void record_cycles(CycleStatistics& statistics, uint32_t start, uint32_t end) {
    statistics.current = end - start;
    if (statistics.current > statistics.maximum) statistics.maximum = statistics.current;
    statistics.samples = slate_saturating_increment(statistics.samples);
    ++statistics.sequence;
}
}
#endif
#endif
