/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_USB_HOST_PORT_H
#define SLATE_USB_HOST_PORT_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { SLATE_HOST_PACKET_BYTES = 64, SLATE_HOST_TRANSFER_PACKETS_MAX = 1023 };
enum slate_host_pid { SLATE_HOST_DATA0 = 0, SLATE_HOST_DATA1 = 2, SLATE_HOST_SETUP = 3 };
enum slate_host_packet_status { SLATE_HOST_ACK, SLATE_HOST_NAK, SLATE_HOST_STALL, SLATE_HOST_ERROR };

struct slate_host_port {
    uint32_t link;
    bool attached;
    bool full_speed_enabled;
    bool operational;
};
struct slate_host_packet {
    uint32_t identity;
    uint8_t address;
    uint8_t endpoint;
    uint8_t max_packet;
    uint16_t length;
    enum slate_host_pid pid;
};
struct slate_host_completion {
    uint32_t identity;
    enum slate_host_packet_status status;
    uint16_t actual;
};

void slate_host_port_init(uint32_t now_us);
struct slate_host_port slate_host_port_step(uint32_t now_us);
bool slate_host_link_current(uint32_t link);
void slate_host_port_reset(bool asserted);
/* A multi-packet transfer uses a nonzero endpoint and whole packets. OUT bytes and the IN
 * destination (packets * max_packet bytes) stay owned by the channel until reap or cancel. */
bool slate_host_submit(const struct slate_host_packet* packet, const uint8_t* out, uint8_t* in);
bool slate_host_reap(struct slate_host_completion* result);
void slate_host_cancel(uint32_t now_us);
bool slate_host_quiescent(void);

#if defined(SLATE_TIMING)
struct slate_host_debug {
    uint32_t controller;
    uint32_t fault_phase;
    uint32_t port;
    uint32_t reset;
    uint32_t irq;
    uint32_t core_config;
    uint32_t phy_config;
    uint32_t clock_enable;
    uint32_t pin_mode;
    uint32_t pin_alternate;
    uint32_t pin_input;
    uint32_t channel_events;
    uint32_t channel_size;
};
void slate_host_debug_snapshot(struct slate_host_debug* result);
#endif

#ifdef __cplusplus
}
#endif
#endif
