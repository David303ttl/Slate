/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_DISPLAY_H
#define SLATE_PLATFORM_DISPLAY_H
#include <stdint.h>
#include "display_geometry.h"
#define SLATE_DISPLAY_GLYPH_COUNT UINT32_C(8)
#define SLATE_DISPLAY_GLYPH_ROWS UINT32_C(8)
#define SLATE_DISPLAY_GLYPH_PIXEL_MASK UINT32_C(0x1F)
#ifdef __cplusplus
extern "C" {
#endif
int slate_platform_display_init(void);
int slate_platform_display_write(const char* cells, uint32_t count);
int slate_platform_display_byte(uint8_t byte, uint8_t data, uint32_t now_us);
int slate_platform_display_cursor(uint32_t position, uint32_t now_us);
int slate_platform_display_glyph(uint32_t code, uint32_t now_us);
#ifdef __cplusplus
}
#endif
#endif
