/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_FLASH_PROGRAM_H
#define SLATE_PLATFORM_FLASH_PROGRAM_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A Flash region with one commit word; erasing or programming outside it is refused. */
typedef struct {
    uint32_t start, size, first_sector, sectors, commit_offset, commit_word;
} slate_flash_region;

void slate_flash_init(void);
void slate_flash_sync(void);
bool slate_flash_contains(const slate_flash_region* region, uint32_t offset, uint32_t count);
/* Erase and program mask interrupts for the operation and require a quiescent USB host port. */
bool slate_flash_erase(const slate_flash_region* region, uint32_t sector);
bool slate_flash_program(const slate_flash_region* region, uint32_t offset, const uint8_t* bytes, uint32_t count);
bool slate_flash_commit(const slate_flash_region* region);

#ifdef __cplusplus
}
#endif
#endif
