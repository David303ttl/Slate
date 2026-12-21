/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "recovery.h"
#include "registers.h"
#include "memory_layout.h"
#include "reset_contract.h"
#include "transfer.h"
#include "synchronization.h"
static volatile uint32_t slate_saved_reset_flags __attribute__((section(".noinit"), used));

uint32_t slate_platform_saved_reset_flags(void) { return slate_saved_reset_flags; }

uint32_t slate_platform_boot_capture(void) {
 const uint32_t raw=SLATE_REGISTER(SLATE_RCC_CSR);
 slate_saved_reset_flags=raw;
 struct slate_reset_record snapshot;
 for(uint32_t i=0;i<SLATE_RESET_WORD_COUNT;++i) snapshot.words[i]=SLATE_REGISTER(SLATE_LAYOUT_RESET_REQUEST_START_ADDRESS+i*sizeof(uint32_t));
 for(uint32_t i=0;i<SLATE_RESET_WORD_COUNT;++i) SLATE_REGISTER(SLATE_LAYOUT_RESET_REQUEST_START_ADDRESS+i*sizeof(uint32_t))=0;
 SLATE_REGISTER(SLATE_RCC_CSR)|=SLATE_RCC_CLEAR_RESET_FLAGS;
 slate_platform_synchronize();
 uint32_t causes=0;
 if(raw&SLATE_RCC_SOFTWARE_RESET) causes|=SLATE_RESET_CAUSE_SOFTWARE;
 if(raw&SLATE_RCC_PIN_RESET) causes|=SLATE_RESET_CAUSE_PIN;
 if(raw&(SLATE_RCC_BROWNOUT_RESET|SLATE_RCC_POWER_RESET)) causes|=SLATE_RESET_CAUSE_POWER;
 if(raw&(SLATE_RCC_INDEPENDENT_WATCHDOG_RESET|SLATE_RCC_WINDOW_WATCHDOG_RESET)) causes|=SLATE_RESET_CAUSE_WATCHDOG;
 if(raw&SLATE_RCC_LOW_POWER_RESET) causes|=SLATE_RESET_CAUSE_LOW_POWER;
 const uint32_t action=slate_reset_classify(causes,&snapshot);
 if(action==SLATE_RESET_ROM_DFU) slate_platform_rom_dfu();
 return action;
}
