/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "maintenance_runtime.h"
#include "platform_adapters.h"
#include "display.h"
#include "entry_timing.h"
#include "stack_usage.h"
#include "transfer.h"
#include "recovery.h"
#include "reset_contract.h"
#include "usb_drive.h"
#include "maintenance_picker.h"
#include "usb_device.h"
#include "display_text.h"
#include "interrupts.h"
using namespace slate::boot_platform;
namespace slate::boot_platform {
UsbMsc fitted_key{};
UsbDrive drive{};
MaintenanceFiles maintenance_files{};
}
namespace {
void show_drive(bool connected) {
 char cells[SLATE_DISPLAY_COLUMNS*SLATE_DISPLAY_ROWS];
 for(char& c:cells) c=' ';
 slate::write_display_row(cells,0,slate::maintenance_drive_title);
 slate::write_display_row(cells,1,connected?slate::maintenance_drive_help:slate::maintenance_drive_wait);
 constexpr uint32_t back_row=2;
 slate::write_display_row(cells,back_row,connected?slate::maintenance_drive_back:slate::maintenance_back);
 if(!slate_platform_display_write(cells,sizeof(cells))) fail_platform();
}
[[noreturn]] void run_drive(slate::PanelInput& input) {
 using Connection=slate::UsbDrive::Connection;
 show_drive(false);
 slate_host_port_init(slate_platform_time_us());
 slate_platform_interrupt_enable();
 uint32_t panel_time=slate_platform_time_us();
 auto connection=Connection::waiting;
 for(;;) {
  const uint32_t now=slate_platform_time_us();
  fitted_key.step(now);
  const auto next=drive.step(fitted_key,now);
  if(next==Connection::failed) fail_platform();
  if(next!=connection) show_drive(true);
  connection=next;
  if(now-panel_time>=SLATE_PANEL_SCAN_MS*SLATE_MICROSECONDS_PER_MILLISECOND) {
   panel_time=now;
   slate_panel_state raw={};
   if(!slate_platform_panel_sample(&raw)) fail_platform();
   if(slate::scan_input(input,raw,now).back) break;
  }
 }
 const uint32_t exit_started_us=slate_platform_time_us();
 for(uint32_t now=exit_started_us; !drive.ready_to_leave(fitted_key,now-exit_started_us);
     now=slate_platform_time_us()) {
  fitted_key.step(now);
  if(connection==Connection::connected) slate_platform_usb_service();
 }
 (void)slate_platform_request_reset(SLATE_RESET_MAINTENANCE);
 fail_platform();
}
}
[[noreturn]] void slate::run_maintenance(bool platform_ok, ImageReason reason, const ImageReader& reader, ImageWorkspace& workspace) {
 if(!slate_platform_display_init()) fail_platform();
 slate::MaintenanceState state={0,slate::MaintenanceView::list,true,platform_ok,reason,false};
 slate_panel_state raw={};
 if(!slate_platform_panel_sample(&raw)) fail_platform();
 slate::PanelInput input;
 slate::initialize_input(input,raw,slate_platform_time_us());
 char cells[SLATE_DISPLAY_COLUMNS*SLATE_DISPLAY_ROWS];
 slate::render_maintenance(state,cells);
 if(!slate_platform_display_write(cells,sizeof(cells))) fail_platform();
 uint32_t last_stack_sample_us=slate_platform_time_us();
 for(;;) {
  if(!slate_platform_wait_us(SLATE_PANEL_SCAN_MS*SLATE_MICROSECONDS_PER_MILLISECOND) || !slate_platform_panel_sample(&raw)) fail_platform();
  const auto event=slate::scan_input(input,raw,slate_platform_time_us());
  const auto previous=state;
  const auto result=slate::process_menu(state,event,reader,workspace);
  if(previous.suppress && !state.suppress) slate::initialize_input(input,raw,slate_platform_time_us());
  const uint32_t stack_sample_time_us=slate_platform_time_us();
  if(result.action==slate::BootAction::application
      || (uint32_t)(stack_sample_time_us-last_stack_sample_us)>=SLATE_STACK_USAGE_SAMPLE_INTERVAL_US) {
   slate_diagnostics.stack_high_water_bytes=slate_platform_stack_usage_bytes();
   last_stack_sample_us=stack_sample_time_us;
  }
  if(result.action==slate::BootAction::application) {
   slate_diagnostics.boot_application_route=SLATE_BOOT_APPLICATION_ROUTE_MAINTENANCE_MENU;
   slate_platform_transfer(result.transfer.stack,result.transfer.reset);
  }
  if(result.action==slate::BootAction::usb_drive) run_drive(input);
  if(result.action==slate::BootAction::firmware_update)
   run_maintenance_picker(maintenance_files,fitted_key,input,reader,workspace);
  if(result.action==slate::BootAction::rom_dfu) { (void)slate_platform_request_reset(SLATE_RESET_ROM_DFU);fail_platform(); }
  if(state.selected!=previous.selected || state.view!=previous.view || state.suppress!=previous.suppress || state.reason!=previous.reason || state.unavailable!=previous.unavailable) {
   slate::render_maintenance(state,cells);
   if(!slate_platform_display_write(cells,sizeof(cells))) fail_platform();
  }
 }
}
