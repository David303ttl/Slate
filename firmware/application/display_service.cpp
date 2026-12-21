/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "display.h"
#include "display_graph.h"
#include "display_service.h"
namespace {
constexpr uint32_t glyph_steps = 1u + SLATE_DISPLAY_GLYPH_ROWS;
constexpr uint32_t glyph_upload_steps = SLATE_DISPLAY_GLYPH_COUNT * glyph_steps;
}
void slate::initialize_display_service(DisplayService& display) {
    for (char& cell : display.desired_) cell = ' ';
    for (char& cell : display.transmitted_) cell = 0;
    for (bool& valid : display.valid_) valid = false;
    display.position_ = 0;
    display.glyph_step_ = 0;
    display.addressed_ = false;
    display.pending_ = true;
}
bool slate::set_display_frame(DisplayService& display, const char* cells, uint32_t count) {
    if (cells == nullptr || count != display_cells) return false;
    for (uint32_t cell = 0; cell < display_cells; ++cell) {
        if (display.desired_[cell] != cells[cell]) display.pending_ = true;
        display.desired_[cell] = cells[cell];
    }
    return true;
}
bool slate::service_display(DisplayService& display, uint32_t now_us) {
    if (!display.pending_) return true;
    const auto invalidate = [&display]() {
        display.addressed_ = false;
        display.pending_ = true;
        display.glyph_step_ = 0;
        for (bool& valid : display.valid_) valid = false;
        return false;
    };
    if (display.glyph_step_ < glyph_upload_steps) {
        const uint32_t code = display.glyph_step_ / glyph_steps;
        const uint32_t row = display.glyph_step_ % glyph_steps;
        const int result = row == 0 ? slate_platform_display_glyph(code, now_us) :
            slate_platform_display_byte(slate::display_graph_glyph_row(code, row - 1u), 1, now_us);
        if (result < 0) return invalidate();
        if (result != 0) {
            ++display.glyph_step_;
            display.addressed_ = false;
        }
        return true;
    }
    if (!display.addressed_) {
        uint32_t scanned = 0;
        while (scanned < display_cells && display.valid_[display.position_] && display.desired_[display.position_] == display.transmitted_[display.position_]) {
            display.position_ = (display.position_ + 1) % display_cells;
            ++scanned;
        }
        if (scanned == display_cells) {
            display.pending_ = false;
            return true;
        }
        const int result = slate_platform_display_cursor(display.position_, now_us);
        if (result < 0) return invalidate();
        display.addressed_ = result != 0;
        return true;
    }
    const char glyph = display.desired_[display.position_];
    const int result = slate_platform_display_byte(slate::display_graph_wire_code(glyph), 1, now_us);
    if (result < 0) return invalidate();
    if (result != 0) {
        display.transmitted_[display.position_] = glyph;
        display.valid_[display.position_] = true;
        display.position_ = (display.position_ + 1) % display_cells;
        display.addressed_ = false;
    }
    return true;
}
