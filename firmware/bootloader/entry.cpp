/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "clock.h"
#include "panel.h"
#include "timebase.h"
#include "diagnostics.h"
#include "platform_adapters.h"
#include "maintenance_runtime.h"
#include "image.h"
#include "control.h"
#include "recovery.h"
#include "reset_contract.h"
#include "stack_usage.h"
#include "transfer.h"
using namespace slate::boot_platform;
extern "C" void slate_image_main(uint32_t boot_action) {
 slate_diagnostics.boot_application_route=SLATE_BOOT_APPLICATION_ROUTE_UNSET;
 slate_diagnostics.boot_reset_flags=slate_platform_saved_reset_flags();
 if(boot_action==SLATE_RESET_ROM_DFU) slate_platform_rom_dfu();
 if(!slate_platform_early_panel()) fail_platform();
 bool held=false;
 const slate::EntryInput entry={nullptr,panel_sample,time_us,wait_us};
 const uint32_t panel_start_us=slate_platform_time_us();
 if(!slate::sample_entry(entry,held)) fail_platform();
 slate_diagnostics.boot_panel_sample_us=slate_platform_time_us()-panel_start_us;
 const bool clock_ok=slate_platform_clock()!=0;
 if(!clock_ok) slate_diagnostics.platform_error=1;
 const slate::ImageReader reader={nullptr,read_flash};
 slate::ImageWorkspace workspace;
 const uint32_t admission_start_us=slate_platform_time_us();
 const auto decision=slate::select_boot(boot_action,held,clock_ok,reader,workspace);
 slate_diagnostics.boot_application_admission_us=slate_platform_time_us()-admission_start_us;
 if(decision.action==slate::BootAction::application) {
  slate_diagnostics.boot_application_route=boot_action==SLATE_RESET_NONE
      ? SLATE_BOOT_APPLICATION_ROUTE_AUTOMATIC : SLATE_BOOT_APPLICATION_ROUTE_UNSET;
  slate_diagnostics.stack_high_water_bytes=slate_platform_stack_usage_bytes();
  slate_platform_transfer(decision.image.transfer.stack,decision.image.transfer.reset);
 }
 slate::run_maintenance(clock_ok,decision.image.reason,reader,workspace);
}
