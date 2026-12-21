/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_REGISTER_WAIT_H
#define SLATE_REGISTER_WAIT_H
#include "registers.h"
static inline int slate_register_wait(uint32_t address, uint32_t mask, uint32_t expected, uint32_t poll_limit) {
    for (uint32_t poll = 0; poll < poll_limit; ++poll)
        if ((SLATE_REGISTER(address) & mask) == expected) return 1;
    return 0;
}
#endif
