/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "transfer.h"
#include "registers.h"
#include "memory_layout.h"
void slate_transfer_cleanup(const struct slate_transfer_writer* w,uint32_t vectors) {
 w->write(w->context,SLATE_TIM2_BASE,0);
 w->write(w->context,SLATE_SYSTICK_CONTROL_ADDRESS,0);
 w->write(w->context,SLATE_SYSTICK_RELOAD_ADDRESS,0);
 w->write(w->context,SLATE_SYSTICK_CURRENT_ADDRESS,0);
 for(uint32_t bank=0;bank<SLATE_NVIC_BANK_COUNT;++bank) {
  w->write(w->context,SLATE_NVIC_CLEAR_ENABLE_ADDRESS+bank*sizeof(uint32_t),UINT32_MAX);
  w->write(w->context,SLATE_NVIC_CLEAR_PENDING_ADDRESS+bank*sizeof(uint32_t),UINT32_MAX);
 }
 w->write(w->context,SLATE_SCB_INTERRUPT_STATE_ADDRESS,SLATE_SCB_CLEAR_PENDING_SYSTEM_MASK);
 w->write(w->context,SLATE_VTOR_ADDRESS,vectors);
}
