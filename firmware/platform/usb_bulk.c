/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_bulk.h"
#include "usb_device.h"
#include "usb_registers.h"
#include "usb_fifo.h"
#if defined(SLATE_USB_STORAGE_DEVICE)
#include "interrupts.h"
#else
#include "midi_capture.h"
#endif
#include "timebase.h"
enum slate_usb_bulk_stage {
 SLATE_USB_BULK_IDLE,
 SLATE_USB_BULK_NAK,
 SLATE_USB_BULK_DISABLE,
 SLATE_USB_BULK_FLUSH
};
struct slate_usb_bulk_state {
 struct slate_usb_bulk_configuration configuration;
 struct slate_usb_bulk_configuration requested_configuration;
 uint32_t change_started_us;
 uint32_t midi_tx_epoch;
 uint8_t suspended;
 uint8_t stage;
};
struct slate_usb_bulk_state slate_usb_bulk_state;
static uint32_t endpoint(uint32_t base,uint32_t number) {
 return base+number*SLATE_USB_ENDPOINT_STRIDE;
}
static void arm_bulk_out(void) {
 if(!slate_usb_bulk_state.configuration.configured || slate_usb_bulk_state.configuration.halt_out) return;
 const uint32_t base=endpoint(SLATE_USB_OUT_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER);
 SLATE_REGISTER(base+SLATE_USB_EP_SIZE_OFFSET)=SLATE_USB_EP_PACKET_COUNT_ONE|SLATE_USB_BULK_MAX_PACKET_BYTES;
 SLATE_REGISTER(base)|=SLATE_USB_EP_CLEAR_NAK|SLATE_USB_EP_ENABLE;
}
#if defined(SLATE_USB_STORAGE_DEVICE)
enum { drive_out_slots=8 };
struct slate_usb_drive_packet {
 uint8_t data[SLATE_USB_BULK_MAX_PACKET_BYTES];
 uint8_t bytes;
};
struct slate_usb_drive_capture {
 uint32_t epoch;
 struct slate_usb_drive_packet queue[drive_out_slots];
 uint8_t head;
 uint8_t queued;
 uint8_t received;
 uint8_t complete;
 uint8_t invalid_wrapper;
};
struct slate_usb_drive_capture slate_usb_drive_capture;
int slate_usb_bulk_reset_required(void) { return slate_usb_drive_capture.invalid_wrapper; }
void slate_usb_bulk_allow_recovery(void) { slate_usb_drive_capture.invalid_wrapper=0; }
static void reset_capture(void) {
 ++slate_usb_drive_capture.epoch;
 slate_usb_drive_capture.head=0;
 slate_usb_drive_capture.queued=0;
 slate_usb_drive_capture.received=0;
 slate_usb_drive_capture.complete=0;
}
#else
static void reset_capture(void) { slate_midi_capture_reset(SLATE_MIDI_USB); }
#endif
void slate_usb_bulk_init(void) {
 slate_usb_bulk_state=(struct slate_usb_bulk_state){0};
}
void slate_usb_bulk_reset_hardware(void) {
 const uint32_t input=endpoint(SLATE_USB_IN_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER);
 const uint32_t output=endpoint(SLATE_USB_OUT_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER);
 SLATE_REGISTER(input)=SLATE_USB_EP_SET_NAK;
 SLATE_REGISTER(output)=SLATE_USB_EP_SET_NAK;
 SLATE_REGISTER(input+SLATE_USB_EP_INTERRUPT_OFFSET)=UINT32_MAX;
 SLATE_REGISTER(output+SLATE_USB_EP_INTERRUPT_OFFSET)=UINT32_MAX;
}
void slate_usb_bulk_bus_reset(void) {
#if defined(SLATE_USB_STORAGE_DEVICE)
 slate_usb_bulk_allow_recovery();
#endif
 const uint32_t epoch=slate_usb_bulk_state.midi_tx_epoch+1U;
 slate_usb_bulk_state=(struct slate_usb_bulk_state){0};
 slate_usb_bulk_state.midi_tx_epoch=epoch;
 slate_usb_bulk_reset_hardware();
 reset_capture();
}
void slate_usb_bulk_fault(void) {
 ++slate_usb_bulk_state.midi_tx_epoch;
 slate_usb_bulk_state.configuration.configured=0;
 slate_usb_bulk_state.stage=SLATE_USB_BULK_IDLE;
#if defined(SLATE_USB_STORAGE_DEVICE)
 reset_capture();
#else
 slate_midi_capture_fault(SLATE_MIDI_USB);
#endif
}
void slate_usb_bulk_suspend(void) {
#if !defined(SLATE_USB_STORAGE_DEVICE)
 ++slate_usb_bulk_state.midi_tx_epoch;
 slate_usb_bulk_state.suspended=1;
 reset_capture();
#endif
}
void slate_usb_bulk_resume(void) { slate_usb_bulk_state.suspended=0; }
void slate_usb_bulk_begin_change(const struct slate_usb_bulk_configuration* configuration) {
 if(configuration==0) return;
 /* A change that replaces an unfinished one restarts every endpoint either of them names. */
 const int restart_both=slate_usb_bulk_state.stage!=SLATE_USB_BULK_IDLE &&
  slate_usb_bulk_state.requested_configuration.restarted_endpoint!=configuration->restarted_endpoint;
 ++slate_usb_bulk_state.midi_tx_epoch;
 slate_usb_bulk_state.configuration.configured=0;
 slate_usb_bulk_state.requested_configuration=*configuration;
 if(restart_both) slate_usb_bulk_state.requested_configuration.restarted_endpoint=0;
 const uint32_t input=endpoint(SLATE_USB_IN_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER);
 const uint32_t output=endpoint(SLATE_USB_OUT_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER);
 SLATE_REGISTER(input)=SLATE_REGISTER(input)|SLATE_USB_EP_SET_NAK;
 SLATE_REGISTER(output)=SLATE_REGISTER(output)|SLATE_USB_EP_SET_NAK;
 slate_usb_bulk_state.change_started_us=slate_platform_time_us();
 slate_usb_bulk_state.stage=SLATE_USB_BULK_NAK;
 SLATE_REGISTER(SLATE_USB_DCTL)|=SLATE_USB_SET_GLOBAL_OUT_NAK;
 reset_capture();
}
static uint32_t next_toggle(uint32_t base,uint8_t address) {
 const uint8_t restarted=slate_usb_bulk_state.requested_configuration.restarted_endpoint;
 const int keep=restarted!=0 && restarted!=address;
 return keep && (SLATE_REGISTER(base)&SLATE_USB_EP_NEXT_IS_DATA1)!=0 ? SLATE_USB_EP_DATA1 : SLATE_USB_EP_DATA0;
}
int slate_usb_bulk_service(void) {
 if(slate_usb_bulk_state.stage==SLATE_USB_BULK_IDLE) return 0;
 const uint32_t input=endpoint(SLATE_USB_IN_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER);
 const uint32_t output=endpoint(SLATE_USB_OUT_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER);
 if(slate_usb_bulk_state.stage==SLATE_USB_BULK_NAK) {
  const uint32_t input_control=SLATE_REGISTER(input);
  const uint32_t output_control=SLATE_REGISTER(output);
  const int input_ready=(input_control&SLATE_USB_EP_ENABLE)==0 ||
   (SLATE_REGISTER(input+SLATE_USB_EP_INTERRUPT_OFFSET)&SLATE_USB_EP_IN_NAK_EFFECTIVE)!=0;
  const int output_ready=(output_control&SLATE_USB_EP_ENABLE)==0 ||
   (SLATE_REGISTER(SLATE_USB_GINTSTS)&SLATE_USB_GLOBAL_OUT_NAK_EFFECTIVE)!=0;
  if(input_ready && output_ready) {
   if(input_control&SLATE_USB_EP_ENABLE) SLATE_REGISTER(input)=input_control|SLATE_USB_EP_DISABLE;
   if(output_control&SLATE_USB_EP_ENABLE) SLATE_REGISTER(output)=output_control|SLATE_USB_EP_DISABLE;
   slate_usb_bulk_state.stage=SLATE_USB_BULK_DISABLE;
  } else if(slate_usb_stage_expired(slate_usb_bulk_state.change_started_us)) return -1;
  return 1;
 }
 if(((SLATE_REGISTER(input)|SLATE_REGISTER(output))&SLATE_USB_EP_ENABLE)!=0) {
  if(slate_usb_stage_expired(slate_usb_bulk_state.change_started_us)) return -1;
  return 1;
 }
 if(slate_usb_bulk_state.stage==SLATE_USB_BULK_DISABLE) {
  if(SLATE_REGISTER(SLATE_USB_GRSTCTL)&SLATE_USB_FIFO_FLUSH_MASK)
   return slate_usb_stage_expired(slate_usb_bulk_state.change_started_us) ? -1 : 1;
  slate_usb_fifo_flush_tx(SLATE_USB_BULK_ENDPOINT_NUMBER);
  slate_usb_bulk_state.change_started_us=slate_platform_time_us();
  slate_usb_bulk_state.stage=SLATE_USB_BULK_FLUSH;
  return 1;
 }
 if(SLATE_REGISTER(SLATE_USB_GRSTCTL)&SLATE_USB_TX_FLUSH) {
  if(slate_usb_stage_expired(slate_usb_bulk_state.change_started_us)) return -1;
  return 1;
 }
 SLATE_REGISTER(input+SLATE_USB_EP_INTERRUPT_OFFSET)=UINT32_MAX;
 SLATE_REGISTER(output+SLATE_USB_EP_INTERRUPT_OFFSET)=UINT32_MAX;
 if(slate_usb_bulk_state.requested_configuration.configured) {
  const uint32_t common=SLATE_USB_BULK_MAX_PACKET_BYTES|SLATE_USB_EP_ACTIVE|SLATE_USB_EP_BULK|
   SLATE_USB_EP_SET_NAK;
  SLATE_REGISTER(input)=common|next_toggle(input,SLATE_USB_BULK_IN)|SLATE_USB_EP_FIFO1|
   (slate_usb_bulk_state.requested_configuration.halt_in?SLATE_USB_EP_STALL:0U);
  SLATE_REGISTER(output)=common|next_toggle(output,SLATE_USB_BULK_OUT)|
   (slate_usb_bulk_state.requested_configuration.halt_out?SLATE_USB_EP_STALL:0U);
  SLATE_REGISTER(SLATE_USB_DAINTMSK)|=SLATE_USB_EP1_INTERRUPT_MASK;
  slate_usb_bulk_state.configuration=slate_usb_bulk_state.requested_configuration;
  arm_bulk_out();
 } else {
  SLATE_REGISTER(input)=SLATE_USB_EP_SET_NAK;
  SLATE_REGISTER(output)=SLATE_USB_EP_SET_NAK;
  SLATE_REGISTER(SLATE_USB_DAINTMSK)&=~SLATE_USB_EP1_INTERRUPT_MASK;
  slate_usb_bulk_state.configuration=slate_usb_bulk_state.requested_configuration;
 }
 slate_usb_bulk_state.stage=SLATE_USB_BULK_IDLE;
 SLATE_REGISTER(SLATE_USB_DCTL)|=SLATE_USB_CLEAR_GLOBAL_OUT_NAK;
 return 1;
}
int slate_usb_bulk_is_configured(void) { return slate_usb_bulk_state.configuration.configured!=0; }
static int write_packet(const uint8_t* packets,uint32_t bytes) {
 const uint32_t base=endpoint(SLATE_USB_IN_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER);
 const uint32_t words=(bytes+SLATE_USB_WORD_BYTES-1)/SLATE_USB_WORD_BYTES;
 if((SLATE_REGISTER(base)&SLATE_USB_EP_ENABLE)!=0 ||
    (SLATE_REGISTER(base+SLATE_USB_EP_FIFO_STATUS_OFFSET)&SLATE_USB_FIFO_SPACE_MASK)<words) return 0;
 const uint32_t count=bytes?(bytes+SLATE_USB_BULK_MAX_PACKET_BYTES-1)/SLATE_USB_BULK_MAX_PACKET_BYTES:1;
 SLATE_REGISTER(base+SLATE_USB_EP_SIZE_OFFSET)=count*SLATE_USB_EP_PACKET_COUNT_ONE|bytes;
 SLATE_REGISTER(base)|=SLATE_USB_EP_CLEAR_NAK|SLATE_USB_EP_ENABLE;
 slate_usb_fifo_write(SLATE_USB_FIFO_BASE+SLATE_USB_BULK_ENDPOINT_NUMBER*SLATE_USB_FIFO_STRIDE,packets,bytes);
 return 1;
}
#if defined(SLATE_USB_STORAGE_DEVICE)
static void publish_drive_packet(void) {
 if(!slate_usb_drive_capture.received || !slate_usb_drive_capture.complete) return;
 slate_usb_drive_capture.received=0;
 slate_usb_drive_capture.complete=0;
 if(++slate_usb_drive_capture.queued<drive_out_slots) arm_bulk_out();
}
void slate_usb_bulk_receive(const uint8_t* packet,uint32_t bytes,uint32_t notification_us) {
 (void)notification_us;
 if(slate_usb_drive_capture.queued==drive_out_slots || bytes>SLATE_USB_BULK_MAX_PACKET_BYTES) return;
 const unsigned slot=(slate_usb_drive_capture.head+slate_usb_drive_capture.queued)%drive_out_slots;
 __builtin_memcpy(slate_usb_drive_capture.queue[slot].data,packet,bytes);
 slate_usb_drive_capture.queue[slot].bytes=(uint8_t)bytes;
 slate_usb_drive_capture.received=1;
 publish_drive_packet();
}
void slate_usb_bulk_out_complete(void) {
 if(!slate_usb_bulk_is_configured() || slate_usb_drive_capture.queued==drive_out_slots) return;
 slate_usb_drive_capture.complete=1;
 publish_drive_packet();
}
uint32_t slate_usb_drive_epoch(void) {
 const uint32_t mask=slate_platform_interrupt_save();
 const uint32_t epoch=slate_usb_drive_capture.epoch;
 slate_platform_interrupt_restore(mask);
 return epoch;
}
int slate_usb_drive_receive(uint8_t* packet,uint32_t epoch) {
 const uint32_t mask=slate_platform_interrupt_save();
 int bytes=-1;
 if(epoch==slate_usb_drive_capture.epoch && slate_usb_drive_capture.queued) {
  const struct slate_usb_drive_packet* first=&slate_usb_drive_capture.queue[slate_usb_drive_capture.head];
  bytes=first->bytes;
  __builtin_memcpy(packet,first->data,first->bytes);
  slate_usb_drive_capture.head=(slate_usb_drive_capture.head+1U)%drive_out_slots;
  if(slate_usb_drive_capture.queued--==drive_out_slots) arm_bulk_out();
 }
 slate_platform_interrupt_restore(mask);
 return bytes;
}
int slate_usb_drive_send(const uint8_t* packet,uint32_t bytes,uint32_t epoch) {
 _Static_assert(SLATE_USB_DRIVE_IN_BURST_BYTES<=SLATE_USB_TX_FIFO_WORDS*SLATE_USB_WORD_BYTES,"USB Drive TX FIFO capacity");
 const uint32_t mask=slate_platform_interrupt_save();
 const int ready=epoch==slate_usb_drive_capture.epoch && slate_usb_bulk_is_configured() &&
  !slate_usb_bulk_state.configuration.halt_in && bytes<=SLATE_USB_DRIVE_IN_BURST_BYTES;
 const int result=ready?write_packet(packet,bytes):0;
 slate_platform_interrupt_restore(mask);
 return result;
}
void slate_usb_drive_stall(void) {
 const uint32_t mask=slate_platform_interrupt_save();
 slate_usb_drive_capture.invalid_wrapper=1;
 SLATE_REGISTER(endpoint(SLATE_USB_IN_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER))|=SLATE_USB_EP_STALL;
 SLATE_REGISTER(endpoint(SLATE_USB_OUT_BASE,SLATE_USB_BULK_ENDPOINT_NUMBER))|=SLATE_USB_EP_STALL;
 slate_platform_interrupt_restore(mask);
}
#else
void slate_usb_bulk_receive(const uint8_t* packet,uint32_t bytes,uint32_t notification_us) {
 if(packet==0 || bytes>SLATE_USB_BULK_MAX_PACKET_BYTES || bytes%SLATE_MIDI_USB_PACKET_BYTES!=0) {
  slate_midi_capture_fault(SLATE_MIDI_USB);
  return;
 }
 slate_midi_capture_usb(packet,bytes/SLATE_MIDI_USB_PACKET_BYTES,notification_us);
}
void slate_usb_bulk_out_complete(void) { arm_bulk_out(); }
int slate_usb_bulk_midi_epoch(uint32_t* epoch) {
 *epoch=slate_usb_bulk_state.midi_tx_epoch;
 return slate_usb_bulk_state.configuration.configured && !slate_usb_bulk_state.suspended &&
  slate_usb_bulk_state.stage==SLATE_USB_BULK_IDLE && !slate_usb_bulk_state.configuration.halt_in;
}
int slate_usb_bulk_midi_write(const uint8_t* packets,uint32_t bytes,uint32_t epoch) {
 if(packets==0 || bytes==0 || bytes>SLATE_USB_BULK_MAX_PACKET_BYTES ||
    bytes%SLATE_MIDI_USB_PACKET_BYTES!=0) return -1;
 uint32_t current;
 if(!slate_usb_bulk_midi_epoch(&current) || current!=epoch) return -1;
 return write_packet(packets,bytes);
}
#endif
