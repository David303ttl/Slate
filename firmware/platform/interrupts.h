/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_INTERRUPTS_H
#define SLATE_INTERRUPTS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
uint32_t slate_platform_interrupt_save(void);
void slate_platform_interrupt_restore(uint32_t mask);
void slate_platform_interrupt_enable(void);
#ifdef __cplusplus
}
#endif
#endif
