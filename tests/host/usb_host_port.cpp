/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "platform_registers.h"
#include "usb_host_port.h"
#include <cassert>
#include <cstdio>
#include <deque>
#include <cstring>
#include <map>

namespace {
constexpr uint32_t hs_base = 0x40040000;
constexpr uint32_t core_config = hs_base + 0x00C;
constexpr uint32_t core_reset = hs_base + 0x010;
constexpr uint32_t core_irq = hs_base + 0x014;
constexpr uint32_t core_irq_mask = hs_base + 0x018;
constexpr uint32_t ahb_config = hs_base + 0x008;
constexpr uint32_t rx_status = hs_base + 0x020;
constexpr uint32_t tx_status = hs_base + 0x02C;
constexpr uint32_t port_status = hs_base + 0x440;
constexpr uint32_t channel = hs_base + 0x500;
constexpr uint32_t channel_irq = hs_base + 0x508;
constexpr uint32_t channel_size = hs_base + 0x510;
constexpr uint32_t fifo = hs_base + 0x1000;
constexpr uint32_t ahb_idle = 0x80000000;
constexpr uint32_t tx_flush_all = 0x420;
constexpr uint32_t rx_flush = 0x10;
constexpr uint32_t host_mode = 1;
constexpr uint32_t port_power = 0x1000;
constexpr uint32_t full_speed_link = 0x21005;
std::map<uint32_t, uint32_t> registers;
std::deque<uint32_t> rx_words;
// Remaining TX FIFO word writes before the mock reports a full request queue.
int tx_words_left = -1;

void start(uint32_t now) {
    registers.clear();
    slate_host_port_init(now);
    assert(registers[core_config] == 0x40);
    registers[core_reset] = ahb_idle;
    assert(!slate_host_port_step(now + 1).operational);
    assert(registers[core_reset] == (ahb_idle | 1));
    registers[core_reset] = ahb_idle;
    assert(!slate_host_port_step(now + 2).operational);
    assert((registers[core_config] & 0x20000040) == 0x20000040);
    assert(!slate_host_port_step(now + 50002).operational);
    assert(registers[core_reset] == ahb_idle);
}

// A late host-mode indication, including a wrap in the monotonic clock.
constexpr uint32_t start_us = UINT32_MAX - 70000;
constexpr struct slate_host_packet setup{19, 0, 0, 8, 8, SLATE_HOST_SETUP};
constexpr uint8_t bytes[]{0x80, 6, 0, 1, 0, 0, 8, 0};

void attach_full_speed_port() {
    start(start_us);
    registers[core_irq] = host_mode;
    assert(!slate_host_port_step(start_us + 130002).operational);
    assert(registers[core_reset] == tx_flush_all);
    registers[core_reset] = ahb_idle;
    assert(!slate_host_port_step(start_us + 130003).operational);
    assert(registers[core_reset] == rx_flush);
    registers[core_reset] = ahb_idle;
    assert(slate_host_port_step(start_us + 130004).operational);
    assert(registers[port_status] == port_power && registers[ahb_config] == 0x81);
    registers[core_irq] = host_mode;
    registers[port_status] = full_speed_link;
    const auto port = slate_host_port_step(start_us + 130005);
    assert(port.attached && port.full_speed_enabled && port.link == 1);
}

}

extern "C" volatile uint32_t* test_platform_register(uint32_t address) {
    if (address == rx_status) registers[core_irq] &= ~0x10u;
    if (address == fifo && rx_words.empty() && tx_words_left > 0 && --tx_words_left == 0) registers[tx_status] = 0;
    if (address == fifo && !rx_words.empty()) {
        registers[fifo] = rx_words.front();
        rx_words.pop_front();
    }
    return &registers[address];
}
extern "C" void slate_platform_synchronize(void) {}
extern "C" void OTG_HS_IRQHandler(void);


