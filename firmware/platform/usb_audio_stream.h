/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_USB_AUDIO_STREAM_H
#define SLATE_USB_AUDIO_STREAM_H
#include "audio_output.h"
#include "clock.h"
#include "time_units.h"
#define SLATE_USB_AUDIO_FRAME_US UINT32_C(1000)
#define SLATE_USB_AUDIO_CHANNELS UINT32_C(2)
#define SLATE_USB_AUDIO_SAMPLE_BYTES UINT32_C(2)
#define SLATE_USB_AUDIO_FRAME_BYTES (SLATE_USB_AUDIO_CHANNELS * SLATE_USB_AUDIO_SAMPLE_BYTES)
#define SLATE_USB_AUDIO_RATE_HZ UINT32_C(48000)
#define SLATE_USB_AUDIO_PACKET_FRAMES (SLATE_USB_AUDIO_RATE_HZ * SLATE_USB_AUDIO_FRAME_US / SLATE_MICROSECONDS_PER_SECOND)
#define SLATE_USB_AUDIO_PACKET_BYTES (SLATE_USB_AUDIO_PACKET_FRAMES * SLATE_USB_AUDIO_FRAME_BYTES)
#ifdef __cplusplus
extern "C" {
#endif
struct slate_usb_audio_buffer_stats {
 uint32_t dropped_frames;
 uint32_t buffered_frames;
};
void slate_usb_audio_buffer_enable(int active);
void slate_usb_audio_publish(const struct slate_audio_frame* block);
int slate_usb_audio_prepare_packet(uint32_t* words);
struct slate_usb_audio_buffer_stats slate_usb_audio_buffer_stats(void);
#ifdef __cplusplus
}
#endif
#endif
