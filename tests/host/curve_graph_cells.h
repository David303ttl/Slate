/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_CURVE_GRAPH_CELLS_H
#define SLATE_CURVE_GRAPH_CELLS_H
#include "curve_graph.h"
#include "display_graph.h"
#include <cstdint>

namespace slate::test {
constexpr int8_t blank_graph_column = -1;

inline bool decode_curve_graph(const char* cells, uint32_t first_row, int8_t (&pixels)[SLATE_DISPLAY_COLUMNS]) {
    int32_t previous_row = -1;
    for (uint32_t column = 0; column < SLATE_DISPLAY_COLUMNS; ++column) {
        int32_t line_row = -1;
        uint32_t connectors = 0, lowest_connector = curve_graph_rows, highest_connector = 0;
        for (uint32_t row = 0; row < curve_graph_rows; ++row) {
            const char cell = cells[(first_row + curve_graph_rows - 1u - row) * SLATE_DISPLAY_COLUMNS + column];
            if (display_graph_cell(cell)) {
                if (line_row >= 0) return false;
                line_row = static_cast<int32_t>(row);
                pixels[column] = static_cast<int8_t>(row * display_graph_cell_levels + static_cast<uint32_t>(cell) - 1u);
            } else if (cell == display_graph_connector_cell) {
                ++connectors;
                lowest_connector = row < lowest_connector ? row : lowest_connector;
                highest_connector = row;
            } else if (cell != display_graph_blank_cell) return false;
        }
        if (line_row < 0) {
            if (connectors != 0) return false;
            pixels[column] = blank_graph_column;
            previous_row = -1;
            continue;
        }
        if (previous_row >= 0) {
            const int32_t low = line_row < previous_row ? line_row : previous_row;
            const int32_t high = line_row < previous_row ? previous_row : line_row;
            const uint32_t expected = static_cast<uint32_t>(high - low > 1 ? high - low - 1 : 0);
            if (connectors != expected ||
                (expected != 0 && (static_cast<int32_t>(lowest_connector) != low + 1 ||
                                   static_cast<int32_t>(highest_connector) != high - 1))) return false;
        }
        previous_row = line_row;
    }
    return true;
}
}
#endif
