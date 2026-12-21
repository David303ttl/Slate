/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "interrupts.h"
uint32_t slate_platform_interrupt_save(void) {
    uint32_t mask;
    __asm__ volatile("mrs %0, primask\n\tcpsid i" : "=r"(mask) :: "memory");
    return mask;
}
void slate_platform_interrupt_restore(uint32_t mask) {
    __asm__ volatile("msr primask, %0" :: "r"(mask) : "memory");
}
void slate_platform_interrupt_enable(void) {
    __asm__ volatile("cpsie i" ::: "memory");
}
