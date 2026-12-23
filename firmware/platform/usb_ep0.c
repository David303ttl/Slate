/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_ep0.h"
#include "usb_device.h"
#include "usb_registers.h"
#include "usb_fifo.h"
#include "saturating_counter.h"
#include "timebase.h"
#if !defined(SLATE_USB_STORAGE_DEVICE)
#include "usb_audio_endpoint.h"
#endif
struct slate_usb_ep0_state {
 struct slate_usb_control_state control;
 struct slate_usb_control_response response;
 struct slate_usb_bulk_configuration pending_bulk_configuration;
 uint8_t setup[SLATE_USB_SETUP_BYTES];
 uint32_t wait_started_us;
 uint16_t sent_bytes;
 uint8_t stage;
 uint8_t status_in;
 uint8_t need_zlp;
 uint8_t zlp_sent;
 uint8_t stall_response;
 uint8_t bulk_configuration_pending;
 uint8_t fault_pending;
 volatile uint8_t setup_pending;
 volatile uint8_t setup_complete;
 volatile uint8_t in_complete;
 volatile uint8_t out_complete;
 uint32_t setups;
 uint32_t setup_replacements;
 uint32_t in_completions;
 uint32_t request;
 uint32_t value;
};
struct slate_usb_ep0_state slate_usb_ep0_state;
static void arm_control_out(void) {
 SLATE_REGISTER(SLATE_USB_OUT_BASE+SLATE_USB_EP_SIZE_OFFSET)=SLATE_USB_EP_SETUP_COUNT_THREE|SLATE_USB_EP_PACKET_COUNT_ONE|SLATE_USB_EP0_PACKET_BYTES;
 SLATE_REGISTER(SLATE_USB_OUT_BASE)=(SLATE_REGISTER(SLATE_USB_OUT_BASE)&~SLATE_USB_EP_STALL)|SLATE_USB_EP_ACTIVE|SLATE_USB_EP_CLEAR_NAK|SLATE_USB_EP_ENABLE;
}
void slate_usb_ep0_init(void) {
 slate_usb_ep0_state=(struct slate_usb_ep0_state){0};
 slate_usb_control_reset(&slate_usb_ep0_state.control);
}
#if !defined(SLATE_USB_STORAGE_DEVICE)
int slate_usb_ep0_audio_enabled(void) {
 return slate_usb_ep0_state.control.audio_enabled;
}
void slate_usb_ep0_set_audio_enabled(int enabled) {
 slate_usb_ep0_state.control.audio_enabled=enabled!=0;
}
#endif
void slate_usb_ep0_reset_hardware(void) {
 SLATE_REGISTER(SLATE_USB_DCFG)&=~SLATE_USB_ADDRESS_MASK;
 SLATE_REGISTER(SLATE_USB_IN_BASE)=SLATE_USB_EP_SET_NAK;
 SLATE_REGISTER(SLATE_USB_OUT_BASE)=SLATE_USB_EP_SET_NAK;
 SLATE_REGISTER(SLATE_USB_IN_BASE+SLATE_USB_EP_INTERRUPT_OFFSET)=UINT32_MAX;
 SLATE_REGISTER(SLATE_USB_OUT_BASE+SLATE_USB_EP_INTERRUPT_OFFSET)=UINT32_MAX;
}
void slate_usb_ep0_bus_reset(void) {
 slate_usb_control_reset(&slate_usb_ep0_state.control);
 slate_usb_ep0_state.response=(struct slate_usb_control_response){0};
 slate_usb_ep0_state.pending_bulk_configuration=(struct slate_usb_bulk_configuration){0};
 slate_usb_ep0_state.wait_started_us=0;
 slate_usb_ep0_state.sent_bytes=0;
 slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_IDLE;
 slate_usb_ep0_state.status_in=0;
 slate_usb_ep0_state.need_zlp=0;
 slate_usb_ep0_state.zlp_sent=0;
 slate_usb_ep0_state.stall_response=0;
 slate_usb_ep0_state.bulk_configuration_pending=0;
 slate_usb_ep0_state.fault_pending=0;
 slate_usb_ep0_state.setup_pending=0;
 slate_usb_ep0_state.setup_complete=0;
 slate_usb_ep0_state.in_complete=0;
 slate_usb_ep0_state.out_complete=0;
 slate_usb_ep0_reset_hardware();
}
void slate_usb_ep0_activate(void) {
 SLATE_REGISTER(SLATE_USB_IN_BASE)=SLATE_USB_EP_ACTIVE;
 SLATE_REGISTER(SLATE_USB_OUT_BASE)=SLATE_USB_EP_ACTIVE;
 SLATE_REGISTER(SLATE_USB_DCTL)|=SLATE_USB_CLEAR_GLOBAL_IN_NAK|SLATE_USB_CLEAR_GLOBAL_OUT_NAK;
 arm_control_out();
}
void slate_usb_ep0_receive_setup(const uint8_t* setup) {
 if(setup==0) return;
 slate_usb_ep0_state.setups=slate_saturating_increment(slate_usb_ep0_state.setups);
 slate_usb_ep0_state.request=setup[SLATE_USB_REQUEST_CODE_OFFSET];
 slate_usb_ep0_state.value=(uint32_t)setup[SLATE_USB_REQUEST_VALUE_OFFSET]|
  ((uint32_t)setup[SLATE_USB_REQUEST_VALUE_OFFSET+1U]<<SLATE_USB_BITS_PER_BYTE);
 if(slate_usb_ep0_state.setup_pending) slate_usb_ep0_state.setup_replacements=slate_saturating_increment(slate_usb_ep0_state.setup_replacements);
 for(uint32_t byte=0;byte<SLATE_USB_SETUP_BYTES;++byte) slate_usb_ep0_state.setup[byte]=setup[byte];
 slate_usb_ep0_state.setup_complete=0;
 slate_usb_ep0_state.setup_pending=1;
}
void slate_usb_ep0_setup_complete(void) {
 if(slate_usb_ep0_state.setup_pending) slate_usb_ep0_state.setup_complete=1;
}
void slate_usb_ep0_in_complete(void) {
 slate_usb_ep0_state.in_complete=1;
 slate_usb_ep0_state.in_completions=slate_saturating_increment(slate_usb_ep0_state.in_completions);
}
void slate_usb_ep0_receive_out(uint32_t bytes) {
 if(bytes==0) slate_usb_ep0_state.out_complete=1;
 else {
  SLATE_REGISTER(SLATE_USB_IN_BASE)|=SLATE_USB_EP_STALL;
  SLATE_REGISTER(SLATE_USB_OUT_BASE)|=SLATE_USB_EP_STALL;
 }
}
int slate_usb_ep0_has_priority(void) {
 return slate_usb_ep0_state.setup_pending ||
  (slate_usb_ep0_state.stage==SLATE_USB_TRANSFER_IN && slate_usb_ep0_state.in_complete && slate_usb_ep0_state.status_in);
}
/* The host may use an endpoint as soon as the status stage ends, so these changes finish before it is sent. */
static int changes_bulk(uint8_t action) {
 return action==SLATE_USB_ACTION_CONFIGURATION || action==SLATE_USB_ACTION_HALT ||
  action==SLATE_USB_ACTION_CLEAR_HALT || action==SLATE_USB_ACTION_STORAGE_RESET;
}
static void commit_control(void) {
 slate_usb_control_commit(&slate_usb_ep0_state.control,&slate_usb_ep0_state.response);
 const uint8_t action=slate_usb_ep0_state.response.action;
#if defined(SLATE_USB_STORAGE_DEVICE)
 if(action==SLATE_USB_ACTION_STORAGE_RESET || action==SLATE_USB_ACTION_CONFIGURATION)
  slate_usb_bulk_allow_recovery();
 else if(slate_usb_bulk_reset_required()) {
  slate_usb_ep0_state.control.halt_in=1;
  slate_usb_ep0_state.control.halt_out=1;
 }
#else
 if(action==SLATE_USB_ACTION_CONFIGURATION || action==SLATE_USB_ACTION_AUDIO_ALTERNATE)
  slate_usb_audio_select(slate_usb_ep0_state.control.audio_alternate);
#endif
 if(changes_bulk(action)) {
  slate_usb_ep0_state.pending_bulk_configuration.configured=slate_usb_ep0_state.control.configuration;
  slate_usb_ep0_state.pending_bulk_configuration.halt_in=slate_usb_ep0_state.control.halt_in;
  slate_usb_ep0_state.pending_bulk_configuration.halt_out=slate_usb_ep0_state.control.halt_out;
  slate_usb_ep0_state.pending_bulk_configuration.restarted_endpoint=
   action==SLATE_USB_ACTION_HALT || action==SLATE_USB_ACTION_CLEAR_HALT ? slate_usb_ep0_state.response.endpoint : 0U;
  slate_usb_ep0_state.bulk_configuration_pending=1;
 }
}
static void begin_control(void) {
 slate_usb_ep0_state.setup_pending=0;
 slate_usb_ep0_state.setup_complete=0;
 slate_usb_ep0_state.in_complete=0;
 slate_usb_ep0_state.out_complete=0;
#if defined(SLATE_USB_STORAGE_DEVICE)
 if(slate_usb_bulk_reset_required()) {
  slate_usb_ep0_state.control.halt_in=1;
  slate_usb_ep0_state.control.halt_out=1;
 }
#endif
 slate_usb_ep0_state.stall_response=(uint8_t)!slate_usb_control_request(&slate_usb_ep0_state.control,slate_usb_ep0_state.setup,&slate_usb_ep0_state.response);
 slate_usb_ep0_state.sent_bytes=0;
 slate_usb_ep0_state.status_in=(uint8_t)(!slate_usb_ep0_state.response.direction_in || slate_usb_ep0_state.response.requested_length==0);
 slate_usb_ep0_state.need_zlp=(uint8_t)(!slate_usb_ep0_state.status_in && slate_usb_ep0_state.response.length<slate_usb_ep0_state.response.requested_length &&
  slate_usb_ep0_state.response.length%SLATE_USB_EP0_PACKET_BYTES==0);
 slate_usb_ep0_state.zlp_sent=0;
 const uint32_t control=SLATE_REGISTER(SLATE_USB_IN_BASE);
 SLATE_REGISTER(SLATE_USB_IN_BASE)=(control&~SLATE_USB_EP_STALL)|SLATE_USB_EP_SET_NAK;
 slate_usb_ep0_state.wait_started_us=slate_platform_time_us();
 slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_STOP;
}
static void send_control_packet(void) {
 uint32_t count=slate_usb_ep0_state.status_in?0U:(uint32_t)slate_usb_ep0_state.response.length-slate_usb_ep0_state.sent_bytes;
 if(count>SLATE_USB_EP0_PACKET_BYTES) count=SLATE_USB_EP0_PACKET_BYTES;
 const uint32_t words=(count+SLATE_USB_WORD_BYTES-1U)/SLATE_USB_WORD_BYTES;
 if((SLATE_REGISTER(SLATE_USB_IN_BASE+SLATE_USB_EP_FIFO_STATUS_OFFSET)&SLATE_USB_FIFO_SPACE_MASK)<words) {
  if(slate_usb_stage_expired(slate_usb_ep0_state.wait_started_us)) {
   slate_usb_ep0_state.fault_pending=1;
  }
  return;
 }
 arm_control_out();
 /* RM0090 requires DAD before the SET_ADDRESS status IN packet is armed. */
 if(slate_usb_ep0_state.response.action==SLATE_USB_ACTION_ADDRESS)
  SLATE_REGISTER(SLATE_USB_DCFG)=(SLATE_REGISTER(SLATE_USB_DCFG)&~SLATE_USB_ADDRESS_MASK)|
   ((uint32_t)slate_usb_ep0_state.response.value<<SLATE_USB_ADDRESS_SHIFT);
 SLATE_REGISTER(SLATE_USB_IN_BASE+SLATE_USB_EP_SIZE_OFFSET)=SLATE_USB_EP_PACKET_COUNT_ONE|count;
 SLATE_REGISTER(SLATE_USB_IN_BASE)|=SLATE_USB_EP_CLEAR_NAK|SLATE_USB_EP_ENABLE;
 if(count!=0) slate_usb_fifo_write(SLATE_USB_FIFO_BASE,slate_usb_ep0_state.response.bytes+slate_usb_ep0_state.sent_bytes,count);
 slate_usb_ep0_state.sent_bytes=(uint16_t)(slate_usb_ep0_state.sent_bytes+count);
 if(count==0) slate_usb_ep0_state.zlp_sent=1;
 slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_IN;
}
static void service_control(void) {
 if(slate_usb_ep0_state.stage==SLATE_USB_TRANSFER_STOP) {
  if((SLATE_REGISTER(SLATE_USB_IN_BASE)&SLATE_USB_EP_ENABLE)==0) {
   if(SLATE_REGISTER(SLATE_USB_GRSTCTL)&SLATE_USB_FIFO_FLUSH_MASK) {
    if(slate_usb_stage_expired(slate_usb_ep0_state.wait_started_us))
     slate_usb_ep0_state.fault_pending=1;
    return;
   }
   slate_usb_fifo_flush_tx(0);
   slate_usb_ep0_state.wait_started_us=slate_platform_time_us();
   slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_FLUSH;
  } else {
   if(SLATE_REGISTER(SLATE_USB_IN_BASE+SLATE_USB_EP_INTERRUPT_OFFSET)&SLATE_USB_EP_IN_NAK_EFFECTIVE)
    SLATE_REGISTER(SLATE_USB_IN_BASE)|=SLATE_USB_EP_DISABLE;
   if(slate_usb_stage_expired(slate_usb_ep0_state.wait_started_us)) {
    slate_usb_ep0_state.fault_pending=1;
   }
  }
 } else if(slate_usb_ep0_state.stage==SLATE_USB_TRANSFER_FLUSH) {
  if((SLATE_REGISTER(SLATE_USB_GRSTCTL)&SLATE_USB_TX_FLUSH)==0) {
   if(slate_usb_ep0_state.stall_response) {
    arm_control_out();
    SLATE_REGISTER(SLATE_USB_IN_BASE)|=SLATE_USB_EP_STALL;
    SLATE_REGISTER(SLATE_USB_OUT_BASE)|=SLATE_USB_EP_STALL;
    slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_IDLE;
   } else {
    if(changes_bulk(slate_usb_ep0_state.response.action)) commit_control();
    slate_usb_ep0_state.wait_started_us=slate_platform_time_us();
    slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_SEND;
   }
  } else if(slate_usb_stage_expired(slate_usb_ep0_state.wait_started_us)) {
   slate_usb_ep0_state.fault_pending=1;
  }
 } else if(slate_usb_ep0_state.stage==SLATE_USB_TRANSFER_SEND) send_control_packet();
 else if(slate_usb_ep0_state.stage==SLATE_USB_TRANSFER_IN && slate_usb_ep0_state.in_complete) {
  slate_usb_ep0_state.in_complete=0;
  if(slate_usb_ep0_state.status_in) {
   if(!changes_bulk(slate_usb_ep0_state.response.action)) commit_control();
   slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_IDLE;
   arm_control_out();
  } else if(slate_usb_ep0_state.sent_bytes<slate_usb_ep0_state.response.length || (slate_usb_ep0_state.need_zlp && !slate_usb_ep0_state.zlp_sent)) {
   slate_usb_ep0_state.wait_started_us=slate_platform_time_us();
   slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_SEND;
  } else slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_OUT;
 } else if(slate_usb_ep0_state.stage==SLATE_USB_TRANSFER_OUT && slate_usb_ep0_state.out_complete) {
  slate_usb_ep0_state.out_complete=0;
  slate_usb_ep0_state.stage=SLATE_USB_TRANSFER_IDLE;
  arm_control_out();
 }
}
int slate_usb_ep0_service(void) {
 if(slate_usb_ep0_state.stage==SLATE_USB_TRANSFER_IN && slate_usb_ep0_state.in_complete && slate_usb_ep0_state.status_in)
  service_control();
 else if(slate_usb_ep0_state.setup_pending) {
  if(slate_usb_ep0_state.setup_complete) begin_control();
 } else service_control();
 const int fault=slate_usb_ep0_state.fault_pending;
 slate_usb_ep0_state.fault_pending=0;
 return fault;
}
int slate_usb_ep0_take_bulk_configuration(struct slate_usb_bulk_configuration* configuration) {
 if(configuration==0 || !slate_usb_ep0_state.bulk_configuration_pending) return 0;
 *configuration=slate_usb_ep0_state.pending_bulk_configuration;
 slate_usb_ep0_state.bulk_configuration_pending=0;
 return 1;
}
uint32_t slate_usb_ep0_stage(void) { return slate_usb_ep0_state.stage; }
void slate_usb_ep0_diagnostics(struct slate_usb_ep0_diagnostics* result) {
 if(result==0) return;
 result->setups=slate_usb_ep0_state.setups;
 result->setup_replacements=slate_usb_ep0_state.setup_replacements;
 result->in_completions=slate_usb_ep0_state.in_completions;
 result->request=slate_usb_ep0_state.request;
 result->value=slate_usb_ep0_state.value;
}
