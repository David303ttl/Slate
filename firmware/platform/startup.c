/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "image.h"
#include "section_memory.h"
#include "registers.h"
#include "fpu.h"
#include "stack_usage.h"

#include <stdint.h>

extern const uint8_t __slate_vector_start__[];
extern const uint8_t __data_load_start__[], __sram2_data_load_start__[], __ccm_data_load_start__[];
extern uint8_t __data_start__[], __data_end__[], __sram2_data_start__[], __sram2_data_end__[];
extern uint8_t __ccm_data_start__[], __ccm_data_end__[];
extern uint8_t __bss_start__[], __bss_end__[], __sram2_bss_start__[], __sram2_bss_end__[];
extern uint8_t __ccm_bss_start__[], __ccm_bss_end__[];

/* Application branch entry has no reset record to consume. Bootloader overrides. */
__attribute__((weak)) uint32_t slate_platform_boot_capture(void) { return 0; }

static void slate_platform_fpu_contract(void)
{
    uint32_t fpscr;
    __asm__ volatile ("vmrs %0, fpscr" : "=r" (fpscr));
    fpscr=slate_fpscr_apply_contract(fpscr);
    __asm__ volatile ("vmsr fpscr, %0" :: "r" (fpscr));
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
}

/* Hardware reset or image handoff supplies the initial MSP from the vectors. */
void Reset_Handler(void)
{
    __asm__ volatile ("cpsid i" ::: "memory");
    slate_platform_stack_usage_begin();
    const uint32_t boot_action=slate_platform_boot_capture();
    *(volatile uint32_t *)(uintptr_t)SLATE_VTOR_ADDRESS = (uint32_t)(uintptr_t)__slate_vector_start__;
    *(volatile uint32_t *)(uintptr_t)SLATE_CPACR_ADDRESS |= SLATE_FPU_FULL_ACCESS_MASK;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
    slate_platform_fpu_contract();
    slate_copy_section(__data_start__, __data_end__, __data_load_start__);
    slate_copy_section(__sram2_data_start__, __sram2_data_end__, __sram2_data_load_start__);
    slate_copy_section(__ccm_data_start__, __ccm_data_end__, __ccm_data_load_start__);
    slate_clear_section(__bss_start__, __bss_end__);
    slate_clear_section(__sram2_bss_start__, __sram2_bss_end__);
    slate_clear_section(__ccm_bss_start__, __ccm_bss_end__);
    slate_image_main(boot_action);
    slate_platform_halt();
}

void slate_platform_halt(void)
{
    __asm__ volatile ("cpsid i" ::: "memory");
    for (;;) {
        __asm__ volatile ("wfi" ::: "memory");
    }
}
