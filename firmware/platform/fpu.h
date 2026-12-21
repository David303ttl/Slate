/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_FPU_H
#define SLATE_PLATFORM_FPU_H

#include "registers.h"

#define SLATE_FPSCR_CONTROL_MASK \
    (SLATE_FPSCR_ROUNDING_MODE_MASK | SLATE_FPSCR_FLUSH_TO_ZERO | \
     SLATE_FPSCR_DEFAULT_NAN | SLATE_FPSCR_ALTERNATIVE_HALF)
#define SLATE_FPSCR_REQUIRED_CONTROL \
    (SLATE_FPSCR_FLUSH_TO_ZERO | SLATE_FPSCR_DEFAULT_NAN)

static inline uint32_t slate_fpscr_apply_contract(uint32_t current) {
    return (current & ~SLATE_FPSCR_CONTROL_MASK) | SLATE_FPSCR_REQUIRED_CONTROL;
}

#endif
