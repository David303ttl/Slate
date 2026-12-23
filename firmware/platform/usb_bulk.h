/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_USB_BULK_H
#define SLATE_USB_BULK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct slate_usb_bulk_configuration {
 uint8_t configured;
 uint8_t halt_in;
 uint8_t halt_out;
 /* Address of the only endpoint whose data toggle restarts, or 0 for both. */
 uint8_t restarted_endpoint;
};
void slate_usb_bulk_init(void);
void slate_usb_bulk_reset_hardware(void);
void slate_usb_bulk_bus_reset(void);
void slate_usb_bulk_fault(void);
void slate_usb_bulk_suspend(void);
void slate_usb_bulk_resume(void);
void slate_usb_bulk_begin_change(const struct slate_usb_bulk_configuration* configuration);
int slate_usb_bulk_service(void);
int slate_usb_bulk_is_configured(void);
void slate_usb_bulk_receive(const uint8_t* packet, uint32_t bytes, uint32_t notification_us);
void slate_usb_bulk_out_complete(void);
#if defined(SLATE_USB_STORAGE_DEVICE)
int slate_usb_bulk_reset_required(void);
void slate_usb_bulk_allow_recovery(void);
#else
int slate_usb_bulk_midi_epoch(uint32_t* epoch);
int slate_usb_bulk_midi_write(const uint8_t* packets, uint32_t bytes, uint32_t epoch);
#endif
#ifdef __cplusplus
}
#endif
#endif
