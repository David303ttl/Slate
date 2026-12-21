/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_audio_endpoint.h"
#include "usb_audio_stream.h"
#include "usb_fifo.h"
#include "saturating_counter.h"
#include "spsc_cursor.h"
#include "timebase.h"

#define AUDIO_IN_CTL (SLATE_USB_IN_BASE + SLATE_USB_AUDIO_ENDPOINT_NUMBER * SLATE_USB_ENDPOINT_STRIDE)
#define AUDIO_IN_INT (AUDIO_IN_CTL + SLATE_USB_EP_INTERRUPT_OFFSET)
#define AUDIO_IN_FIFO (SLATE_USB_FIFO_BASE + SLATE_USB_AUDIO_ENDPOINT_NUMBER * SLATE_USB_FIFO_STRIDE)
#define AUDIO_IN_MASK (UINT32_C(1) << SLATE_USB_AUDIO_ENDPOINT_NUMBER)
#define AUDIO_IRQS (SLATE_USB_IRQ_SOF | SLATE_USB_IRQ_INCOMPLETE_ISO_IN)
#define AUDIO_EP_CONFIG (SLATE_USB_EP_ACTIVE | SLATE_USB_EP_ISOCHRONOUS | SLATE_USB_EP_FIFO2 | SLATE_USB_AUDIO_PACKET_BYTES)

enum { ready_packets = 1, arm_guard_us = 50, arm_latest_us = SLATE_USB_AUDIO_FRAME_US - arm_guard_us };
enum endpoint_state { idle, running, disabling, flushing };
enum capture_state { awaiting_host, start_capture, capturing, primed };
_Static_assert(SLATE_USB_AUDIO_PACKET_FRAMES <= SLATE_USB_AUDIO_FIFO_WORDS,
               "the complete isochronous packet must fit in TX FIFO 2");

struct slate_usb_audio_endpoint_state {
 struct slate_spsc_cursor ready;
 uint32_t packets[ready_packets][SLATE_USB_AUDIO_PACKET_FRAMES];
 uint32_t wait_started_us, last_frame, sof_frame, sof_us;
 volatile uint32_t completed_packets, missed_packets, silence_frames, faults;
 volatile uint8_t state, capture, selected, suspended, restart, reset_buffer;
 uint8_t sof_valid, armed, scheduled;
};
static struct slate_usb_audio_endpoint_state endpoint;

static void mask_stream_irqs(void) {
 SLATE_REGISTER(SLATE_USB_GINTMSK) &= ~AUDIO_IRQS;
 SLATE_REGISTER(SLATE_USB_DAINTMSK) &= ~AUDIO_IN_MASK;
}

static void disable_endpoint(void) {
 if (SLATE_REGISTER(AUDIO_IN_CTL) & SLATE_USB_EP_ENABLE)
  SLATE_REGISTER(AUDIO_IN_CTL) = AUDIO_EP_CONFIG | SLATE_USB_EP_DISABLE | SLATE_USB_EP_SET_NAK;
}

void slate_usb_audio_bus_reset(void) {
 mask_stream_irqs();
 disable_endpoint();
 SLATE_REGISTER(AUDIO_IN_INT) = UINT32_MAX;
 endpoint.selected = 0;
 endpoint.suspended = 0;
 endpoint.restart = 0;
 endpoint.state = idle;
 endpoint.reset_buffer = 1;
}

void slate_usb_audio_select(int active) {
 if (!active && endpoint.selected) endpoint.restart = 1;
 endpoint.selected = active != 0;
}

static uint32_t frame_number(void) {
 return (SLATE_REGISTER(SLATE_USB_DSTS) >> SLATE_USB_FRAME_SHIFT) & SLATE_USB_FRAME_MASK;
}

static void start_stream(void) {
 endpoint.sof_valid = 0;
 endpoint.armed = 0;
 endpoint.scheduled = 0;
 endpoint.capture = awaiting_host;
 slate_spsc_reset(&endpoint.ready, 0);
 SLATE_REGISTER(AUDIO_IN_INT) = UINT32_MAX;
 SLATE_REGISTER(AUDIO_IN_CTL) = AUDIO_EP_CONFIG | SLATE_USB_EP_SET_NAK;
 SLATE_REGISTER(SLATE_USB_GINTSTS) = AUDIO_IRQS;
 SLATE_REGISTER(SLATE_USB_DAINTMSK) |= AUDIO_IN_MASK;
 SLATE_REGISTER(SLATE_USB_GINTMSK) |= AUDIO_IRQS;
 endpoint.state = running;
}

