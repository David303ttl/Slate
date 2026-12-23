/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MIDI_CAPTURE_H
#define SLATE_MIDI_CAPTURE_H
#include <stdint.h>
#define SLATE_MIDI_CAPTURE_SIZE_BYTES UINT32_C(12)
#define SLATE_MIDI_DIN_CAPACITY UINT32_C(128)
#define SLATE_MIDI_USB_CAPACITY UINT32_C(128)
#define SLATE_MIDI_USB_PACKET_BYTES UINT32_C(4)
#define SLATE_MIDI_USB_PAYLOAD_BYTES (SLATE_MIDI_USB_PACKET_BYTES - 1)
#include "midi_port.h"
struct slate_midi_capture { uint32_t capture_us; uint32_t generation; uint8_t bytes[SLATE_MIDI_USB_PACKET_BYTES]; };
struct slate_midi_capture_diagnostics { uint32_t generation; uint32_t lost; uint32_t faults; uint32_t disabled; uint32_t high_water; };
struct slate_midi_capture_epoch { uint32_t generation; uint32_t disabled; };
#ifdef __cplusplus
extern "C" {
#endif
void slate_midi_capture_init(void);
void slate_midi_capture_din(uint8_t byte, uint32_t capture_us);
void slate_midi_capture_usb(const uint8_t* packets, uint32_t packet_count, uint32_t notification_us);
void slate_midi_capture_reset(enum slate_midi_port port);
int slate_midi_capture_rx_enabled(enum slate_midi_port port);
int slate_midi_capture_set_rx_enabled(enum slate_midi_port port, int enabled);
void slate_midi_capture_fault(enum slate_midi_port port);
int slate_midi_capture_pop(enum slate_midi_port port, struct slate_midi_capture* item);
int slate_midi_capture_front_current(enum slate_midi_port port, uint32_t generation);
void slate_midi_capture_status(enum slate_midi_port port, struct slate_midi_capture_diagnostics* result);
int slate_midi_capture_epoch_snapshot(enum slate_midi_port port,
                                      struct slate_midi_capture_epoch* result);
int slate_midi_capture_epoch_snapshots(
    struct slate_midi_capture_epoch result[SLATE_MIDI_PORT_COUNT]);
#if defined(SLATE_MIDI_CAPTURE_TESTING)
int slate_midi_capture_test_seed_epoch(enum slate_midi_port port, uint32_t generation,
                                       uint32_t disabled);
#endif
#ifdef __cplusplus
}
static_assert(sizeof(slate_midi_capture) == SLATE_MIDI_CAPTURE_SIZE_BYTES, "MIDI capture ABI size");
#else
_Static_assert(sizeof(struct slate_midi_capture) == SLATE_MIDI_CAPTURE_SIZE_BYTES, "MIDI capture ABI size");
#endif
#endif
