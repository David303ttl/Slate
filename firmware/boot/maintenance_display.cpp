/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "control.h"
#include "display_text.h"
namespace slate {
namespace {
constexpr uint32_t title_row=0, first_row=1, second_row=2, last_row=3;
}
void render_maintenance(const MaintenanceState& state,char (&cells)[SLATE_DISPLAY_COLUMNS*SLATE_DISPLAY_ROWS]) {
 for(char& cell:cells) cell=' ';
 if(state.suppress) {slate::write_display_row(cells,title_row,maintenance_title);slate::write_display_row(cells,first_row,maintenance_release);return;}
 if(state.view==MaintenanceView::confirmation) {
  slate::write_display_row(cells,title_row,maintenance_rom_title);slate::write_display_row(cells,first_row,maintenance_rom_question);
  slate::write_display_row(cells,second_row,maintenance_rom_choice);slate::write_display_row(cells,last_row,maintenance_rom_help);return;
 }
 const bool valid=state.reason==ImageReason::valid;
 slate::write_display_row(cells,title_row,valid?maintenance_title:maintenance_recovery);
 if(state.view==MaintenanceView::notice) {
  const uint32_t reason=static_cast<uint32_t>(state.reason);
  slate::write_display_row(cells,first_row,state.unavailable?maintenance_unavailable:(!state.platform_ok?maintenance_platform_error:maintenance_invalid));
  if(!state.unavailable && reason<maintenance_reason_count) slate::write_display_row(cells,second_row,maintenance_reasons[reason]);
  slate::write_display_row(cells,last_row,maintenance_back);return;
 }
 for(uint32_t row=first_row;row<SLATE_DISPLAY_ROWS;++row) {
  const uint32_t index=(state.selected+row-first_row)%maintenance_action_count;
  cells[row*SLATE_DISPLAY_COLUMNS]=row==first_row?'>':' ';
  const auto& item=maintenance_items[index];
  const bool available=item.available && (item.action!=MaintenanceAction::boot_synth || (valid && state.platform_ok));
  slate::write_display_row(cells,row,available?item.label:item.unavailable_label,1);
 }
 if(!valid) slate::write_display_row(cells,last_row,maintenance_reasons[static_cast<uint32_t>(state.reason)]);
 if(!state.platform_ok) slate::write_display_row(cells,last_row,maintenance_platform_error);
}
}
