/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "curve_graph.h"
#include "curve_graph_cells.h"
#include "display_graph.h"
#include <cassert>
#include <cstring>

namespace {
using namespace slate;
using slate::test::blank_graph_column;
constexpr uint32_t first_row = 1;
constexpr uint32_t columns = SLATE_DISPLAY_COLUMNS;
constexpr int8_t top = curve_graph_rows * display_graph_cell_levels - 1;
constexpr int8_t _ = blank_graph_column;

EnvelopeTiming samples(uint32_t count) {
    return {count, count == 0 ? 0.0f : 1.0f / static_cast<float>(count)};
}

char frame[SLATE_DISPLAY_ROWS * columns];

template<class Render> bool draws(Render render, const int8_t (&expected)[columns]) {
    std::memset(frame, 'x', sizeof(frame));
    render();
    int8_t pixels[columns];
    assert(frame[0] == 'x' && frame[columns - 1u] == 'x');
    return slate::test::decode_curve_graph(frame, first_row, pixels) && std::memcmp(pixels, expected, columns) == 0;
}

template<class Render> void decode(Render render, int8_t (&pixels)[columns]) {
    render();
    assert(slate::test::decode_curve_graph(frame, first_row, pixels));
}

int8_t kick_decay_middle(float curve) {
    int8_t pixels[columns];
    decode([curve] { render_kick_envelope_graph(frame, first_row, {0, 0, 1, curve}); }, pixels);
    return pixels[columns / 2u - 1u];
}

SLATE_TEST(envelope_segments_use_log_steps_and_exact_levels) {
    const EnvelopeControls controls{samples(480), samples(4800), samples(48000), 0.5f};
    assert(draws([&] { render_envelope_graph(frame, first_row, controls); },
                 {8, 15, top, 18, 14, 12, 12, 12, 12, 12, 12, 7, 4, 2, 0, 0, _, _, _, _}));
}

SLATE_TEST(zero_length_segments_take_no_columns) {
    const EnvelopeControls controls{samples(0), samples(0), samples(100), 1.0f};
    assert(draws([&] { render_envelope_graph(frame, first_row, controls); },
                 {top, top, top, top, 6, 0, _, _, _, _, _, _, _, _, _, _, _, _, _, _}));
}

SLATE_TEST(longest_segments_fit_and_levels_clamp) {
    const EnvelopeControls longest{samples(16 * 48000), samples(16 * 48000), samples(16 * 48000), 2.0f};
    int8_t pixels[columns];
    decode([&] { render_envelope_graph(frame, first_row, longest); }, pixels);
    assert(pixels[columns - 2u] == 0 && pixels[columns - 1u] == blank_graph_column);
    const EnvelopeControls negative{samples(5), samples(5), samples(5), -1.0f};
    assert(draws([&] { render_envelope_graph(frame, first_row, negative); },
                 {12, top, 0, 0, 0, 0, 0, 0, 0, 0, _, _, _, _, _, _, _, _, _, _}));
}

SLATE_TEST(steep_steps_are_joined_by_connectors) {
    const EnvelopeControls cliff{samples(5), samples(5), samples(5), 0.0f};
    render_envelope_graph(frame, first_row, cliff);
    const auto cell = [](uint32_t row, uint32_t column) {
        return frame[(first_row + curve_graph_rows - 1u - row) * columns + column];
    };
    assert(cell(2, 1) == display_graph_line_cell(display_graph_cell_levels) &&
           cell(1, 2) == display_graph_connector_cell && cell(0, 2) != display_graph_blank_cell &&
           cell(1, 3) == display_graph_blank_cell);
}

SLATE_TEST(kick_decay_fills_the_width_and_follows_its_curve) {
    int8_t pixels[columns];
    decode([] { render_kick_envelope_graph(frame, first_row, {0, 0, 1, 0}); }, pixels);
    for (uint32_t column = 0; column < columns; ++column) {
        assert(pixels[column] != blank_graph_column);
        assert(column == 0 || pixels[column] <= pixels[column - 1u]);
    }
    assert(pixels[columns - 1u] == 0 && pixels[columns / 2u - 1u] == 12);
    assert(kick_decay_middle(-3) > kick_decay_middle(0) && kick_decay_middle(0) > kick_decay_middle(3) &&
           kick_decay_middle(3) > kick_decay_middle(10));
    assert(kick_decay_middle(-3) == 19 && kick_decay_middle(3) == 4 && kick_decay_middle(10) == 0);
}

SLATE_TEST(kick_attack_and_hold_take_log_columns) {
    int8_t pixels[columns];
    decode([] { render_kick_envelope_graph(frame, first_row, {0.01f, 0.1f, 0.2f, 0}); }, pixels);
    assert(pixels[0] == 8 && pixels[1] == 15 && pixels[2] == top);
    for (uint32_t column = 3; column < 7; ++column) assert(pixels[column] == top);
    assert(pixels[7] < top && pixels[columns - 1u] == 0);
}

SLATE_TEST(kick_sweep_falls_through_the_knee) {
    int8_t pixels[columns];
    decode([] { render_kick_sweep_graph(frame, first_row, {36, 0.5f, 0.004f, 0.04f, 3}); }, pixels);
    for (uint32_t column = 1; column < columns; ++column) assert(pixels[column] <= pixels[column - 1u]);
    assert(pixels[7] == 12 && pixels[columns - 1u] == 0);
    decode([] { render_kick_sweep_graph(frame, first_row, {36, 0, 0.004f, 0.04f, 0}); }, pixels);
    assert(pixels[columns - 1u] == 0 && pixels[columns / 2u - 1u] > 0);
    decode([] { render_kick_sweep_graph(frame, first_row, {36, 1, 0.004f, 0.04f, 0}); }, pixels);
    assert(pixels[columns - 1u] == 0 && pixels[columns / 2u - 1u] > 0);
    assert(draws([] { render_kick_sweep_graph(frame, first_row, {0, 0.5f, 0.004f, 0.04f, 3}); },
                 {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
}

SLATE_TEST(glyphs_are_single_pixel_lines) {
    assert(display_graph_line_cell(8) == 8 && display_graph_wire_code(8) == 0 && display_graph_wire_code(3) == 3);
    assert(display_graph_wire_code('A') == 'A' && display_graph_wire_code(display_graph_connector_cell) == '|');
    assert(!display_graph_cell(' ') && !display_graph_cell(0) && !display_graph_cell(9) &&
           !display_graph_cell(display_graph_connector_cell));
    for (uint32_t code = 0; code < SLATE_DISPLAY_GLYPH_COUNT; ++code) {
        const uint32_t height = code == 0 ? display_graph_cell_levels : code;
        for (uint32_t row = 0; row < SLATE_DISPLAY_GLYPH_ROWS; ++row) {
            const uint8_t bits = display_graph_glyph_row(code, row);
            assert(bits == (row == SLATE_DISPLAY_GLYPH_ROWS - height ? SLATE_DISPLAY_GLYPH_PIXEL_MASK : 0));
        }
    }
}
}