static void begin_retirement(void) {
 disable_endpoint();
 endpoint.armed = 0;
 endpoint.wait_started_us = slate_platform_time_us();
 endpoint.state = disabling;
}

static void stop_stream(void) {
 mask_stream_irqs();
 slate_usb_audio_buffer_enable(0);
 endpoint.restart = 0;
 endpoint.scheduled = 0;
 if (endpoint.state == running) begin_retirement();
}

static void retire_transfer(uint32_t now_us) {
 if (endpoint.state == disabling && !(SLATE_REGISTER(AUDIO_IN_CTL) & SLATE_USB_EP_ENABLE) &&
     !(SLATE_REGISTER(SLATE_USB_GRSTCTL) & SLATE_USB_FIFO_FLUSH_MASK)) {
  slate_usb_fifo_flush_tx(SLATE_USB_AUDIO_ENDPOINT_NUMBER);
  endpoint.wait_started_us = now_us;
  endpoint.state = flushing;
 } else if (endpoint.state == flushing && !(SLATE_REGISTER(SLATE_USB_GRSTCTL) & SLATE_USB_FIFO_FLUSH_MASK)) {
  SLATE_REGISTER(AUDIO_IN_INT) = UINT32_MAX;
  SLATE_REGISTER(AUDIO_IN_CTL) = AUDIO_EP_CONFIG | SLATE_USB_EP_SET_NAK;
  endpoint.state = endpoint.scheduled ? running : idle;
 } else if (now_us - endpoint.wait_started_us >= SLATE_USB_STAGE_DEADLINE_US) {
  mask_stream_irqs();
  slate_usb_audio_buffer_enable(0);
  endpoint.faults = slate_saturating_increment(endpoint.faults);
  endpoint.state = idle;
 }
}

static void submit_packet(uint32_t frame) {
 const struct slate_spsc_position ready = slate_spsc_consumer(&endpoint.ready);
 const uint32_t* const packet = ready.write == ready.read ? 0 : endpoint.packets[ready.read % ready_packets];
 const uint32_t next_parity = frame & 1U ? SLATE_USB_EP_EVEN_FRAME : SLATE_USB_EP_ODD_FRAME;
 SLATE_REGISTER(AUDIO_IN_CTL + SLATE_USB_EP_SIZE_OFFSET) =
  SLATE_USB_EP_PERIODIC_COUNT_ONE | SLATE_USB_EP_PACKET_COUNT_ONE | SLATE_USB_AUDIO_PACKET_BYTES;
 SLATE_REGISTER(AUDIO_IN_CTL) = AUDIO_EP_CONFIG | next_parity | SLATE_USB_EP_CLEAR_NAK | SLATE_USB_EP_ENABLE;
 for (uint32_t i = 0; i < SLATE_USB_AUDIO_PACKET_FRAMES; ++i)
  SLATE_REGISTER(AUDIO_IN_FIFO) = packet ? packet[i] : 0;
 if (packet) {
  slate_spsc_release(&endpoint.ready, ready.read + 1U);
  endpoint.capture = primed;
 } else if (endpoint.capture == primed)
  endpoint.silence_frames = slate_saturating_add(endpoint.silence_frames, SLATE_USB_AUDIO_PACKET_FRAMES);
 endpoint.last_frame = frame;
 endpoint.scheduled = 1;
 endpoint.armed = 1;
}

