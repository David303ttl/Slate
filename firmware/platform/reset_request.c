/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "recovery.h"
#include "registers.h"
#include "memory_layout.h"
#include "reset_contract.h"
#include "image.h"
_Static_assert(sizeof(struct slate_reset_record)==SLATE_LAYOUT_RESET_REQUEST_SIZE_BYTES,"reset record reservation");
static void write_word(void* context,uint32_t index,uint32_t value) {
 (void)context;
 volatile uint32_t* words=(volatile uint32_t*)(uintptr_t)SLATE_LAYOUT_RESET_REQUEST_START_ADDRESS;
 words[index]=value;
}
static void complete_writes(void* context) { (void)context; __asm__ volatile("dsb" ::: "memory"); }
static __attribute__((noreturn)) void reset_mcu(void* context) {
 (void)context;
 SLATE_REGISTER(SLATE_SCB_AIRCR_ADDRESS)=SLATE_SYSTEM_RESET_VALUE;
 __asm__ volatile("dsb" ::: "memory");
 slate_platform_halt();
}
void slate_platform_reset(void) {
 __asm__ volatile("cpsid i" ::: "memory");
 reset_mcu(0);
}
int slate_platform_request_reset(uint32_t command) {
 if(!slate_reset_command_valid(command)) return 0;
 const struct slate_reset_writer writer={0,write_word,complete_writes,reset_mcu};
 __asm__ volatile("cpsid i" ::: "memory");
 return slate_reset_publish(command,&writer);
}
