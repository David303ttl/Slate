/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_USB_DEVICE_H
#define SLATE_USB_DEVICE_H
#include <stdint.h>
#define SLATE_USB_EP0_PACKET_BYTES UINT32_C(64)
#define SLATE_USB_BULK_MAX_PACKET_BYTES SLATE_USB_EP0_PACKET_BYTES
#if defined(SLATE_USB_STORAGE_DEVICE)
#define SLATE_USB_DRIVE_IN_BURST_BYTES (UINT32_C(4) * SLATE_USB_BULK_MAX_PACKET_BYTES)
#endif
#define SLATE_USB_SETUP_BYTES UINT32_C(8)
#define SLATE_USB_REQUEST_TYPE_OFFSET UINT32_C(0)
#define SLATE_USB_REQUEST_CODE_OFFSET UINT32_C(1)
#define SLATE_USB_REQUEST_VALUE_OFFSET UINT32_C(2)
#define SLATE_USB_REQUEST_INDEX_OFFSET UINT32_C(4)
#define SLATE_USB_REQUEST_LENGTH_OFFSET UINT32_C(6)
/* pid.codes private-test IDs are shared, not universally unique. Never use on
 * redistributed, manufactured or sold devices. https://pid.codes/1209/0002/ */
enum {
#if defined(SLATE_USB_STORAGE_DEVICE)
    SLATE_USB_INTERFACE_COUNT=1, SLATE_USB_TEST_PID=0x0002
#else
    SLATE_USB_MIDI_CONTROL_INTERFACE=0, SLATE_USB_MIDI_INTERFACE=1,
    SLATE_USB_MIDI_INTERFACE_COUNT=SLATE_USB_MIDI_INTERFACE+1,
    SLATE_USB_AUDIO_CONTROL_INTERFACE=SLATE_USB_MIDI_INTERFACE_COUNT,
    SLATE_USB_AUDIO_INTERFACE=SLATE_USB_AUDIO_CONTROL_INTERFACE+1,
    SLATE_USB_INTERFACE_COUNT=SLATE_USB_AUDIO_INTERFACE+1, SLATE_USB_TEST_PID=0x0001
#endif
};
#define SLATE_USB_CONFIGURATION UINT32_C(1)
#define SLATE_USB_DIRECTION_IN UINT32_C(0x80)
#define SLATE_USB_BITS_PER_BYTE UINT32_C(8)
#define SLATE_USB_BULK_ENDPOINT_NUMBER UINT32_C(1)
#define SLATE_USB_BULK_OUT SLATE_USB_BULK_ENDPOINT_NUMBER
#define SLATE_USB_BULK_IN (SLATE_USB_DIRECTION_IN | SLATE_USB_BULK_ENDPOINT_NUMBER)
#define SLATE_USB_AUDIO_ENDPOINT_NUMBER UINT32_C(2)
#define SLATE_USB_AUDIO_IN (SLATE_USB_DIRECTION_IN | SLATE_USB_AUDIO_ENDPOINT_NUMBER)
#define SLATE_USB_TEST_VID UINT32_C(0x1209)
#if !defined(SLATE_USB_STORAGE_DEVICE)
#define SLATE_USB_AUDIO_INPUT_TERMINAL_ID UINT32_C(1)
#define SLATE_USB_AUDIO_OUTPUT_TERMINAL_ID UINT32_C(2)
#define SLATE_USB_AUDIO_CLOCK_ID UINT32_C(3)
#endif
enum slate_usb_control_action {
    SLATE_USB_ACTION_NONE = 0,
    SLATE_USB_ACTION_ADDRESS = 1,
    SLATE_USB_ACTION_CONFIGURATION = 2,
    SLATE_USB_ACTION_HALT = 3,
    SLATE_USB_ACTION_CLEAR_HALT = 4,
    SLATE_USB_ACTION_STORAGE_RESET,
    SLATE_USB_ACTION_AUDIO_ALTERNATE
};
struct slate_usb_control_state {
    uint8_t address;
    uint8_t configuration;
    uint8_t halt_in;
    uint8_t halt_out;
#if !defined(SLATE_USB_STORAGE_DEVICE)
    uint8_t audio_alternate;
    uint8_t audio_enabled;
#endif
    uint8_t scratch[SLATE_USB_EP0_PACKET_BYTES];
};
struct slate_usb_control_response {
    const uint8_t* bytes;
    uint16_t length;
    uint16_t requested_length;
    uint8_t direction_in;
    uint8_t action;
    uint8_t value;
    uint8_t endpoint;
};
enum slate_usb_transfer_stage {
 SLATE_USB_TRANSFER_IDLE = 0,
 SLATE_USB_TRANSFER_STOP = 1,
 SLATE_USB_TRANSFER_FLUSH = 2,
 SLATE_USB_TRANSFER_SEND = 3,
 SLATE_USB_TRANSFER_IN = 4,
 SLATE_USB_TRANSFER_OUT = 5,
 SLATE_USB_TRANSFER_RESET = 6
};
enum slate_usb_fault_site {
 SLATE_USB_FAULT_NONE = 0,
 SLATE_USB_FAULT_INITIALIZATION,
 SLATE_USB_FAULT_RESET_FLUSH,
 SLATE_USB_FAULT_ENUMERATION,
 SLATE_USB_FAULT_SPEED,
 SLATE_USB_FAULT_CONTROL,
 SLATE_USB_FAULT_BULK,
 SLATE_USB_FAULT_RECEIVE
};
struct slate_usb_diagnostics {
 uint32_t resets;
 uint32_t faults;
 uint32_t setup_replacements;
 uint32_t configured;
 uint32_t setups;
 uint32_t in_completions;
 uint32_t control_stage;
 uint32_t request;
 uint32_t value;
 uint32_t last_fault;
};
#ifdef __cplusplus
extern "C" {
#endif
void slate_usb_control_reset(struct slate_usb_control_state* state);
int slate_usb_control_request(struct slate_usb_control_state* state, const uint8_t* setup, struct slate_usb_control_response* response);
void slate_usb_control_commit(struct slate_usb_control_state* state, const struct slate_usb_control_response* response);
#if defined(SLATE_USB_STORAGE_DEVICE)
const uint8_t* slate_usb_descriptor(uint8_t type, uint8_t index, uint16_t language, uint16_t* length);
#else
const uint8_t* slate_usb_descriptor(uint8_t type, uint8_t index, uint16_t language, int audio_enabled, uint16_t* length);
#endif
int slate_platform_usb_init(void);
void slate_platform_usb_service(void);
void slate_platform_usb_diagnostics(struct slate_usb_diagnostics* result);
#if defined(SLATE_USB_STORAGE_DEVICE)
uint32_t slate_usb_drive_epoch(void);
int slate_usb_drive_receive(uint8_t* packet, uint32_t epoch);
int slate_usb_drive_send(const uint8_t* packet, uint32_t bytes, uint32_t epoch);
void slate_usb_drive_stall(void);
#else
enum {
    SLATE_USB_RECONNECT_DISCONNECT_US = 250000U,
    SLATE_USB_ENUMERATION_TIMEOUT_US = 2000000U,
    SLATE_USB_RECOVERY_ATTEMPT_LIMIT = 3U
};
struct slate_usb_audio_mode {
    uint8_t enabled;
    uint8_t reconnecting;
    uint8_t failed;
};
struct slate_usb_audio_mode slate_platform_usb_audio_mode(void);
void slate_platform_usb_audio_set(int enabled);
/* One bounded USB transaction: 1 accepted, 0 busy, -1 invalid/stale source. */
int slate_platform_usb_midi_tx_epoch(uint32_t* epoch);
int slate_platform_usb_midi_write(const uint8_t* packets, uint32_t bytes, uint32_t epoch);
#endif
#ifdef __cplusplus
}
#endif
#endif
