/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "transfer.h"
#include "registers.h"
#include "memory_layout.h"
#include "image.h"
static void write_register(void* context,uint32_t address,uint32_t value) { (void)context; SLATE_REGISTER(address)=value; }
/* No compiler-generated frame and no stack access after MSP changes. */
__attribute__((naked,noreturn)) static void branch_to_image(uint32_t stack __attribute__((unused)),uint32_t reset __attribute__((unused))) {
 __asm__ volatile(
  "movs r2, #0\n\t"
  "msr basepri, r2\n\t"
  "msr faultmask, r2\n\t"
  "msr control, r2\n\t"
  "isb\n\t"
  "ldr r3, =slate_platform_halt\n\t"
  "mov lr, r3\n\t"
  "msr msp, r0\n\t"
  "dsb\n\t"
  "isb\n\t"
  "msr primask, r2\n\t"
  "bx r1\n\t");
}
static void transfer(uint32_t vectors,uint32_t stack,uint32_t reset) {
 const struct slate_transfer_writer writer={0,write_register};
 __asm__ volatile("cpsid i" ::: "memory");
 slate_transfer_cleanup(&writer,vectors);
 __asm__ volatile("dsb\n\tisb" ::: "memory");
 branch_to_image(stack,reset);
}
void slate_platform_transfer(uint32_t stack,uint32_t reset) { transfer(SLATE_LAYOUT_APPLICATION_VECTOR_TABLE_ADDRESS,stack,reset); slate_platform_halt(); }
void slate_platform_rom_dfu(void) {
 // Only called during reset capture, before normal clock/peripheral setup.
 SLATE_REGISTER(SLATE_RCC_APB2_ENABLE)|=SLATE_RCC_SYSCFG_ENABLE;
 (void)SLATE_REGISTER(SLATE_RCC_APB2_ENABLE);
 SLATE_REGISTER(SLATE_SYSCFG_MEMORY_MODE_ADDRESS)=SLATE_SYSCFG_SYSTEM_MEMORY_MODE;
 __asm__ volatile("dsb\n\tisb" ::: "memory");
 const uint32_t stack=SLATE_REGISTER(SLATE_ROM_VECTOR_ADDRESS);
 const uint32_t reset=SLATE_REGISTER(SLATE_ROM_VECTOR_ADDRESS+sizeof(uint32_t));
 transfer(SLATE_ROM_VECTOR_ADDRESS,stack,reset);
 slate_platform_halt();
}
