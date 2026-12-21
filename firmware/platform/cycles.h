/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_CYCLES_H
#define SLATE_PLATFORM_CYCLES_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int slate_platform_cycles_init(void);
uint32_t slate_platform_cycles_now(void);
#ifdef __cplusplus
}
#endif
#endif
