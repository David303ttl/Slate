/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TEST_PLATFORM_REGISTERS_H
#define SLATE_TEST_PLATFORM_REGISTERS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
volatile uint32_t* test_platform_register(uint32_t address);
#ifdef __cplusplus
}
#endif
#define SLATE_REGISTER(address) (*test_platform_register(address))
#endif
