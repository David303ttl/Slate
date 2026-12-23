/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "saturating_counter.h"
#include "midi_capture.h"
#include "interrupts.h"
#include "spsc_cursor.h"
#define SLATE_MIDI_INITIAL_GENERATION UINT32_C(1)
#define SLATE_MIDI_INITIAL_RX_ENABLED UINT8_C(1)
_Static_assert((SLATE_MIDI_DIN_CAPACITY & (SLATE_MIDI_DIN_CAPACITY - 1U)) == 0U,
               "DIN capture capacity must be a power of two");
_Static_assert((SLATE_MIDI_USB_CAPACITY & (SLATE_MIDI_USB_CAPACITY - 1U)) == 0U,
               "USB capture capacity must be a power of two");
struct slate_midi_raw_port {
    struct slate_spsc_cursor cursor;
    struct slate_midi_capture_diagnostics diagnostics;
    uint8_t rx_enabled;
};
struct slate_midi_capture_state {
    struct slate_midi_capture din[SLATE_MIDI_DIN_CAPACITY];
    struct slate_midi_capture usb[SLATE_MIDI_USB_CAPACITY];
    struct slate_midi_raw_port ports[SLATE_MIDI_PORT_COUNT];
};
struct slate_midi_capture_state slate_midi_ingress;
struct slate_midi_capture_buffer { struct slate_midi_capture* records; uint32_t capacity; uint32_t index_mask; };
static struct slate_midi_capture_buffer capture_buffer(enum slate_midi_port port) {
    if (port == SLATE_MIDI_DIN) return (struct slate_midi_capture_buffer){slate_midi_ingress.din, SLATE_MIDI_DIN_CAPACITY, SLATE_MIDI_DIN_CAPACITY - 1U};
    return (struct slate_midi_capture_buffer){slate_midi_ingress.usb, SLATE_MIDI_USB_CAPACITY, SLATE_MIDI_USB_CAPACITY - 1U};
}
static int valid_port(enum slate_midi_port port) { return port == SLATE_MIDI_DIN || port == SLATE_MIDI_USB; }
static void store_record(const struct slate_midi_capture_buffer* buffer, uint32_t position,
                         const uint8_t* bytes, uint32_t byte_count, uint32_t now, uint32_t generation) {
    struct slate_midi_capture* item = &buffer->records[position & buffer->index_mask];
    item->capture_us = now;
    item->generation = generation;
    if (byte_count == sizeof(item->bytes)) {
        __builtin_memcpy(item->bytes, bytes, sizeof(item->bytes));
    } else {
        item->bytes[0] = bytes[0];
        for (uint32_t byte = 1; byte < sizeof(item->bytes); ++byte) item->bytes[byte] = 0;
    }
}
void slate_midi_capture_init(void) {
    const uint32_t mask = slate_platform_interrupt_save();
    for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
        slate_spsc_reset(&slate_midi_ingress.ports[port].cursor, 0);
        slate_midi_ingress.ports[port].diagnostics = (struct slate_midi_capture_diagnostics){.generation = SLATE_MIDI_INITIAL_GENERATION};
        slate_midi_ingress.ports[port].rx_enabled = SLATE_MIDI_INITIAL_RX_ENABLED;
    }
    slate_platform_interrupt_restore(mask);
}
static void advance_generation(struct slate_midi_raw_port* state) {
    if (state->diagnostics.generation == UINT32_MAX) state->diagnostics.disabled = 1;
    else ++state->diagnostics.generation;
}
void slate_midi_capture_reset(enum slate_midi_port port) {
    if (!valid_port(port)) return;
    const uint32_t mask = slate_platform_interrupt_save();
    advance_generation(&slate_midi_ingress.ports[port]);
    slate_platform_interrupt_restore(mask);
}
int slate_midi_capture_rx_enabled(enum slate_midi_port port) {
    return valid_port(port) && slate_midi_ingress.ports[port].rx_enabled != 0U;
}
int slate_midi_capture_set_rx_enabled(enum slate_midi_port port, int enabled) {
    if (!valid_port(port)) return 0;
    const uint32_t mask = slate_platform_interrupt_save();
    struct slate_midi_raw_port* state = &slate_midi_ingress.ports[port];
    const uint8_t requested = enabled != 0;
    if (state->rx_enabled != requested) {
        state->rx_enabled = requested;
        advance_generation(state);
        const struct slate_spsc_position position = slate_spsc_consumer(&state->cursor);
        slate_spsc_release(&state->cursor, position.write);
    }
    slate_platform_interrupt_restore(mask);
    return 1;
}
void slate_midi_capture_fault(enum slate_midi_port port) {
    if (!valid_port(port)) return;
    const uint32_t mask = slate_platform_interrupt_save();
    slate_midi_ingress.ports[port].diagnostics.faults = slate_saturating_increment(slate_midi_ingress.ports[port].diagnostics.faults);
    advance_generation(&slate_midi_ingress.ports[port]);
    slate_platform_interrupt_restore(mask);
}
static void capture(enum slate_midi_port port, const uint8_t* bytes, uint32_t record_count, uint32_t record_bytes, uint32_t now) {
    struct slate_midi_raw_port* state = &slate_midi_ingress.ports[port];
    if (state->diagnostics.disabled || record_count == 0U) return;
#if !defined(SLATE_TIMING)
    if (state->rx_enabled == 0U) return;
#endif
    const struct slate_midi_capture_buffer buffer = capture_buffer(port);
    const struct slate_spsc_position position = slate_spsc_producer(&state->cursor);
    const uint32_t write = position.write, read = position.read;
    const uint32_t occupied = write - read;
    const uint32_t available = buffer.capacity - occupied;
    const uint32_t accepted = record_count < available ? record_count : available;
    const uint32_t generation = state->diagnostics.generation;
    for (uint32_t record = 0; record < accepted; ++record) {
        const uint8_t* source = bytes + record * record_bytes;
        store_record(&buffer, write + record, source, record_bytes, now, generation);
    }
    if (accepted != 0U) {
        const uint32_t high_water = occupied + accepted;
        if (high_water > state->diagnostics.high_water) state->diagnostics.high_water = high_water;
        slate_spsc_publish(&state->cursor, write + accepted);
    }
    /* Foreground cannot release records during the producer IRQ; retain one reset per discarded record. */
    for (uint32_t record = accepted; record < record_count; ++record) {
        if (state->diagnostics.disabled) return;
        state->diagnostics.lost = slate_saturating_increment(state->diagnostics.lost);
        slate_midi_capture_reset(port);
    }
}
void slate_midi_capture_din(uint8_t byte, uint32_t capture_us) { capture(SLATE_MIDI_DIN, &byte, 1, 1, capture_us); }
void slate_midi_capture_usb(const uint8_t* packets, uint32_t packet_count, uint32_t notification_us) {
    if (packets != 0) capture(SLATE_MIDI_USB, packets, packet_count, SLATE_MIDI_USB_PACKET_BYTES, notification_us);
}
int slate_midi_capture_pop(enum slate_midi_port port, struct slate_midi_capture* item) {
    if (!valid_port(port) || item == 0) return 0;
    struct slate_midi_raw_port* state = &slate_midi_ingress.ports[port];
    const struct slate_spsc_position position = slate_spsc_consumer(&state->cursor);
    const uint32_t read = position.read, write = position.write;
    if (read == write) return 0;
    const struct slate_midi_capture_buffer buffer = capture_buffer(port);
    *item = buffer.records[read & buffer.index_mask];
    slate_spsc_release(&state->cursor, read + 1);
    return 1;
}
int slate_midi_capture_front_current(enum slate_midi_port port, uint32_t generation) {
    if (!valid_port(port)) return 0;
    const struct slate_spsc_position position = slate_spsc_consumer(&slate_midi_ingress.ports[port].cursor);
    if (position.read == position.write) return 0;
    const struct slate_midi_capture_buffer buffer = capture_buffer(port);
    return buffer.records[position.read & buffer.index_mask].generation == generation;
}
void slate_midi_capture_status(enum slate_midi_port port, struct slate_midi_capture_diagnostics* result) {
    if (!valid_port(port) || result == 0) return;
    const uint32_t mask = slate_platform_interrupt_save();
    *result = slate_midi_ingress.ports[port].diagnostics;
    slate_platform_interrupt_restore(mask);
}
int slate_midi_capture_epoch_snapshot(enum slate_midi_port port,
                                      struct slate_midi_capture_epoch* result) {
    if (!valid_port(port) || result == 0) return 0;
    const uint32_t mask = slate_platform_interrupt_save();
    const struct slate_midi_capture_diagnostics* const diagnostics =
        &slate_midi_ingress.ports[port].diagnostics;
    const uint32_t generation = diagnostics->generation;
    const uint32_t disabled = diagnostics->disabled;
    slate_platform_interrupt_restore(mask);
    result->generation = generation;
    result->disabled = disabled;
    return 1;
}
int slate_midi_capture_epoch_snapshots(
    struct slate_midi_capture_epoch result[SLATE_MIDI_PORT_COUNT]) {
    if (result == 0) return 0;
    const uint32_t mask = slate_platform_interrupt_save();
    for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
        const struct slate_midi_capture_diagnostics* const diagnostics =
            &slate_midi_ingress.ports[port].diagnostics;
        result[port].generation = diagnostics->generation;
        result[port].disabled = diagnostics->disabled;
    }
    slate_platform_interrupt_restore(mask);
    return 1;
}
#if defined(SLATE_MIDI_CAPTURE_TESTING)
int slate_midi_capture_test_seed_epoch(enum slate_midi_port port, uint32_t generation,
                                       uint32_t disabled) {
    if (!valid_port(port)) return 0;
    const uint32_t mask = slate_platform_interrupt_save();
    struct slate_midi_capture_diagnostics* const diagnostics =
        &slate_midi_ingress.ports[port].diagnostics;
    diagnostics->generation = generation;
    diagnostics->disabled = disabled != 0U;
    slate_platform_interrupt_restore(mask);
    return 1;
}
#endif
