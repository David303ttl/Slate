/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TIMING_H
#define SLATE_TIMING_H
#include <stdint.h>
#if defined(SLATE_TIMING)
#include "timing_scopes.h"
#ifdef __cplusplus
extern "C" {
#endif
void slate_timing_record(enum slate_timing_scope scope, uint32_t start, uint32_t end);
void slate_timing_record_usb_irq(uint32_t start, uint32_t end);
void slate_timing_record_host_irq(uint32_t start, uint32_t end);
#ifdef __cplusplus
}
#include "cycle_statistics.h"
namespace slate {
void timing_snapshot(CycleStatistics (&result)[SLATE_TIMING_SCOPE_COUNT]);
CycleStatistics timing_usb_irq_snapshot();
CycleStatistics timing_host_irq_snapshot();
void timing_record_filter_resets(uint32_t count);
uint32_t timing_filter_resets();
}
#endif
#endif
#endif
