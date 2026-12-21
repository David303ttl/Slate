/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "panel_input.h"
#include "entry_timing.h"
namespace slate {
bool sample_entry(const EntryInput& input,bool& held) {
 held=false;
 if(input.sample==nullptr || input.time==nullptr || input.wait==nullptr) return false;
 bool all_held=true;
 const uint32_t start=input.time(input.context);
 for(uint32_t sample_index=0;sample_index<=SLATE_ENTRY_WINDOW_MS/SLATE_PANEL_SCAN_MS;++sample_index) {
  slate_panel_state sample={};
  if(!input.sample(input.context,sample)) return false;
  all_held=all_held && sample.back!=0;
  if(sample_index==SLATE_ENTRY_WINDOW_MS/SLATE_PANEL_SCAN_MS) break;
  const uint32_t target=(sample_index+1)*SLATE_PANEL_SCAN_MS*SLATE_MICROSECONDS_PER_MILLISECOND;
  const uint32_t elapsed=input.time(input.context)-start;
  if(elapsed>target) return false;
  if(elapsed<target && !input.wait(input.context,target-elapsed)) return false;
 }
 if(input.time(input.context)-start<SLATE_ENTRY_WINDOW_MS*SLATE_MICROSECONDS_PER_MILLISECOND) return false;
 held=all_held;
 return true;
}
void initialize_input(PanelInput& input,const slate_panel_state& sample,uint32_t now) {
 input.back={sample.back!=0,sample.back!=0,now};input.push={sample.push!=0,sample.push!=0,now};
 input.encoder=sample.encoder&encoder_phase_mask;input.edges=0;
}
MenuInput scan_input(PanelInput& input,const slate_panel_state& sample,uint32_t now) {
 MenuInput result={0,false,false,false};
 result.back=debounce_button(input.back,sample.back!=0,now,SLATE_BUTTON_DEBOUNCE_MS*SLATE_MICROSECONDS_PER_MILLISECOND) && input.back.stable;
 result.confirm=debounce_button(input.push,sample.push!=0,now,SLATE_BUTTON_DEBOUNCE_MS*SLATE_MICROSECONDS_PER_MILLISECOND) && input.push.stable;
 result.released=!sample.back && !sample.push && !input.back.stable && !input.push.stable && now-input.back.changed_us>=SLATE_BUTTON_DEBOUNCE_MS*SLATE_MICROSECONDS_PER_MILLISECOND && now-input.push.changed_us>=SLATE_BUTTON_DEBOUNCE_MS*SLATE_MICROSECONDS_PER_MILLISECOND;
 result.browse=decode_encoder(input.encoder,input.edges,sample.encoder).detent;
 return result;
}
}
