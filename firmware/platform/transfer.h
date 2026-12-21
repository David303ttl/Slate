/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_TRANSFER_H
#define SLATE_PLATFORM_TRANSFER_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct slate_transfer_writer { void* context; void (*write)(void*, uint32_t address, uint32_t value); };
void slate_transfer_cleanup(const struct slate_transfer_writer* writer, uint32_t vectors);
__attribute__((noreturn)) void slate_platform_transfer(uint32_t stack, uint32_t reset);
__attribute__((noreturn)) void slate_platform_rom_dfu(void);
#ifdef __cplusplus
}
#endif
#endif
