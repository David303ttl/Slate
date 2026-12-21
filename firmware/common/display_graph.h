/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DISPLAY_GRAPH_H
#define SLATE_DISPLAY_GRAPH_H
#include "display.h"
#include <stdint.h>
namespace slate {
constexpr uint8_t display_graph_cell_levels = SLATE_DISPLAY_GLYPH_ROWS;
static_assert(display_graph_cell_levels == SLATE_DISPLAY_GLYPH_COUNT, "one glyph per line height");

constexpr char display_graph_blank_cell = ' ';
constexpr char display_graph_connector_cell = '|';

constexpr bool display_graph_cell(char cell) {
    return cell >= 1 && cell <= static_cast<char>(display_graph_cell_levels);
}

constexpr char display_graph_line_cell(uint32_t height) {
    return static_cast<char>(height);
}

constexpr uint8_t display_graph_wire_code(char cell) {
    return display_graph_cell(cell) ? static_cast<uint8_t>(cell % SLATE_DISPLAY_GLYPH_COUNT)
                                    : static_cast<uint8_t>(cell);
}

constexpr uint8_t display_graph_glyph_row(uint32_t code, uint32_t row) {
    const uint32_t height = code == 0 ? display_graph_cell_levels : code;
    return row + height == SLATE_DISPLAY_GLYPH_ROWS ? static_cast<uint8_t>(SLATE_DISPLAY_GLYPH_PIXEL_MASK) : uint8_t{0};
}
}
#endif
