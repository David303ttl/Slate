/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_SYNCHRONIZATION_H
#define SLATE_PLATFORM_SYNCHRONIZATION_H
#if defined(__arm__)
static inline void slate_platform_synchronize(void) { __asm__ volatile("dsb\n\tisb" ::: "memory"); }
#else
void slate_platform_synchronize(void);
#endif
#endif