// The controller attaches once per boot, so its transfers share one bring-up.
SLATE_TEST(bring_up_and_transfers) {
    attach_full_speed_port();
    struct slate_host_completion completion{};

    registers[tx_status] = 0x40;
    assert(!slate_host_submit(&setup, bytes, nullptr));
    registers[tx_status] = 0x80001;
    assert(!slate_host_submit(&setup, bytes, nullptr));
    registers[tx_status] = 0x80040;
    assert(slate_host_submit(&setup, bytes, nullptr));
    assert(registers[channel_size] == 0x60080008 && registers[channel] == 0x80100008 &&
           registers[fifo] == 0x00080000);
    assert(!slate_host_submit(&setup, bytes, nullptr));
    registers[channel] = 0x00100008;
    registers[channel_size] = 0x20000008;
    registers[channel_irq] = 1;
    registers[core_irq] = host_mode | 0x02000000;
    OTG_HS_IRQHandler();
    registers[core_irq] = host_mode;
    slate_host_port_step(start_us + 130006);
    assert(slate_host_reap(&completion) && completion.actual == sizeof(bytes) &&
           completion.status == SLATE_HOST_ACK && completion.identity == setup.identity);

    const struct slate_host_packet input{20, 0, 0x80, 8, 8, SLATE_HOST_DATA1};
    uint8_t received[8]{};
    assert(!slate_host_submit(&input, nullptr, nullptr));
    assert(slate_host_submit(&input, nullptr, received));
    registers[channel] = 0x00108008;
    registers[rx_status] = 0x00040080;
    rx_words = {0x40000212, 0x00000000};
    registers[channel_irq] = 1;
    registers[core_irq] = host_mode | 0x02000010;
    OTG_HS_IRQHandler();
    assert(rx_words.empty());
    registers[core_irq] = host_mode;
    slate_host_port_step(start_us + 130007);
    const uint8_t expected[]{0x12, 2, 0, 0x40, 0, 0, 0, 0};
    assert(slate_host_reap(&completion) && completion.actual == sizeof(expected) &&
           completion.status == SLATE_HOST_ACK && completion.identity == input.identity &&
           std::memcmp(received, expected, sizeof(expected)) == 0);

    // OUT packets beyond the free request queue are fed from the TX-empty interrupt.
    uint8_t burst[4*SLATE_HOST_PACKET_BYTES]{};
    const struct slate_host_packet output{21, 1, 2, 64, sizeof(burst), SLATE_HOST_DATA0};
    registers[tx_status] = 0x40;
    assert(!slate_host_submit(&output, burst, nullptr));
    const struct slate_host_packet uneven{21, 1, 2, 64, sizeof(burst) - 1, SLATE_HOST_DATA0};
    registers[tx_status] = 0x40040;
    assert(!slate_host_submit(&uneven, burst, nullptr));
    registers[tx_status] = 0x40040;
    tx_words_left = 2 * 16;
    assert(slate_host_submit(&output, burst, nullptr));
    tx_words_left = -1;
    assert(registers[channel_size] == 0x200100 && (registers[core_irq_mask] & 0x20) != 0);
    registers[tx_status] = 0x40040;
    registers[core_irq] = host_mode | 0x20;
    OTG_HS_IRQHandler();
    assert((registers[core_irq_mask] & 0x20) == 0);
    registers[channel_irq] = 0x12;
    registers[channel_size] = 0x100100;
    registers[core_irq] = host_mode | 0x02000000;
    OTG_HS_IRQHandler();
    registers[core_irq] = host_mode;
    slate_host_port_step(start_us + 130008);
    assert(!slate_host_reap(&completion));
    registers[core_reset] = ahb_idle;
    slate_host_port_step(start_us + 130009);
    assert(slate_host_reap(&completion) && completion.status == SLATE_HOST_NAK &&
           completion.actual == 128 && completion.identity == output.identity);

    // IN transfers longer than the request queue land in the caller's buffer.
    constexpr unsigned stream_packets = 16;
    const struct slate_host_packet read_burst{22, 1, 0x81, 64, stream_packets * 64, SLATE_HOST_DATA0};
    uint8_t input_bytes[stream_packets * 64]{};
    for (unsigned packets : {2U, stream_packets}) {
        std::memset(input_bytes, 0, sizeof(input_bytes));
        assert(slate_host_submit(&read_burst, nullptr, input_bytes));
        assert(registers[channel_size] == ((stream_packets << 19) | stream_packets * 64));
        for (unsigned i = 0; i < packets; ++i) {
            registers[rx_status] = 0x00040400;
            rx_words.assign(16, 0x01010101U * (i + 1));
            registers[core_irq] = host_mode | 0x10;
            OTG_HS_IRQHandler();
            assert(rx_words.empty());
        }
        registers[channel_size] = (stream_packets - packets) << 19;
        registers[channel_irq] = packets == stream_packets ? 3 : 0x12;
        registers[core_irq] = host_mode | 0x02000000;
        OTG_HS_IRQHandler();
        registers[core_irq] = host_mode;
        slate_host_port_step(start_us + 130009);
        assert(slate_host_reap(&completion));
        assert(completion.actual == 64 * packets &&
               completion.status == (packets == stream_packets ? SLATE_HOST_ACK : SLATE_HOST_NAK));
        for (unsigned i = 0; i < sizeof(input_bytes); ++i) assert(input_bytes[i] == (i < completion.actual ? i / 64 + 1 : 0));
    }

    assert(slate_host_submit(&setup, bytes, nullptr));
    slate_host_cancel(start_us + 130010);
    assert(!slate_host_quiescent());
    assert((registers[channel] & 0xC0000000) == 0xC0000000);

    // A channel that never acknowledges halt is reclaimed only after an RCC reset.
    slate_host_port_step(start_us + 135010);
    assert(slate_host_quiescent());
}

SLATE_TEST(missing_host_mode_times_out) {
    start(1000);
    assert(!slate_host_port_step(501001).operational);
    assert(!slate_host_port_step(501002).operational);
    registers[core_irq] = host_mode;
    assert(!slate_host_port_step(502000).operational && registers[core_reset] == ahb_idle);
}
