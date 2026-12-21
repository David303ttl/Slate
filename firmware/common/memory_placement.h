/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MEMORY_PLACEMENT_H
#define SLATE_MEMORY_PLACEMENT_H

/* PE objects merge template storage that shares a named section, so host builds define both names empty. */
#if !defined(SLATE_CPU_DATA)
/* Zero-initialized CPU-only data in CCM; never a DMA source or target. */
#define SLATE_CPU_DATA __attribute__((section(".ccm_bss")))

/* Read-only CPU-only table kept in Flash and copied to CCM at startup; never a DMA source or target. */
#define SLATE_CPU_TABLE __attribute__((section(".ccm")))
#endif

#if !defined(SLATE_SRAM2_DATA)
/* Zero-initialized application state in SRAM2 (.sram2_bss). */
#define SLATE_SRAM2_DATA __attribute__((section(".sram2_bss")))
#endif

#endif
