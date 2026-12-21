/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_GPIO_H
#define SLATE_PLATFORM_GPIO_H
#include "registers.h"
static inline void slate_gpio_enable_ports(uint32_t clocks) {
 SLATE_REGISTER(SLATE_RCC_AHB1_ENABLE) |= clocks;
 (void)SLATE_REGISTER(SLATE_RCC_AHB1_ENABLE);
}
static inline void slate_gpio_configure(uint32_t bank, uint32_t pin, uint32_t mode, uint32_t speed, uint32_t alternate) {
 const uint32_t shift = pin * SLATE_GPIO_MODE_BITS;
 SLATE_REGISTER(bank + SLATE_GPIO_MODE_OFFSET) = (SLATE_REGISTER(bank + SLATE_GPIO_MODE_OFFSET) & ~(SLATE_GPIO_MODE_MASK << shift)) | (mode << shift);
 SLATE_REGISTER(bank + SLATE_GPIO_PULL_OFFSET) &= ~(SLATE_GPIO_MODE_MASK << shift);
 SLATE_REGISTER(bank + SLATE_GPIO_OUTPUT_TYPE_OFFSET) &= ~(UINT32_C(1) << pin);
 SLATE_REGISTER(bank + SLATE_GPIO_SPEED_OFFSET) = (SLATE_REGISTER(bank + SLATE_GPIO_SPEED_OFFSET) & ~(SLATE_GPIO_MODE_MASK << shift)) | (speed << shift);
 if (mode == SLATE_GPIO_ALTERNATE_MODE) {
  const uint32_t offset = pin < SLATE_GPIO_ALTERNATE_PINS_PER_WORD ? SLATE_GPIO_ALTERNATE_LOW_OFFSET : SLATE_GPIO_ALTERNATE_HIGH_OFFSET;
  const uint32_t alternate_shift = (pin % SLATE_GPIO_ALTERNATE_PINS_PER_WORD) * SLATE_GPIO_ALTERNATE_BITS;
  SLATE_REGISTER(bank + offset) = (SLATE_REGISTER(bank + offset) & ~(SLATE_GPIO_ALTERNATE_MASK << alternate_shift)) | (alternate << alternate_shift);
 }
}
static inline void slate_gpio_write_port(uint32_t bank, uint32_t pin, uint32_t high) {
 SLATE_REGISTER(bank + SLATE_GPIO_SET_RESET_OFFSET) = UINT32_C(1) << (pin + (high ? 0 : SLATE_GPIO_RESET_SHIFT));
}
static inline void slate_gpio_write_mask(uint32_t bank, uint32_t mask, uint32_t value) {
 SLATE_REGISTER(bank + SLATE_GPIO_SET_RESET_OFFSET) = (value & mask) | ((mask & ~value) << SLATE_GPIO_RESET_SHIFT);
}
#endif
