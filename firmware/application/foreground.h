/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FOREGROUND_H
#define SLATE_FOREGROUND_H
#include "saturating_counter.h"
#include "service_limits.h"
#include "timebase.h"
#include "cycles.h"
#include "timing.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#define SLATE_SERVICE_SCOPE(owner) <owner>
#else
#define SLATE_SERVICE_SCOPE(owner)
#endif
namespace slate {
#if defined(SLATE_TIMING)
template <slate_timing_scope Owner = SLATE_TIMING_FOREGROUND, typename Refill, typename Service>
#else
template <typename Refill, typename Service>
#endif
void service_slice(uint32_t& overruns, Refill refill, Service service) {
    refill();
    const uint32_t start_us = slate_platform_time_us();
#if defined(SLATE_TIMING)
    const uint32_t start = slate_platform_cycles_now();
#endif
    service();
#if defined(SLATE_TIMING)
    const uint32_t end = slate_platform_cycles_now();
    slate_timing_record(SLATE_TIMING_FOREGROUND, start, end);
    timing_foreground_record(Owner, end - start);
#endif
    if (slate_platform_time_us() - start_us > SLATE_SERVICE_SLICE_LIMIT_US)
        overruns = slate_saturating_increment(overruns);
}
}
#endif
