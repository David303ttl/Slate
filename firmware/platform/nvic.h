/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_NVIC_H
#define SLATE_NVIC_H
#include "registers.h"
#include <limits.h>
enum { SLATE_IRQ_USART3 = 39, SLATE_IRQ_OTG_FS = 67, SLATE_IRQ_OTG_HS = 77 };
#define SLATE_NVIC_BANK_BITS (sizeof(uint32_t) * CHAR_BIT)
#define SLATE_NVIC_PRIORITY_BITS UINT32_C(4)
static inline uint32_t slate_nvic_bank_offset(uint32_t irq) { return (irq / SLATE_NVIC_BANK_BITS) * sizeof(uint32_t); }
static inline uint32_t slate_nvic_bit(uint32_t irq) { return UINT32_C(1) << (irq % SLATE_NVIC_BANK_BITS); }
static inline void slate_nvic_enable(uint32_t irq) { SLATE_REGISTER(SLATE_NVIC_SET_ENABLE_ADDRESS + slate_nvic_bank_offset(irq)) = slate_nvic_bit(irq); }
static inline void slate_nvic_disable(uint32_t irq) { SLATE_REGISTER(SLATE_NVIC_CLEAR_ENABLE_ADDRESS + slate_nvic_bank_offset(irq)) = slate_nvic_bit(irq); }
static inline void slate_nvic_clear_pending(uint32_t irq) { SLATE_REGISTER(SLATE_NVIC_CLEAR_PENDING_ADDRESS + slate_nvic_bank_offset(irq)) = slate_nvic_bit(irq); }
static inline void slate_nvic_set_priority(uint32_t irq, uint32_t priority) {
    const uint32_t address = SLATE_NVIC_PRIORITY_ADDRESS + (irq / sizeof(uint32_t)) * sizeof(uint32_t);
    const uint32_t shift = (irq % sizeof(uint32_t)) * CHAR_BIT;
    const uint32_t encoded = (priority & ((UINT32_C(1) << SLATE_NVIC_PRIORITY_BITS) - 1)) << (CHAR_BIT - SLATE_NVIC_PRIORITY_BITS);
    SLATE_REGISTER(address) = (SLATE_REGISTER(address) & ~((uint32_t)UINT8_MAX << shift)) | (encoded << shift);
}
#endif
