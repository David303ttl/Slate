/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_USB_EP0_H
#define SLATE_USB_EP0_H
#include <stdint.h>
#include "usb_bulk.h"
struct slate_usb_ep0_diagnostics {
 uint32_t setups;
 uint32_t setup_replacements;
 uint32_t in_completions;
 uint32_t request;
 uint32_t value;
};
void slate_usb_ep0_init(void);
#if !defined(SLATE_USB_STORAGE_DEVICE)
int slate_usb_ep0_audio_enabled(void);
void slate_usb_ep0_set_audio_enabled(int enabled);
#endif
void slate_usb_ep0_reset_hardware(void);
void slate_usb_ep0_bus_reset(void);
void slate_usb_ep0_activate(void);
void slate_usb_ep0_receive_setup(const uint8_t* setup);
void slate_usb_ep0_setup_complete(void);
void slate_usb_ep0_in_complete(void);
void slate_usb_ep0_receive_out(uint32_t bytes);
int slate_usb_ep0_has_priority(void);
int slate_usb_ep0_service(void);
int slate_usb_ep0_take_bulk_configuration(struct slate_usb_bulk_configuration* configuration);
uint32_t slate_usb_ep0_stage(void);
void slate_usb_ep0_diagnostics(struct slate_usb_ep0_diagnostics* result);
#endif
