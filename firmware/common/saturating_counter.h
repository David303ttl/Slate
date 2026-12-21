/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SATURATING_COUNTER_H
#define SLATE_SATURATING_COUNTER_H
#include <stdint.h>
static inline uint32_t slate_saturating_add(uint32_t value, uint32_t amount) {
    return UINT32_MAX - value < amount ? UINT32_MAX : value + amount;
}
static inline uint32_t slate_saturating_increment(uint32_t value) {
    return slate_saturating_add(value, 1);
}
#endif
