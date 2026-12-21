/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_TIMEBASE_H
#define SLATE_PLATFORM_TIMEBASE_H
#include "time_units.h"
#ifdef __cplusplus
extern "C" {
#endif
uint32_t slate_platform_time_us(void);
int slate_platform_wait_us(uint32_t microseconds);
#ifdef __cplusplus
}
#endif
#endif
