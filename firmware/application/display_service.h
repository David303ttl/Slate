/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DISPLAY_SERVICE_H
#define SLATE_DISPLAY_SERVICE_H
#include "display_geometry.h"
#include <stdint.h>
namespace slate {
constexpr uint32_t display_cells = SLATE_DISPLAY_COLUMNS * SLATE_DISPLAY_ROWS;
class DisplayService {
public:
    DisplayService() = default;

private:
    char desired_[display_cells];
    char transmitted_[display_cells];
    bool valid_[display_cells];
    uint32_t position_;
    uint32_t glyph_step_;
    bool addressed_;
    bool pending_;

    friend void initialize_display_service(DisplayService& display);
    friend bool set_display_frame(DisplayService& display, const char* cells, uint32_t count);
    friend bool service_display(DisplayService& display, uint32_t now_us);
};
void initialize_display_service(DisplayService& display);
bool set_display_frame(DisplayService& display, const char* cells, uint32_t count);
bool service_display(DisplayService& display, uint32_t now_us);
}
#endif
