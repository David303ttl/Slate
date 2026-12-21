/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "flash_program.h"
#include "clock_registers.h"
#include "interrupts.h"
#include "memory_layout.h"
#include "registers.h"
#include "section_memory.h"
#include "synchronization.h"
#include "time_units.h"
#include "usb_host_port.h"

/* STM32F405 single-bank Flash, 32-bit parallelism on the R5 3.3 V supply. */
#define FLASH_KEYR (SLATE_FLASH_ACCESS_CONTROL + UINT32_C(0x04))
#define FLASH_SR (SLATE_FLASH_ACCESS_CONTROL + UINT32_C(0x0c))
#define FLASH_CR (SLATE_FLASH_ACCESS_CONTROL + UINT32_C(0x10))
#define FLASH_KEY_FIRST UINT32_C(0x45670123)
#define FLASH_KEY_SECOND UINT32_C(0xcdef89ab)
#define FLASH_BUSY (UINT32_C(1) << 16)
#define FLASH_WRPERR (UINT32_C(1) << 4)
#define FLASH_PGAERR (UINT32_C(1) << 5)
#define FLASH_PGPERR (UINT32_C(1) << 6)
#define FLASH_PGSERR (UINT32_C(1) << 7)
#define FLASH_ERRORS (FLASH_WRPERR | FLASH_PGAERR | FLASH_PGPERR | FLASH_PGSERR)
#define FLASH_LOCK (UINT32_C(1) << 31)
#define FLASH_START (UINT32_C(1) << 16)
#define FLASH_PSIZE_WORD (UINT32_C(2) << 8)
#define FLASH_SECTOR_SHIFT 3
#define FLASH_ERASE_SECTOR (UINT32_C(1) << 1)
#define FLASH_PROGRAM UINT32_C(1)
#define FLASH_CACHE_ENABLE (UINT32_C(3) << 9)
#define FLASH_CACHE_RESET (UINT32_C(3) << 11)
#define FLASH_ERASE_METADATA_TIMEOUT_US (1200u * SLATE_MICROSECONDS_PER_MILLISECOND)
#define FLASH_ERASE_LARGE_TIMEOUT_US (2200u * SLATE_MICROSECONDS_PER_MILLISECOND)
#define FLASH_PROGRAM_TIMEOUT_US (200u)
#define FLASH_TIMER (SLATE_TIM2_BASE + SLATE_TIMER_COUNTER_OFFSET)

extern const uint8_t __flash_busy_load_start__[];
extern uint8_t __flash_busy_start__[], __flash_busy_end__[];

void slate_flash_init(void) {
    slate_copy_section(__flash_busy_start__, __flash_busy_end__, __flash_busy_load_start__);
    slate_platform_synchronize();
}

/* The launch, busy poll and reset execute entirely from SRAM1. */
__attribute__((section(".ramfunc.flash_busy"), noinline, noclone))
static bool flash_busy(uint32_t control, uint32_t address, uint32_t word, uint32_t timeout_us) {
    SLATE_REGISTER(FLASH_SR) = FLASH_ERRORS;
    const uint32_t start = SLATE_REGISTER(FLASH_TIMER);
    SLATE_REGISTER(FLASH_CR) = control;
    if (address) SLATE_REGISTER(address) = word;
    slate_platform_synchronize();
    uint32_t status;
    while (((status = SLATE_REGISTER(FLASH_SR)) & FLASH_BUSY) != 0) {
        if (SLATE_REGISTER(FLASH_TIMER) - start >= timeout_us) {
            SLATE_REGISTER(SLATE_SCB_AIRCR_ADDRESS) = SLATE_SYSTEM_RESET_VALUE;
            slate_platform_synchronize();
            for (;;) {}
        }
    }
    return (status & FLASH_ERRORS) == 0;
}
static bool flash_begin(uint32_t* mask) {
    if ((SLATE_REGISTER(FLASH_SR) & FLASH_BUSY) || !slate_host_quiescent()) return false;
    /* Keys written to an unlocked controller fault the bus and lock it until reset: the ROM loader can leave it unlocked. */
    if (SLATE_REGISTER(FLASH_CR) & FLASH_LOCK) {
        SLATE_REGISTER(FLASH_KEYR) = FLASH_KEY_FIRST;
        SLATE_REGISTER(FLASH_KEYR) = FLASH_KEY_SECOND;
        if (SLATE_REGISTER(FLASH_CR) & FLASH_LOCK) return false;
    }
    *mask = slate_platform_interrupt_save();
    return true;
}
static void flash_end(uint32_t mask) {
    SLATE_REGISTER(FLASH_CR) = FLASH_LOCK;
    slate_platform_interrupt_restore(mask);
}
static bool flash_word(uint32_t address, uint32_t word) {
    return flash_busy(FLASH_PSIZE_WORD | FLASH_PROGRAM, address, word, FLASH_PROGRAM_TIMEOUT_US);
}

