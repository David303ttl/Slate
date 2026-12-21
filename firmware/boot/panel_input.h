/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "panel.h"
#ifndef SLATE_BOOT_PANEL_INPUT_H
#define SLATE_BOOT_PANEL_INPUT_H
#include "panel_decode.h"
namespace slate {
struct EntryInput { void* context; bool (*sample)(void*,slate_panel_state&); uint32_t (*time)(void*); bool (*wait)(void*,uint32_t); };
bool sample_entry(const EntryInput& input,bool& held);
struct PanelInput { DebouncedButton back; DebouncedButton push; uint8_t encoder; int8_t edges; };
struct MenuInput { int8_t browse; bool confirm; bool back; bool released; };
void initialize_input(PanelInput& input,const slate_panel_state& sample,uint32_t now);
MenuInput scan_input(PanelInput& input,const slate_panel_state& sample,uint32_t now);
}
#endif
