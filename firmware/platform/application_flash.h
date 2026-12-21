/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_APPLICATION_FLASH_H
#define SLATE_PLATFORM_APPLICATION_FLASH_H
#include "flash_program.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The application allocation; only the bootloader links these. */
bool slate_application_flash_erase(uint32_t sector);
bool slate_application_flash_program(uint32_t offset, const uint8_t* bytes, uint32_t count);
bool slate_application_flash_commit(void);

#ifdef __cplusplus
}
#endif
#endif
