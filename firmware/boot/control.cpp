/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "control.h"
#include "reset_contract.h"
namespace slate {
BootDecision select_boot(uint32_t reset_action,bool held,bool platform_ok,const ImageReader& reader,ImageWorkspace& workspace) {
 if(reset_action==SLATE_RESET_ROM_DFU) return {BootAction::rom_dfu,{ImageReason::read_failure,{0,0}}};
 const ImageAdmission image=admit_image(reader,workspace);
 const bool maintenance=reset_action==SLATE_RESET_MAINTENANCE || held || !platform_ok || image.reason!=ImageReason::valid;
 return {maintenance?BootAction::maintenance:BootAction::application,image};
}
MenuResult process_menu(MaintenanceState& state,const MenuInput& input,const ImageReader& reader,ImageWorkspace& workspace) {
 const MenuResult stay={BootAction::maintenance,{0,0}};
 if(state.suppress) { if(input.released) state.suppress=false;return stay; }
 if(input.back) {state.view=MaintenanceView::list;state.unavailable=false;return stay;}
 if(state.view==MaintenanceView::notice) return stay;
 if(state.view==MaintenanceView::confirmation) {
  if(input.confirm) return {BootAction::rom_dfu,{0,0}};
  return stay;
 }
 if(input.browse>0) state.selected=(state.selected+1)%maintenance_action_count;
 if(input.browse<0) state.selected=state.selected==0?maintenance_action_count-1:state.selected-1;
 if(!input.confirm) return stay;
 const auto& item=maintenance_items[state.selected];
 if(!item.available) {state.unavailable=true;state.view=MaintenanceView::notice;return stay;}
 if(item.confirmation) {state.view=MaintenanceView::confirmation;return stay;}
 if(item.action==MaintenanceAction::usb_drive) {
  if(state.platform_ok) return {BootAction::usb_drive,{0,0}};
  state.view=MaintenanceView::notice;
 }
 if(item.action==MaintenanceAction::firmware_update) {
  if(state.platform_ok) return {BootAction::firmware_update,{0,0}};
  state.view=MaintenanceView::notice;
 }
 if(item.action==MaintenanceAction::boot_synth) {
  const auto image=admit_image(reader,workspace);state.reason=image.reason;
  if(image.reason==ImageReason::valid && state.platform_ok) return {BootAction::application,image.transfer};
  state.view=MaintenanceView::notice;
 }
 return stay;
}
}
