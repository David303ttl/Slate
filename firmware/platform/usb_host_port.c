/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_host_port.h"
#include "board_pins.h"
#include "cycles.h"
#include "gpio.h"
#include "nvic.h"
#include "synchronization.h"
#include "timebase.h"
#include "timing.h"
#include "usb_fifo.h"

#define HS_BASE SLATE_USB_HOST_BASE
#define HS_REG(address) SLATE_REGISTER((address) - SLATE_USB_BASE + HS_BASE)
#define HS_CLOCK (UINT32_C(1) << 29)
#define HS_FORCE_HOST (UINT32_C(1) << 29)
#define HS_HOST_CONFIG SLATE_REGISTER(HS_BASE + UINT32_C(0x400))
#define HS_FRAME_INTERVAL SLATE_REGISTER(HS_BASE + UINT32_C(0x404))
#define HS_TX_STATUS SLATE_REGISTER(HS_BASE + UINT32_C(0x02C))
#define HS_PERIODIC_FIFO SLATE_REGISTER(HS_BASE + UINT32_C(0x100))
#define HS_CHANNEL_MASK SLATE_REGISTER(HS_BASE + UINT32_C(0x418))
#define HS_PORT SLATE_REGISTER(HS_BASE + UINT32_C(0x440))
#define HS_CHANNEL SLATE_REGISTER(HS_BASE + UINT32_C(0x500))
#define HS_CHANNEL_IRQ SLATE_REGISTER(HS_BASE + UINT32_C(0x508))
#define HS_CHANNEL_IRQ_MASK SLATE_REGISTER(HS_BASE + UINT32_C(0x50C))
#define HS_CHANNEL_SIZE SLATE_REGISTER(HS_BASE + UINT32_C(0x510))
#define HS_FIFO (HS_BASE + UINT32_C(0x1000))

enum {
    host_urgency = 3, rx_fifo_words = 256, tx_fifo_words = 256, periodic_fifo_words = 16,
    core_fifo_words = 1024, fs_clock_select = 1, fs_only = 1 << 2,
    fs_bit_clocks_per_frame = 48000, channel_zero = 1,
    port_connected = 1, port_connect_changed = 1 << 1, port_enabled = 1 << 2,
    port_enable_changed = 1 << 3, port_overcurrent_changed = 1 << 5,
    port_reset = 1 << 8, port_power = 1 << 12,
    port_speed_mask = 3 << 17, port_full_speed = 1 << 17,
    irq_tx_empty = 1 << 5, tx_empty_when_drained = 1 << 7, irq_port = 1 << 24, irq_channel = 1 << 25, irq_disconnect = 1 << 29,
    rx_in_data = 2, irq_rx_records = 4,
    endpoint_number_mask = 15, endpoint_in = 1 << 7, endpoint_shift = 11,
    direction_in = 1 << 15, bulk_type = 2 << 18, one_transaction = 1 << 20, address_shift = 22,
    pid_shift = 29, packet_count_shift = 19,
    packet_count_mask = 0x3FF << packet_count_shift,
    channel_complete = 1, channel_halted = 1 << 1, channel_stall = 1 << 3,
    channel_nak = 1 << 4, channel_errors = (1 << 2) | (1 << 6) | (15 << 7),
    tx_queue_space_shift = 16, tx_queue_space_mask = 0xFF
};
#define CHANNEL_DISABLE (UINT32_C(1) << 30)
#define CHANNEL_ENABLE (UINT32_C(1) << 31)
#define CHANNEL_EVENTS (channel_complete | channel_halted | channel_stall | channel_nak | channel_errors)
#define PORT_CHANGES (port_connect_changed | port_enable_changed | port_overcurrent_changed)
#define PORT_CONTROLS (port_reset | port_power)
#define HOST_IRQS (irq_port | irq_channel | irq_disconnect | SLATE_USB_IRQ_RX_FIFO)
#define HOST_HALT_US (UINT32_C(5) * SLATE_MICROSECONDS_PER_MILLISECOND)
#define HOST_MODE_DEADLINE_US (UINT32_C(500) * SLATE_MICROSECONDS_PER_MILLISECOND)
_Static_assert(rx_fifo_words + tx_fifo_words + periodic_fifo_words <= core_fifo_words, "host FIFO capacity");
_Static_assert(tx_fifo_words * SLATE_USB_WORD_BYTES >= SLATE_HOST_PACKET_BYTES, "host TX packet");