bool slate_flash_erase(const slate_flash_region* region, uint32_t sector) {
    uint32_t mask;
    if (sector < region->first_sector || sector - region->first_sector >= region->sectors || !flash_begin(&mask))
        return false;
    const uint32_t timeout = sector < SLATE_LAYOUT_FLASH_SECTOR_GROUP_2_FIRST_SECTOR_INDEX
        ? FLASH_ERASE_METADATA_TIMEOUT_US : FLASH_ERASE_LARGE_TIMEOUT_US;
    const uint32_t control = FLASH_PSIZE_WORD | FLASH_ERASE_SECTOR | (sector << FLASH_SECTOR_SHIFT);
    SLATE_REGISTER(FLASH_CR) = control;
    const bool ok = flash_busy(control | FLASH_START, 0, 0, timeout);
    flash_end(mask);
    return ok;
}

bool slate_flash_contains(const slate_flash_region* region, uint32_t offset, uint32_t count) {
    return offset <= region->size && count <= region->size - offset;
}

bool slate_flash_program(const slate_flash_region* region, uint32_t offset, const uint8_t* bytes, uint32_t count) {
    uint32_t mask;
    if (!slate_flash_contains(region, offset, count) || !count ||
        offset % sizeof(uint32_t) || count % sizeof(uint32_t) || !flash_begin(&mask)) return false;
    bool ok = true;
    for (uint32_t i = 0; i < count && ok; i += sizeof(uint32_t)) {
        if (offset + i == region->commit_offset) continue;
        uint32_t word;
        __builtin_memcpy(&word, bytes + i, sizeof(word));
        if (word == UINT32_MAX) continue;
        ok = flash_word(region->start + offset + i, word);
    }
    flash_end(mask);
    return ok;
}

void slate_flash_sync(void) {
    const uint32_t access = SLATE_REGISTER(SLATE_FLASH_ACCESS_CONTROL);
    const uint32_t disabled = access & ~FLASH_CACHE_ENABLE;
    SLATE_REGISTER(SLATE_FLASH_ACCESS_CONTROL) = disabled;
    SLATE_REGISTER(SLATE_FLASH_ACCESS_CONTROL) = disabled | FLASH_CACHE_RESET;
    SLATE_REGISTER(SLATE_FLASH_ACCESS_CONTROL) = disabled;
    SLATE_REGISTER(SLATE_FLASH_ACCESS_CONTROL) = access;
    slate_platform_synchronize();
}

bool slate_flash_commit(const slate_flash_region* region) {
    const uint32_t address = region->start + region->commit_offset;
    uint32_t mask;
    if (SLATE_REGISTER(address) != UINT32_MAX || !flash_begin(&mask)) return false;
    const bool ok = flash_word(address, region->commit_word);
    slate_flash_sync();
    flash_end(mask);
    return ok && SLATE_REGISTER(address) == region->commit_word;
}
