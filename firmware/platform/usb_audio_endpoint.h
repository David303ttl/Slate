/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_USB_AUDIO_ENDPOINT_H
#define SLATE_USB_AUDIO_ENDPOINT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct slate_usb_audio_stats {
 uint32_t active;
 uint32_t packets;
 uint32_t missed_packets;
 uint32_t silence_frames;
 uint32_t dropped_frames;
 uint32_t faults;
 uint32_t buffered_frames;
};
void slate_usb_audio_bus_reset(void);
void slate_usb_audio_select(int active);
void slate_usb_audio_interrupt(uint32_t pending);
void slate_usb_audio_service(void);
void slate_usb_audio_prepare(void);
struct slate_usb_audio_stats slate_usb_audio_status(void);
#ifdef __cplusplus
}
#endif
#endif