enum controller_state { wait_ahb, wait_reset, wait_mode, wait_tx_flush, wait_rx_flush, running, failed };
enum packet_state { idle, active, stopping, halted, flushing, complete };
struct slate_host_controller_state {
    uint32_t link;
    uint32_t controller_started_us;
    uint32_t cancel_started_us;
    uint32_t identity;
    uint32_t events;
    enum controller_state controller;
    enum packet_state packet;
    uint32_t channel;
    const uint8_t* out;
    uint8_t* destination;
    uint16_t actual;
    uint16_t length;
    uint16_t packets;
    uint16_t queued;
    uint16_t fed;
    uint8_t max_packet;
    bool attached;
    bool in;
    bool received;
    bool short_packet;
    bool invalid;
    bool cancelled;
    bool channel_stopped;
#if defined(SLATE_TIMING)
    enum controller_state fault_phase;
#endif
};
struct slate_host_controller_state slate_host_controller;

static void lock_host(void) {
    slate_nvic_disable(SLATE_IRQ_OTG_HS);
    slate_platform_synchronize();
}
static void unlock_host(void) {
    if (slate_host_controller.controller == running) {
        slate_platform_synchronize();
        slate_nvic_enable(SLATE_IRQ_OTG_HS);
    }
}
static void start_controller(uint32_t now_us) {
    SLATE_REGISTER(SLATE_RCC_AHB1_RESET) |= HS_CLOCK;
    (void)SLATE_REGISTER(SLATE_RCC_AHB1_RESET);
    SLATE_REGISTER(SLATE_RCC_AHB1_RESET) &= ~HS_CLOCK;
    (void)SLATE_REGISTER(SLATE_RCC_AHB1_RESET);
    slate_nvic_clear_pending(SLATE_IRQ_OTG_HS);
    slate_host_controller.packet = idle;
    slate_host_controller.controller = wait_ahb;
    slate_host_controller.controller_started_us = now_us;
    HS_REG(SLATE_USB_GUSBCFG) = SLATE_USB_FS_PHY_SELECT;
}
void slate_host_port_init(uint32_t now_us) {
    lock_host();
    slate_gpio_enable_ports(SLATE_GPIOB_CLOCK_ENABLE | HS_CLOCK);
    slate_gpio_configure(SLATE_GPIOB_BASE, SLATE_USB_HOST_GPIO_DM_PIN, SLATE_GPIO_ALTERNATE_MODE,
                         SLATE_GPIO_FAST_SPEED, SLATE_USB_HOST_GPIO_ALTERNATE_FUNCTION);
    slate_gpio_configure(SLATE_GPIOB_BASE, SLATE_USB_HOST_GPIO_DP_PIN, SLATE_GPIO_ALTERNATE_MODE,
                         SLATE_GPIO_FAST_SPEED, SLATE_USB_HOST_GPIO_ALTERNATE_FUNCTION);
    slate_nvic_set_priority(SLATE_IRQ_OTG_HS, host_urgency);
    start_controller(now_us);
}
static void controller_transition(enum controller_state state, uint32_t now_us) {
    slate_host_controller.controller = state;
    slate_host_controller.controller_started_us = now_us;
}
static void controller_fault(void) {
#if defined(SLATE_TIMING)
    slate_host_controller.fault_phase = slate_host_controller.controller;
#endif
    slate_host_controller.controller = failed;
}
static void advance_controller(uint32_t now_us) {
    const uint32_t elapsed = now_us - slate_host_controller.controller_started_us;
    switch (slate_host_controller.controller) {
    case wait_ahb:
        if (elapsed < SLATE_USB_RESET_SETTLE_US) return;
        if ((HS_REG(SLATE_USB_GRSTCTL) & SLATE_USB_AHB_IDLE) == 0) break;
        HS_REG(SLATE_USB_GRSTCTL) |= SLATE_USB_CORE_RESET;
        controller_transition(wait_reset, now_us);
        return;
    case wait_reset:
        if (elapsed < SLATE_USB_RESET_SETTLE_US) return;
        if ((HS_REG(SLATE_USB_GRSTCTL) & SLATE_USB_CORE_RESET) != 0) break;
        HS_REG(SLATE_USB_PCGCCTL) = 0;
        HS_REG(SLATE_USB_GCCFG) = SLATE_USB_PHY_NO_VBUS_SENSE;
        HS_REG(SLATE_USB_GUSBCFG) = SLATE_USB_FS_PHY_SELECT | HS_FORCE_HOST |
                        (SLATE_USB_FS_TURNAROUND_PHY_CYCLES << SLATE_USB_TURNAROUND_SHIFT);
        controller_transition(wait_mode, now_us);
        return;
    case wait_mode:
        if (elapsed < SLATE_USB_MODE_SETTLE_US) return;
        if ((HS_REG(SLATE_USB_GINTSTS) & SLATE_USB_CURRENT_MODE_HOST) == 0) {
            if (elapsed >= HOST_MODE_DEADLINE_US) controller_fault();
            return;
        }
        HS_HOST_CONFIG = fs_clock_select | fs_only;
        HS_FRAME_INTERVAL = fs_bit_clocks_per_frame;
        HS_REG(SLATE_USB_GRXFSIZ) = rx_fifo_words;
        HS_REG(SLATE_USB_TX0FSIZ) = ((uint32_t)tx_fifo_words << SLATE_USB_FIFO_DEPTH_SHIFT) | rx_fifo_words;
        HS_PERIODIC_FIFO = ((uint32_t)periodic_fifo_words << SLATE_USB_FIFO_DEPTH_SHIFT) |
                           (rx_fifo_words + tx_fifo_words);
        HS_REG(SLATE_USB_GRSTCTL) = SLATE_USB_TX_FLUSH | SLATE_USB_TX_FLUSH_ALL;
        controller_transition(wait_tx_flush, now_us);
        return;
    case wait_tx_flush:
        if ((HS_REG(SLATE_USB_GRSTCTL) & SLATE_USB_TX_FLUSH) != 0) break;
        HS_REG(SLATE_USB_GRSTCTL) = SLATE_USB_RX_FLUSH;
        controller_transition(wait_rx_flush, now_us);
        return;
    case wait_rx_flush:
        if ((HS_REG(SLATE_USB_GRSTCTL) & SLATE_USB_RX_FLUSH) != 0) break;
        HS_CHANNEL_IRQ = CHANNEL_EVENTS;
        HS_CHANNEL_IRQ_MASK = CHANNEL_EVENTS;
        HS_CHANNEL_MASK = channel_zero;
        HS_REG(SLATE_USB_GINTSTS) = UINT32_MAX;
        HS_PORT = port_power;
        HS_REG(SLATE_USB_GINTMSK) = HOST_IRQS;
        /* TX-empty fires only once the FIFO drains, so the request queue has room to feed. A
         * half-empty level stays asserted while the queue is full and starves the foreground. */
        HS_REG(SLATE_USB_GAHBCFG) = SLATE_USB_GLOBAL_INTERRUPT | tx_empty_when_drained;
        slate_host_controller.controller = running;
        return;
    default:
        return;
    }
    if (elapsed >= SLATE_USB_STAGE_DEADLINE_US) controller_fault();
}
static void observe_port(uint32_t port, bool disconnect) {
    const bool attached = (port & port_connected) != 0;
    if (slate_host_controller.attached != attached || (attached && disconnect)) ++slate_host_controller.link;
    slate_host_controller.attached = attached;
}
static void request_halt(void) {
    HS_REG(SLATE_USB_GINTMSK) &= ~(uint32_t)irq_tx_empty;
    if (slate_host_controller.channel_stopped) return;
    const uint32_t channel = HS_CHANNEL;
    if ((channel & CHANNEL_ENABLE) == 0) {
        slate_host_controller.channel_stopped = true;
    } else if (((HS_TX_STATUS >> tx_queue_space_shift) & tx_queue_space_mask) != 0) {
        HS_CHANNEL = channel | CHANNEL_DISABLE | CHANNEL_ENABLE;
        slate_host_controller.packet = stopping;
    }
}
static enum slate_host_packet_status packet_status(void) {
    if (slate_host_controller.invalid || (slate_host_controller.events & channel_errors) != 0) return SLATE_HOST_ERROR;
    if ((slate_host_controller.events & channel_stall) != 0) return SLATE_HOST_STALL;
    if ((slate_host_controller.events & channel_complete) != 0) {
        /* Slave-mode OUT completion is counted in packets; XFRSIZ retains its programmed value. */
        if (slate_host_controller.in ? slate_host_controller.received &&
            (slate_host_controller.short_packet || slate_host_controller.actual >= slate_host_controller.length) :
            (HS_CHANNEL_SIZE & packet_count_mask) == 0)
            return SLATE_HOST_ACK;
        return SLATE_HOST_ERROR;
    }
    return (slate_host_controller.events & channel_nak) != 0 ? SLATE_HOST_NAK : SLATE_HOST_ERROR;
}
static void advance_packet(uint32_t now_us) {
    if (slate_host_controller.packet == active &&
        (slate_host_controller.cancelled || slate_host_controller.events != 0)) request_halt();
    if ((slate_host_controller.packet == active || slate_host_controller.packet == stopping) && slate_host_controller.channel_stopped &&
        (HS_REG(SLATE_USB_GINTSTS) & SLATE_USB_IRQ_RX_FIFO) == 0)
        slate_host_controller.packet = halted;
    if (slate_host_controller.packet == halted) {
        /* An unsuccessful OUT may still have bytes queued in the nonperiodic FIFO. */
        if (!slate_host_controller.in && (slate_host_controller.cancelled || packet_status() != SLATE_HOST_ACK)) {
            HS_REG(SLATE_USB_GRSTCTL) = SLATE_USB_TX_FLUSH;
            slate_host_controller.packet = flushing;
            if (!slate_host_controller.cancelled) slate_host_controller.cancel_started_us = now_us;
        } else {
            slate_host_controller.packet = slate_host_controller.cancelled ? idle : complete;
        }
    } else if (slate_host_controller.packet == flushing && (HS_REG(SLATE_USB_GRSTCTL) & SLATE_USB_TX_FLUSH) == 0) {
        slate_host_controller.packet = slate_host_controller.cancelled ? idle : complete;
    }
    if ((slate_host_controller.cancelled && slate_host_controller.packet != idle) || slate_host_controller.packet == flushing) {
        if (now_us - slate_host_controller.cancel_started_us >= HOST_HALT_US) start_controller(now_us);
    }
}
struct slate_host_port slate_host_port_step(uint32_t now_us) {
    lock_host();
    advance_controller(now_us);
    uint32_t port = 0;
    if (slate_host_controller.controller == running) {
        port = HS_PORT;
        observe_port(port, false);
        advance_packet(now_us);
    }
    const struct slate_host_port result = {
        slate_host_controller.link, slate_host_controller.attached,
        (port & (port_enabled | port_speed_mask)) == (port_enabled | port_full_speed),
        slate_host_controller.controller == running
    };
    unlock_host();
    return result;
}
bool slate_host_link_current(uint32_t link) {
    lock_host();
    const bool current = slate_host_controller.controller == running && slate_host_controller.link == link &&
        (HS_PORT & (port_connected | port_connect_changed)) == port_connected &&
        (HS_REG(SLATE_USB_GINTSTS) & irq_disconnect) == 0;
    unlock_host();
    return current;
}
void slate_host_port_reset(bool asserted) {
    lock_host();
    if (slate_host_controller.controller == running && slate_host_controller.packet == idle) HS_PORT = port_power | (asserted ? port_reset : 0);
    unlock_host();
}
static uint32_t words(uint32_t bytes) { return (bytes + SLATE_USB_WORD_BYTES - 1) / SLATE_USB_WORD_BYTES; }
static void feed_out(void) {
    while (slate_host_controller.fed < slate_host_controller.length) {
        const uint32_t remaining = (uint32_t)slate_host_controller.length - slate_host_controller.fed;
        const uint32_t bytes = remaining < slate_host_controller.max_packet ? remaining : slate_host_controller.max_packet;
        const uint32_t status = HS_TX_STATUS;
        if (((status >> tx_queue_space_shift) & tx_queue_space_mask) == 0 ||
            (status & SLATE_USB_FIFO_SPACE_MASK) < words(bytes)) break;
        slate_usb_fifo_write(HS_FIFO, slate_host_controller.out + slate_host_controller.fed, bytes);
        slate_host_controller.fed = (uint16_t)(slate_host_controller.fed + bytes);
    }
    if (slate_host_controller.fed == slate_host_controller.length) HS_REG(SLATE_USB_GINTMSK) &= ~(uint32_t)irq_tx_empty;
    else HS_REG(SLATE_USB_GINTMSK) |= irq_tx_empty;
}
static bool streaming(void) {
    return slate_host_controller.packet == active && slate_host_controller.events == 0 && !slate_host_controller.cancelled;
}
bool slate_host_submit(const struct slate_host_packet* packet, const uint8_t* out, uint8_t* destination) {
    if (!packet->max_packet || packet->max_packet > SLATE_HOST_PACKET_BYTES) return false;
    const uint32_t packets = packet->length <= packet->max_packet ? 1U :
        (packet->length + packet->max_packet - 1U) / packet->max_packet;
    const bool in = (packet->endpoint & endpoint_in) != 0;
    if (packets > SLATE_HOST_TRANSFER_PACKETS_MAX ||
        (packets > 1 && ((packet->endpoint & endpoint_number_mask) == 0 ||
                         packet->length != packets * packet->max_packet)) ||
        (in ? destination == 0 : packet->length != 0 && out == 0)) return false;
    lock_host();
    const uint32_t first_words = in ? 0 : words(packet->length < packet->max_packet ? packet->length : packet->max_packet);
    const uint32_t tx_status = slate_host_controller.controller == running ? HS_TX_STATUS : 0;
    const uint32_t queue_space = (tx_status >> tx_queue_space_shift) & tx_queue_space_mask;
    const bool admitted = slate_host_controller.controller == running && slate_host_controller.packet == idle &&
        (HS_PORT & (port_enabled | port_connected)) == (port_enabled | port_connected) &&
        queue_space != 0 && (tx_status & SLATE_USB_FIFO_SPACE_MASK) >= first_words;
    if (admitted) {
        const uint32_t ep = packet->endpoint & endpoint_number_mask;
        slate_host_controller.identity = packet->identity;
        slate_host_controller.in = in;
        slate_host_controller.length = packet->length;
        slate_host_controller.packets = (uint16_t)packets;
        slate_host_controller.max_packet = packet->max_packet;
        slate_host_controller.out = out;
        slate_host_controller.destination = destination;
        slate_host_controller.fed = 0;
        slate_host_controller.actual = 0;
        slate_host_controller.events = 0;
        slate_host_controller.received = false;
        slate_host_controller.short_packet = false;
        slate_host_controller.invalid = false;
        slate_host_controller.cancelled = false;
        slate_host_controller.channel_stopped = false;
        slate_host_controller.packet = active;
        HS_CHANNEL_IRQ = CHANNEL_EVENTS;
        HS_CHANNEL_SIZE = ((uint32_t)packet->pid << pid_shift) | (packets << packet_count_shift) |
                          (in ? packets * packet->max_packet : packet->length);
        slate_host_controller.channel = CHANNEL_ENABLE | one_transaction | ((uint32_t)packet->address << address_shift) |
                     (ep == 0 ? 0 : bulk_type) | (in ? direction_in : 0) |
                     (ep << endpoint_shift) | packet->max_packet;
        /* Each CHENA write queues one IN token; receive_packet tops the queue up per packet.
         * OUT requests are queued by the FIFO writes. */
        /* IN tokens leave one request slot free so a halt can always be queued. */
        const uint32_t tokens = queue_space > 1 ? queue_space - 1 : 1U;
        slate_host_controller.queued = (uint16_t)(in ? (packets < tokens ? packets : tokens) : 1U);
        for (uint32_t token = 0; token < slate_host_controller.queued; ++token) HS_CHANNEL = slate_host_controller.channel;
        if (!in) feed_out();
    }
    unlock_host();
    return admitted;
}
bool slate_host_reap(struct slate_host_completion* result) {
    lock_host();
    const bool ready = slate_host_controller.packet == complete;
    if (ready) {
        *result = (struct slate_host_completion){slate_host_controller.identity, packet_status(), slate_host_controller.actual};
        if (!slate_host_controller.in) {
            const uint32_t remaining = (HS_CHANNEL_SIZE & packet_count_mask) >> packet_count_shift;
            if (result->status == SLATE_HOST_ACK) result->actual = slate_host_controller.length;
            else if (remaining > slate_host_controller.packets) result->status = SLATE_HOST_ERROR;
            else if (slate_host_controller.packets > 1)
                result->actual = (uint16_t)((slate_host_controller.packets - remaining) * slate_host_controller.max_packet);
        }
        slate_host_controller.packet = idle;
    }
    unlock_host();
    return ready;
}
void slate_host_cancel(uint32_t now_us) {
    lock_host();
    if (slate_host_controller.packet == complete) slate_host_controller.packet = idle;
    if (slate_host_controller.packet != idle && !slate_host_controller.cancelled) {
        slate_host_controller.cancelled = true;
        slate_host_controller.cancel_started_us = now_us;
        if (slate_host_controller.packet == active) request_halt();
    }
    unlock_host();
}
bool slate_host_quiescent(void) {
    lock_host();
    const bool result = slate_host_controller.packet == idle;
    unlock_host();
    return result;
}
#if defined(SLATE_TIMING)
void slate_host_debug_snapshot(struct slate_host_debug* result) {
    lock_host();
    const uint32_t irq = HS_REG(SLATE_USB_GINTSTS);
    const bool host_mode = (irq & SLATE_USB_CURRENT_MODE_HOST) != 0;
    *result = (struct slate_host_debug){
        slate_host_controller.controller, slate_host_controller.fault_phase, host_mode ? HS_PORT : 0,
        HS_REG(SLATE_USB_GRSTCTL), irq, HS_REG(SLATE_USB_GUSBCFG), HS_REG(SLATE_USB_GCCFG),
        SLATE_REGISTER(SLATE_RCC_AHB1_ENABLE), SLATE_REGISTER(SLATE_GPIOB_BASE + SLATE_GPIO_MODE_OFFSET),
        SLATE_REGISTER(SLATE_GPIOB_BASE + SLATE_GPIO_ALTERNATE_HIGH_OFFSET),
        SLATE_REGISTER(SLATE_GPIOB_BASE + SLATE_GPIO_INPUT_OFFSET), slate_host_controller.events,
        host_mode ? HS_CHANNEL_SIZE : 0
    };
    unlock_host();
}
#endif
static void receive_packet(void) {
    const uint32_t status = HS_REG(SLATE_USB_GRXSTSP);
    const uint32_t kind = (status >> SLATE_USB_RX_STATUS_SHIFT) & SLATE_USB_RX_STATUS_MASK;
    if (kind != rx_in_data) return;
    const uint32_t count = (status >> SLATE_USB_RX_BYTES_SHIFT) & SLATE_USB_RX_BYTES_MASK;
    if (count > SLATE_HOST_PACKET_BYTES) {
        /* Keep the malformed entry fenced until the foreground resets the core. */
        HS_REG(SLATE_USB_GINTMSK) &= ~SLATE_USB_IRQ_RX_FIFO;
        slate_host_controller.invalid = true;
        return;
    }
    if (slate_host_controller.cancelled || slate_host_controller.packet == idle) {
        uint8_t discarded[SLATE_HOST_PACKET_BYTES];
        slate_usb_fifo_read_at(HS_FIFO, discarded, count);
        return;
    }
    if (!slate_host_controller.in || slate_host_controller.short_packet ||
        (slate_host_controller.received && slate_host_controller.actual >= slate_host_controller.length) ||
        count > slate_host_controller.max_packet ||
        slate_host_controller.actual + count > (uint32_t)slate_host_controller.packets * slate_host_controller.max_packet ||
        (status & SLATE_USB_RX_ENDPOINT_MASK) != 0) slate_host_controller.invalid = true;
    if (slate_host_controller.invalid) {
        uint8_t discarded[SLATE_HOST_PACKET_BYTES];
        slate_usb_fifo_read_at(HS_FIFO, discarded, count);
    } else {
        slate_usb_fifo_read_at(HS_FIFO, slate_host_controller.destination + slate_host_controller.actual, count);
        slate_host_controller.actual = (uint16_t)(slate_host_controller.actual + count);
    }
    slate_host_controller.short_packet = count < slate_host_controller.max_packet;
    slate_host_controller.received = true;
    if (!slate_host_controller.short_packet && slate_host_controller.queued < slate_host_controller.packets && streaming()) {
        HS_CHANNEL = slate_host_controller.channel;
        ++slate_host_controller.queued;
    }
}
void OTG_HS_IRQHandler(void) {
#if defined(SLATE_TIMING)
    const uint32_t start = slate_platform_cycles_now();
#endif
    const uint32_t pending = HS_REG(SLATE_USB_GINTSTS) & HS_REG(SLATE_USB_GINTMSK);
    if ((pending & (irq_port | irq_disconnect)) != 0) {
        const uint32_t port = HS_PORT;
        observe_port(port, (pending & irq_disconnect) != 0);
        HS_PORT = (port & PORT_CONTROLS) | (port & PORT_CHANGES);
        HS_REG(SLATE_USB_GINTSTS) = pending & irq_disconnect;
    }
    for (unsigned record = 0; record < irq_rx_records &&
         (HS_REG(SLATE_USB_GINTSTS) & HS_REG(SLATE_USB_GINTMSK) & SLATE_USB_IRQ_RX_FIFO) != 0; ++record)
        receive_packet();
    if ((pending & irq_tx_empty) != 0) {
        if (!slate_host_controller.in && streaming()) feed_out();
        else HS_REG(SLATE_USB_GINTMSK) &= ~(uint32_t)irq_tx_empty;
    }
    if ((pending & irq_channel) != 0) {
        const uint32_t events = HS_CHANNEL_IRQ & CHANNEL_EVENTS;
        HS_CHANNEL_IRQ = events;
        slate_host_controller.events |= events;
        if ((events & channel_halted) != 0) slate_host_controller.channel_stopped = true;
        if (slate_host_controller.packet == active) request_halt();
    }
#if defined(SLATE_TIMING)
    slate_timing_record_host_irq(start, slate_platform_cycles_now());
#endif
}
