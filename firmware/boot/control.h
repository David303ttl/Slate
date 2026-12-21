/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BOOT_CONTROL_H
#define SLATE_BOOT_CONTROL_H
#include "image_admission.h"
#include "panel_input.h"
#include "maintenance.h"
namespace slate {
enum class BootAction { maintenance, application, usb_drive, firmware_update, rom_dfu };
struct BootDecision { BootAction action; ImageAdmission image; };
BootDecision select_boot(uint32_t reset_action,bool held,bool platform_ok,const ImageReader&,ImageWorkspace&);
enum class MaintenanceView { list, confirmation, notice };
struct MaintenanceState { uint32_t selected; MaintenanceView view; bool suppress; bool platform_ok; ImageReason reason; bool unavailable; };
struct MenuResult { BootAction action; ImageTransfer transfer; };
MenuResult process_menu(MaintenanceState&,const MenuInput&,const ImageReader&,ImageWorkspace&);
void render_maintenance(const MaintenanceState&,char (&cells)[SLATE_DISPLAY_COLUMNS*SLATE_DISPLAY_ROWS]);
}
#endif
