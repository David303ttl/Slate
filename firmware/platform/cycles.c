/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "cycles.h"
#include "registers.h"
#include "synchronization.h"
#define SLATE_DEMCR_TRACE_ENABLE (UINT32_C(1) << UINT32_C(24))
#define SLATE_DWT_COUNTER_ENABLE UINT32_C(1)
#define SLATE_DWT_COUNTER_UNAVAILABLE (UINT32_C(1) << UINT32_C(25))
#define SLATE_DWT_ADVANCE_PROBES UINT32_C(32)
uint32_t slate_platform_cycles_now(void) {
    return SLATE_REGISTER(SLATE_DWT_COUNTER_ADDRESS);
}
int slate_platform_cycles_init(void) {
    SLATE_REGISTER(SLATE_DEMCR_ADDRESS) |= SLATE_DEMCR_TRACE_ENABLE;
    if ((SLATE_REGISTER(SLATE_DWT_CONTROL_ADDRESS) & SLATE_DWT_COUNTER_UNAVAILABLE) != 0) return 0;
    SLATE_REGISTER(SLATE_DWT_COUNTER_ADDRESS) = 0;
    SLATE_REGISTER(SLATE_DWT_CONTROL_ADDRESS) |= SLATE_DWT_COUNTER_ENABLE;
    slate_platform_synchronize();
    const uint32_t start = slate_platform_cycles_now();
    for (uint32_t probe = 0; probe < SLATE_DWT_ADVANCE_PROBES; ++probe) {
        if (slate_platform_cycles_now() != start) return 1;
    }
    return 0;
}
