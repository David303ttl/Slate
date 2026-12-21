/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_SECTION_MEMORY_H
#define SLATE_PLATFORM_SECTION_MEMORY_H
#include <stdint.h>

void slate_copy_section(uint8_t *destination, const uint8_t *end, const uint8_t *source);
void slate_clear_section(uint8_t *destination, const uint8_t *end);
#endif
