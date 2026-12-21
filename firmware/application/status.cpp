/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "audio_load_display.h"
#include "audio_producer.h"
#include "display.h"
#include "display_geometry.h"
#include "decimal_text.h"
#include "display_text.h"
#include "status.h"
namespace {
using namespace slate::audio_load_display;
constexpr uint32_t title_row = 0;
constexpr uint32_t headings_row = 1;
constexpr uint32_t current_row = 2;
constexpr uint32_t worst_row = 3;
constexpr uint32_t cycles_width = load_column - cycles_column - 1;
constexpr uint32_t load_width = SLATE_DISPLAY_COLUMNS - load_column;
constexpr char blank_cell = ' ';
constexpr uint32_t percent_per_whole = 100;
constexpr uint32_t tenths_per_whole = slate::decimal_radix;
constexpr uint32_t tenths_per_deadline = percent_per_whole * tenths_per_whole;
constexpr uint32_t half_deadline_cycles = SLATE_AUDIO_BLOCK_CYCLES / 2;
constexpr char missing[] = "--";
constexpr char overflow[] = "OVR";

template <uint32_t Length>
void write_right(char* field, uint32_t width, const char (&text)[Length]) {
    for (uint32_t i = 0; i < width; ++i) field[i] = blank_cell;
    for (uint32_t i = 0; i < Length - 1; ++i) field[width - (Length - 1) + i] = text[i];
}

uint32_t deadline_tenths_percent(uint32_t cycles) {
    constexpr uint32_t deadline = SLATE_AUDIO_BLOCK_CYCLES;
    static_assert(deadline <= UINT32_MAX / (tenths_per_deadline + 1));
    static_assert(deadline >= tenths_per_deadline);
    return cycles / deadline * tenths_per_deadline +
           (cycles % deadline * tenths_per_deadline + half_deadline_cycles) / deadline;
}

void write_load_row(char* cells, uint32_t row, const char* label, uint32_t cycles, bool measured) {
    slate::write_display_row(cells, row, label);
    char* const cycle_field = cells + row * SLATE_DISPLAY_COLUMNS + cycles_column;
    char* const load_field = cells + row * SLATE_DISPLAY_COLUMNS + load_column;
    if (!measured) {
        write_right(cycle_field, cycles_width, missing);
        write_right(load_field, load_width, missing);
        return;
    }
    if (slate::write_decimal_before(cycle_field + cycles_width, cycles, cycles_width) == nullptr)
        write_right(cycle_field, cycles_width, overflow);

    const uint32_t tenths = deadline_tenths_percent(cycles);
    char* end = load_field + load_width;
    *--end = '%';
    *--end = static_cast<char>('0' + tenths % tenths_per_whole);
    *--end = '.';
    constexpr uint32_t percent_suffix_columns = sizeof(".0%") - 1;
    if (slate::write_decimal_before(end, tenths / tenths_per_whole, load_width - percent_suffix_columns) == nullptr)
        write_right(load_field, load_width, overflow);
}
}
bool slate::initialize_application_status(ApplicationStatus& status) {
    for (char& cell : status.cells) cell = blank_cell;
    slate::write_display_row(status.cells, title_row, "SLATE AUDIO");
    return slate_platform_display_init() && slate_platform_display_write(status.cells, sizeof(status.cells));
}
void slate::set_audio_load_status(ApplicationStatus& status, const AudioLoad& load) {
    for (char& cell : status.cells) cell = blank_cell;
    slate::write_display_row(status.cells, title_row, load.available ? title : unavailable_title);
    char* const headings = status.cells + headings_row * SLATE_DISPLAY_COLUMNS;
    write_right(headings + cycles_column, cycles_width, cycles_label);
    write_right(headings + load_column, load_width, load_label);
    const bool measured = load.available && load.sampled;
    write_load_row(status.cells, current_row, current_label, load.current_cycles, measured);
    write_load_row(status.cells, worst_row, worst_label, load.worst_cycles, measured);
}