void slate_usb_audio_interrupt(uint32_t pending) {
 if (pending & SLATE_USB_IRQ_SUSPEND) {
  endpoint.suspended = 1;
  endpoint.restart = 1;
  if (endpoint.state == running) mask_stream_irqs();
 }
 if (pending & SLATE_USB_IRQ_WAKE) endpoint.suspended = 0;
 if (endpoint.state != running || endpoint.restart) return;

 if (pending & SLATE_USB_IRQ_SOF) {
  endpoint.sof_frame = frame_number();
  endpoint.sof_us = slate_platform_time_us();
  endpoint.sof_valid = 1;
  /* A token before the armed frame sets ITTXFE; clear it so the armed frame's completion is not read as a miss. */
  if (endpoint.armed) SLATE_REGISTER(AUDIO_IN_INT) = SLATE_USB_EP_TX_FIFO_EMPTY_TOKEN;
 }
 const uint32_t delta = (endpoint.sof_frame - endpoint.last_frame) & SLATE_USB_FRAME_MASK;
 uint32_t flags = 0;
 if (((pending & SLATE_USB_IRQ_IN) && (SLATE_REGISTER(SLATE_USB_DAINT) & AUDIO_IN_MASK)) ||
     (pending & SLATE_USB_IRQ_INCOMPLETE_ISO_IN)) {
  flags = SLATE_REGISTER(AUDIO_IN_INT);
  if (flags) SLATE_REGISTER(AUDIO_IN_INT) = flags;
  if (endpoint.armed && (flags & SLATE_USB_EP_TRANSFER_COMPLETE) && !(flags & SLATE_USB_EP_TX_FIFO_EMPTY_TOKEN)) {
   endpoint.armed = 0;
   endpoint.completed_packets = slate_saturating_increment(endpoint.completed_packets);
   if (endpoint.capture == awaiting_host) endpoint.capture = start_capture;
  }
 }
 if (endpoint.armed && ((pending & SLATE_USB_IRQ_INCOMPLETE_ISO_IN) ||
                         (flags & SLATE_USB_EP_TX_FIFO_EMPTY_TOKEN) || delta > 1U)) {
  if (endpoint.capture != awaiting_host)
   endpoint.missed_packets = slate_saturating_increment(endpoint.missed_packets);
  begin_retirement();
  return;
 }
 if (!endpoint.sof_valid || endpoint.armed || (endpoint.scheduled && delta == 0) ||
     slate_platform_time_us() - endpoint.sof_us >= arm_latest_us ||
     (SLATE_REGISTER(AUDIO_IN_CTL + SLATE_USB_EP_FIFO_STATUS_OFFSET) & SLATE_USB_FIFO_SPACE_MASK) <
      SLATE_USB_AUDIO_PACKET_FRAMES || frame_number() != endpoint.sof_frame) return;

 if (endpoint.capture != awaiting_host && endpoint.scheduled && delta > 1U)
  endpoint.missed_packets = slate_saturating_add(endpoint.missed_packets, delta - 1U);
 submit_packet(endpoint.sof_frame);
}

void slate_usb_audio_service(void) {
 if (endpoint.reset_buffer) {
  slate_usb_audio_buffer_enable(0);
  endpoint.reset_buffer = 0;
 }
 if (endpoint.state == idle) {
  endpoint.restart = 0;
  if (endpoint.selected && !endpoint.suspended) start_stream();
  return;
 }
 if (endpoint.restart) stop_stream();
 if (endpoint.state != running) retire_transfer(slate_platform_time_us());
 else if (endpoint.capture == start_capture) {
  slate_usb_audio_buffer_enable(1);
  endpoint.capture = capturing;
 }
}

void slate_usb_audio_prepare(void) {
 if (endpoint.capture < capturing || !endpoint.selected || endpoint.suspended || endpoint.restart ||
     endpoint.state == idle) return;
 const struct slate_spsc_position ready = slate_spsc_producer(&endpoint.ready);
 if (ready.write - ready.read < ready_packets &&
     slate_usb_audio_prepare_packet(endpoint.packets[ready.write % ready_packets]))
  slate_spsc_publish(&endpoint.ready, ready.write + 1U);
}

struct slate_usb_audio_stats slate_usb_audio_status(void) {
 const struct slate_usb_audio_buffer_stats buffer = slate_usb_audio_buffer_stats();
 return (struct slate_usb_audio_stats){
  endpoint.state != idle && endpoint.selected && !endpoint.suspended && !endpoint.restart,
  endpoint.completed_packets, endpoint.missed_packets, endpoint.silence_frames,
  buffer.dropped_frames, endpoint.faults, buffer.buffered_frames
 };
}
