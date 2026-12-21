/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "bounded_queue.h"
#include "platform_registers.h"
#include "nvic.h"
#include "register_wait.h"
#include "fpu.h"
#include <cassert>
#include <cstdint>

namespace {
volatile uint32_t nvic_enable[SLATE_NVIC_BANK_COUNT];
volatile uint32_t nvic_disable[SLATE_NVIC_BANK_COUNT];
volatile uint32_t nvic_pending[SLATE_NVIC_BANK_COUNT];
volatile uint32_t nvic_priority[SLATE_NVIC_BANK_COUNT * SLATE_NVIC_BANK_BITS / sizeof(uint32_t)];
volatile uint32_t wait_register;
uint32_t wait_reads;
constexpr uint32_t wait_address = UINT32_C(0x40001000);
}

extern "C" volatile uint32_t* test_platform_register(uint32_t address) {
    if (address >= SLATE_NVIC_SET_ENABLE_ADDRESS &&
        address < SLATE_NVIC_SET_ENABLE_ADDRESS + sizeof(nvic_enable))
        return &nvic_enable[(address - SLATE_NVIC_SET_ENABLE_ADDRESS) / sizeof(uint32_t)];
    if (address >= SLATE_NVIC_CLEAR_ENABLE_ADDRESS &&
        address < SLATE_NVIC_CLEAR_ENABLE_ADDRESS + sizeof(nvic_disable))
        return &nvic_disable[(address - SLATE_NVIC_CLEAR_ENABLE_ADDRESS) / sizeof(uint32_t)];
    if (address >= SLATE_NVIC_CLEAR_PENDING_ADDRESS &&
        address < SLATE_NVIC_CLEAR_PENDING_ADDRESS + sizeof(nvic_pending))
        return &nvic_pending[(address - SLATE_NVIC_CLEAR_PENDING_ADDRESS) / sizeof(uint32_t)];
    if (address >= SLATE_NVIC_PRIORITY_ADDRESS &&
        address < SLATE_NVIC_PRIORITY_ADDRESS + sizeof(nvic_priority))
        return &nvic_priority[(address - SLATE_NVIC_PRIORITY_ADDRESS) / sizeof(uint32_t)];
    if (address == wait_address) {
        ++wait_reads;
        return &wait_register;
    }
    assert(false);
    return &wait_register;
}

SLATE_TEST(fpscr_contract_preserves_status_bits) {
    assert(slate_fpscr_apply_contract(0) == SLATE_FPSCR_REQUIRED_CONTROL);
    const uint32_t unrelated_status = UINT32_C(0x8000001F);
    const uint32_t all_control_modes = SLATE_FPSCR_CONTROL_MASK;
    assert(slate_fpscr_apply_contract(unrelated_status | all_control_modes) ==
           (unrelated_status | SLATE_FPSCR_REQUIRED_CONTROL));
}

SLATE_TEST(bounded_queue_order_and_capacity) {
    slate::BoundedQueue<uint32_t, 4> queue;
    assert(queue.empty() && queue.size() == 0 && queue.front() == nullptr);
    for (uint32_t value = 10; value < 14; ++value) assert(queue.try_push(value));
    assert(queue.full() && !queue.try_push(14));
    assert(queue.front() != nullptr && *queue.front() == 10);
    uint32_t value = 0;
    assert(queue.try_pop(value) && value == 10);
    assert(queue.try_push(14));
    assert(queue.front() != nullptr && *queue.front() == 11);
    assert(queue.try_pop(value) && value == 11);
    queue.clear();
    assert(queue.empty() && queue.front() == nullptr);
    assert(queue.try_push(15) && *queue.front() == 15);
}

SLATE_TEST(nvic_banks_bits_and_priorities) {
    assert(slate_nvic_bank_offset(SLATE_IRQ_USART3) == sizeof(uint32_t));
    assert(slate_nvic_bit(SLATE_IRQ_USART3) == (UINT32_C(1) << 7));
    assert(slate_nvic_bank_offset(SLATE_IRQ_OTG_FS) == 2 * sizeof(uint32_t));
    assert(slate_nvic_bit(SLATE_IRQ_OTG_FS) == (UINT32_C(1) << 3));
    slate_nvic_enable(SLATE_IRQ_USART3);
    slate_nvic_disable(SLATE_IRQ_OTG_FS);
    slate_nvic_clear_pending(SLATE_IRQ_OTG_FS);
    assert(nvic_enable[1] == (UINT32_C(1) << 7));
    assert(nvic_disable[2] == (UINT32_C(1) << 3));
    assert(nvic_pending[2] == (UINT32_C(1) << 3));
    nvic_priority[SLATE_IRQ_USART3 / 4] = UINT32_C(0xA1B2C3D4);
    slate_nvic_set_priority(SLATE_IRQ_USART3, 1);
    assert(nvic_priority[SLATE_IRQ_USART3 / 4] == UINT32_C(0x10B2C3D4));
    nvic_priority[SLATE_IRQ_OTG_FS / 4] = UINT32_C(0xAABBCCDD);
    slate_nvic_set_priority(SLATE_IRQ_OTG_FS, 2);
    assert(nvic_priority[SLATE_IRQ_OTG_FS / 4] == UINT32_C(0x20BBCCDD));
    constexpr uint32_t slot_zero_irq = 36;
    nvic_priority[slot_zero_irq / 4] = UINT32_C(0xA1B2C3D4);
    slate_nvic_set_priority(slot_zero_irq, UINT32_C(16));
    assert(nvic_priority[slot_zero_irq / 4] == UINT32_C(0xA1B2C300));
}

SLATE_TEST(register_wait_bounds_reads) {
    wait_reads = 0;
    wait_register = UINT32_C(0x2);
    assert(!slate_register_wait(wait_address, UINT32_C(0x1), UINT32_C(0x1), 0));
    assert(wait_reads == 0);
    assert(slate_register_wait(wait_address, UINT32_C(0x2), UINT32_C(0x2), 3));
    assert(wait_reads == 1);
    wait_register = 0;
    assert(!slate_register_wait(wait_address, UINT32_C(0x1), UINT32_C(0x1), 3));
    assert(wait_reads == 4);
}
