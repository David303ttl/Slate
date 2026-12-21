/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "reset_contract.h"
extern "C" int slate_reset_command_valid(uint32_t command) { return command==SLATE_RESET_MAINTENANCE || command==SLATE_RESET_ROM_DFU; }
extern "C" uint32_t slate_reset_classify(uint32_t causes,const slate_reset_record* r) {
 const uint32_t permitted=SLATE_RESET_CAUSE_SOFTWARE|SLATE_RESET_CAUSE_PIN;
 if(r==nullptr || (causes&SLATE_RESET_CAUSE_SOFTWARE)==0 || (causes&~permitted)!=0) return SLATE_RESET_NONE;
 const uint32_t command=r->words[SLATE_RESET_WORD_COMMAND];
 if(r->words[SLATE_RESET_WORD_MAGIC]!=SLATE_RESET_MAGIC || r->words[SLATE_RESET_WORD_MAGIC_COMPLEMENT]!=~SLATE_RESET_MAGIC || r->words[SLATE_RESET_WORD_COMMAND_COMPLEMENT]!=~command || !slate_reset_command_valid(command)) return SLATE_RESET_NONE;
 return command;
}
extern "C" int slate_reset_publish(uint32_t command,const slate_reset_writer* w) {
 if(!slate_reset_command_valid(command) || w==nullptr || w->write==nullptr || w->barrier==nullptr || w->reset==nullptr) return 0;
 w->write(w->context,SLATE_RESET_WORD_MAGIC,0);
 w->write(w->context,SLATE_RESET_WORD_COMMAND,command);
 w->write(w->context,SLATE_RESET_WORD_MAGIC_COMPLEMENT,~SLATE_RESET_MAGIC);
 w->write(w->context,SLATE_RESET_WORD_COMMAND_COMPLEMENT,~command);
 w->write(w->context,SLATE_RESET_WORD_MAGIC,SLATE_RESET_MAGIC);
 w->barrier(w->context);
 w->reset(w->context);
 return 1;
}
