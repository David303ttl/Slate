/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_CYCLE_SPACING_H
#define SLATE_PLATFORM_CYCLE_SPACING_H

#define SLATE_PLATFORM_SPACING_CYCLES(count) \
    do { __asm__ volatile(".rept %c0\n\tnop\n\t.endr" : : "i"(count) : "memory"); } while (0)

#endif
