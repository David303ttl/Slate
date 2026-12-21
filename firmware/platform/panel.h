/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PLATFORM_PANEL_H
#define SLATE_PLATFORM_PANEL_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct slate_panel_state { uint8_t back; uint8_t push; uint8_t encoder; };
void slate_platform_panel_init(void);
int slate_platform_early_panel(void);
int slate_platform_panel_sample(struct slate_panel_state* state);
#ifdef __cplusplus
}
#endif
#endif
