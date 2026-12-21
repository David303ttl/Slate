/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DISPLAY_TEXT_H
#define SLATE_DISPLAY_TEXT_H
#include "display_geometry.h"
namespace slate {
inline void write_display_row(char* cells, uint32_t row, const char* text, uint32_t column = 0) {
    if (row >= SLATE_DISPLAY_ROWS) return;
    for (; column < SLATE_DISPLAY_COLUMNS && *text != '\0'; ++column)
        cells[row * SLATE_DISPLAY_COLUMNS + column] = *text++;
}
}
#endif
