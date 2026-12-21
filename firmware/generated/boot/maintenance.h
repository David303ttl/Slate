/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/boot/maintenance.json. Do not edit. */
#ifndef SLATE_GENERATED_MAINTENANCE_H
#define SLATE_GENERATED_MAINTENANCE_H
#include "display_geometry.h"
namespace slate {
enum class MaintenanceAction : uint32_t { boot_synth, usb_drive, firmware_update, rom_dfu };
constexpr uint32_t maintenance_action_count = 4;
struct MaintenanceItem { MaintenanceAction action; const char* label; const char* unavailable_label; bool available; bool confirmation; };
constexpr MaintenanceItem maintenance_items[maintenance_action_count] = {
 {MaintenanceAction::boot_synth,"Boot Synth","Boot Synth INVALID",true,false},
 {MaintenanceAction::usb_drive,"USB Drive","USB Drive OFF",true,false},
 {MaintenanceAction::firmware_update,"Firmware Update","Firmware Update OFF",true,false},
 {MaintenanceAction::rom_dfu,"ROM DFU","ROM DFU",true,true},
};
constexpr const char* maintenance_title = "SLATE MAINTENANCE";
constexpr const char* maintenance_recovery = "SLATE RECOVERY";
constexpr const char* maintenance_unavailable = "UNAVAILABLE";
constexpr const char* maintenance_invalid = "NO VALID APPLICATION";
constexpr const char* maintenance_release = "RELEASE CONTROLS";
constexpr const char* maintenance_rom_title = "ROM DFU";
constexpr const char* maintenance_rom_question = "ENTER USB RECOVERY?";
constexpr const char* maintenance_rom_choice = ">ENTER BACK:CANCEL";
constexpr const char* maintenance_rom_help = "HOST TOOL REQUIRED";
constexpr const char* maintenance_back = "BACK:MAINTENANCE";
constexpr const char* maintenance_platform_error = "PLATFORM ERROR";
constexpr const char* maintenance_drive_title = "USB DRIVE";
constexpr const char* maintenance_drive_wait = "Waiting for USB key";
constexpr const char* maintenance_drive_help = "Eject in Windows";
constexpr const char* maintenance_drive_back = "then press BACK";
constexpr const char* maintenance_firmware_title = "FW FROM USB";
constexpr const char* maintenance_firmware_select = "ENC1: SELECT";
constexpr const char* maintenance_firmware_install = "PUSH INSTALL  BACK";
constexpr const char* maintenance_firmware_empty = "NO FIRMWARE FILES";
constexpr const char* maintenance_firmware_busy = "INSTALLING FIRMWARE";
constexpr const char* maintenance_firmware_error = "FIRMWARE ERROR";
constexpr uint32_t maintenance_reason_count = 14;
constexpr const char* maintenance_reasons[maintenance_reason_count] = {"VALID","FLASH READ FAILED","INVALID COMMIT","INVALID FORMAT","WRONG TARGET","WRONG LAYOUT","INVALID IDENTITY","RESERVED BYTES","INVALID LENGTH","EXECUTABLE RANGE","INVALID STACK","INVALID RESET","INVALID PADDING","DIGEST MISMATCH"};
}
#endif
