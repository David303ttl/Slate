/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PANEL_CONTROLS_H
#define SLATE_PANEL_CONTROLS_H
#include <stdint.h>
#define SLATE_PANEL_ENCODERS UINT32_C(4)
#define SLATE_PANEL_BUTTONS UINT32_C(8)
#define SLATE_PANEL_EVENT_CAPACITY UINT32_C(32)
#define SLATE_PANEL_EVENT_SIZE_BYTES UINT32_C(8)
enum slate_panel_control {
    SLATE_CONTROL_SOUND = 0,
    SLATE_CONTROL_ENV = 1,
    SLATE_CONTROL_MOD = 2,
    SLATE_CONTROL_SEQ = 3,
    SLATE_CONTROL_PERF = 4,
    SLATE_CONTROL_TIMBRE = 5,
    SLATE_CONTROL_MENU = 6,
    SLATE_CONTROL_PUSH = 7
};
enum slate_panel_button_value { SLATE_PANEL_RELEASED = 0, SLATE_PANEL_PRESSED = 1 };
enum slate_panel_event_kind {
    SLATE_PANEL_BUTTON_EDGE = 0,
    SLATE_PANEL_ENCODER_DELTA = 1
};
enum slate_panel_event_flag { SLATE_PANEL_PHYSICAL_DETENT = 1 };
struct slate_runtime_panel_sample { uint8_t encoders[SLATE_PANEL_ENCODERS]; uint8_t buttons; };
struct slate_panel_event { uint32_t capture_us; uint8_t kind; uint8_t control; int8_t value; uint8_t flags; };
#ifdef __cplusplus
extern "C" {
#endif
int slate_platform_runtime_panel_sample(struct slate_runtime_panel_sample* sample);
void slate_panel_decode_bits(uint32_t bits, struct slate_runtime_panel_sample* sample);
#ifdef __cplusplus
}
static_assert(sizeof(slate_panel_event) == SLATE_PANEL_EVENT_SIZE_BYTES, "panel event ABI size");
#else
_Static_assert(sizeof(struct slate_panel_event) == SLATE_PANEL_EVENT_SIZE_BYTES, "panel event ABI size");
#endif
#endif
