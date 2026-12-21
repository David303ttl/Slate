/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/diagnostics/runtime.json. Do not edit. */
#ifndef SLATE_AUDIO_LOAD_DISPLAY_H
#define SLATE_AUDIO_LOAD_DISPLAY_H
#include <stdint.h>
namespace slate::audio_load_display {
constexpr uint32_t cycles_column = 6;
constexpr uint32_t load_column = 13;
constexpr char title[] = "STATUS    PUSH:RESET";
constexpr char unavailable_title[] = "STATUS   UNAVAILABLE";
constexpr char cycles_label[] = "CYCLES";
constexpr char load_label[] = "LOAD %";
constexpr char current_label[] = "NOW";
constexpr char worst_label[] = "WORST";
}
#endif
