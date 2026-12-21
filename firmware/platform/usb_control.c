/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_device.h"
#if !defined(SLATE_USB_STORAGE_DEVICE)
#include "usb_audio_stream.h"
#endif
#define SLATE_USB_REQUEST_RECIPIENT_MASK UINT32_C(0x1F)
#define SLATE_USB_REQUEST_CLASS_MASK UINT32_C(0x60)
#define SLATE_USB_RECIPIENT_DEVICE UINT32_C(0)
#define SLATE_USB_RECIPIENT_INTERFACE UINT32_C(1)
#define SLATE_USB_RECIPIENT_ENDPOINT UINT32_C(2)
#define SLATE_USB_GET_STATUS UINT32_C(0)
#define SLATE_USB_CLEAR_FEATURE UINT32_C(1)
#define SLATE_USB_SET_FEATURE UINT32_C(3)
#define SLATE_USB_SET_ADDRESS UINT32_C(5)
#define SLATE_USB_GET_DESCRIPTOR UINT32_C(6)
#define SLATE_USB_GET_CONFIGURATION UINT32_C(8)
#define SLATE_USB_SET_CONFIGURATION UINT32_C(9)
#define SLATE_USB_GET_INTERFACE UINT32_C(10)
#define SLATE_USB_SET_INTERFACE UINT32_C(11)
#define SLATE_USB_MAX_ADDRESS UINT32_C(127)
#define SLATE_USB_STATUS_BYTES UINT32_C(2)
#define SLATE_USB_CONFIGURATION_RESPONSE_BYTES UINT32_C(1)
#define SLATE_USB_INTERFACE_RESPONSE_BYTES UINT32_C(1)
#define SLATE_USB_ENDPOINT_HALT UINT32_C(0)
#define SLATE_USB_DEVICE_SELF_POWERED UINT32_C(1)
static uint16_t wire_u16(const uint8_t* bytes) {
 return (uint16_t)(bytes[0]|((uint16_t)bytes[1]<<SLATE_USB_BITS_PER_BYTE));
}
#if defined(SLATE_USB_STORAGE_DEVICE)
#define SLATE_USB_ACTIVE_INTERFACE_COUNT(state) SLATE_USB_INTERFACE_COUNT
#else
#define SLATE_USB_ACTIVE_INTERFACE_COUNT(state) ((state)->audio_enabled ? SLATE_USB_INTERFACE_COUNT : SLATE_USB_MIDI_INTERFACE_COUNT)
#endif
void slate_usb_control_reset(struct slate_usb_control_state* state) {
 if(state==0) return;
 state->address=0;state->configuration=0;state->halt_in=0;state->halt_out=0;
#if !defined(SLATE_USB_STORAGE_DEVICE)
 state->audio_alternate=0;
#endif
}
static int active_endpoint(const struct slate_usb_control_state* state,uint16_t index) {
#if !defined(SLATE_USB_STORAGE_DEVICE)
 if(index==SLATE_USB_AUDIO_IN) return state->configuration && state->audio_enabled && state->audio_alternate;
#endif
 return index==0 || index==SLATE_USB_DIRECTION_IN ||
  (state->configuration!=0 && (index==SLATE_USB_BULK_OUT || index==SLATE_USB_BULK_IN));
}
#if !defined(SLATE_USB_STORAGE_DEVICE)
enum { class_interface_in=0xA1, audio_cur=1, audio_range=2, clock_frequency_control=1, clock_valid_control=2,
       frequency_bytes=4, range_count_bytes=2, range_minimum=range_count_bytes, range_maximum=range_minimum+frequency_bytes,
       range_resolution=range_maximum+frequency_bytes, range_bytes=range_resolution+frequency_bytes };
static void put_u32(uint8_t* bytes,uint32_t value) {
 for(unsigned i=0;i<frequency_bytes;++i) bytes[i]=(uint8_t)(value>>(i*SLATE_USB_BITS_PER_BYTE));
}
static int clock_request(struct slate_usb_control_state* state,uint8_t type,uint8_t request,uint16_t value,uint16_t index,
                         uint16_t length,struct slate_usb_control_response* response) {
 const uint8_t control=(uint8_t)(value>>SLATE_USB_BITS_PER_BYTE);
 if(type!=class_interface_in || !state->audio_enabled || state->configuration==0 || (uint8_t)value!=0 || length==0 ||
    index!=((SLATE_USB_AUDIO_CLOCK_ID<<SLATE_USB_BITS_PER_BYTE)|SLATE_USB_AUDIO_CONTROL_INTERFACE)) return 0;
 response->bytes=state->scratch;
 if(control==clock_frequency_control && request==audio_cur) {
  put_u32(state->scratch,SLATE_USB_AUDIO_RATE_HZ);response->length=frequency_bytes;
 } else if(control==clock_frequency_control && request==audio_range) {
  state->scratch[0]=1;state->scratch[1]=0;
  put_u32(state->scratch+range_minimum,SLATE_USB_AUDIO_RATE_HZ);
  put_u32(state->scratch+range_maximum,SLATE_USB_AUDIO_RATE_HZ);
  put_u32(state->scratch+range_resolution,0);
  response->length=range_bytes;
 } else if(control==clock_valid_control && request==audio_cur) {
  state->scratch[0]=1;response->length=1;
 } else return 0;
 if(response->length>length) response->length=length;
 return 1;
}
#endif
int slate_usb_control_request(struct slate_usb_control_state* state,const uint8_t* setup,struct slate_usb_control_response* response) {
 if(state==0 || setup==0 || response==0) return 0;
 *response=(struct slate_usb_control_response){0};
 const uint8_t type=setup[SLATE_USB_REQUEST_TYPE_OFFSET];
 const uint8_t request=setup[SLATE_USB_REQUEST_CODE_OFFSET];
 const uint16_t value=wire_u16(setup+SLATE_USB_REQUEST_VALUE_OFFSET);
 const uint16_t index=wire_u16(setup+SLATE_USB_REQUEST_INDEX_OFFSET);
 const uint16_t length=wire_u16(setup+SLATE_USB_REQUEST_LENGTH_OFFSET);
 const uint8_t recipient=type&SLATE_USB_REQUEST_RECIPIENT_MASK;
 const uint8_t direction=(type&SLATE_USB_DIRECTION_IN)!=0;
 response->direction_in=direction;
 response->requested_length=length;
#if defined(SLATE_USB_STORAGE_DEVICE)
 enum { get_max_lun=0xfe, bulk_reset=0xff, interface_class_out=0x21,
        interface_class_in=interface_class_out|SLATE_USB_DIRECTION_IN };
 if(state->configuration && value==0 && index==0) {
  if(type==interface_class_in && request==get_max_lun && length==1) {
   state->scratch[0]=0;response->bytes=state->scratch;response->length=1;return 1;
  }
  if(type==interface_class_out && request==bulk_reset && length==0) {
   response->action=SLATE_USB_ACTION_STORAGE_RESET;return 1;
  }
 }
#endif
 if((type&SLATE_USB_REQUEST_CLASS_MASK)!=0) {
#if !defined(SLATE_USB_STORAGE_DEVICE)
  return clock_request(state,type,request,value,index,length,response);
#else
  return 0;
#endif
 }
 if(request==SLATE_USB_GET_DESCRIPTOR && direction && recipient==SLATE_USB_RECIPIENT_DEVICE) {
#if defined(SLATE_USB_STORAGE_DEVICE)
  response->bytes=slate_usb_descriptor((uint8_t)(value>>SLATE_USB_BITS_PER_BYTE),(uint8_t)value,index,&response->length);
#else
  response->bytes=slate_usb_descriptor((uint8_t)(value>>SLATE_USB_BITS_PER_BYTE),(uint8_t)value,index,state->audio_enabled,&response->length);
#endif
  if(response->bytes==0) return 0;
  if(response->length>length) response->length=length;
  return 1;
 }
 response->bytes=state->scratch;
 if(request==SLATE_USB_SET_ADDRESS && !direction && recipient==SLATE_USB_RECIPIENT_DEVICE && index==0 && length==0 && value<=SLATE_USB_MAX_ADDRESS && state->configuration==0) {
  response->action=SLATE_USB_ACTION_ADDRESS;response->value=(uint8_t)value;return 1;
 }
 if(request==SLATE_USB_GET_STATUS && direction && value==0 && length==SLATE_USB_STATUS_BYTES) {
  state->scratch[0]=0;state->scratch[1]=0;
  if(recipient==SLATE_USB_RECIPIENT_DEVICE && index==0) state->scratch[0]=SLATE_USB_DEVICE_SELF_POWERED;
  else if(recipient==SLATE_USB_RECIPIENT_INTERFACE && state->configuration!=0 && index<SLATE_USB_ACTIVE_INTERFACE_COUNT(state)) {}
  else if(recipient==SLATE_USB_RECIPIENT_ENDPOINT && active_endpoint(state,index)) {
   if(index==SLATE_USB_BULK_IN) state->scratch[0]=state->halt_in;
   if(index==SLATE_USB_BULK_OUT) state->scratch[0]=state->halt_out;
  } else return 0;
  response->length=SLATE_USB_STATUS_BYTES;return 1;
 }
 if(request==SLATE_USB_GET_CONFIGURATION && direction && recipient==SLATE_USB_RECIPIENT_DEVICE && value==0 && index==0 && length==SLATE_USB_CONFIGURATION_RESPONSE_BYTES && state->address!=0) {
  state->scratch[0]=state->configuration;response->length=SLATE_USB_CONFIGURATION_RESPONSE_BYTES;return 1;
 }
 if(request==SLATE_USB_SET_CONFIGURATION && !direction && recipient==SLATE_USB_RECIPIENT_DEVICE && index==0 && length==0 && value<=SLATE_USB_CONFIGURATION && state->address!=0) {
  response->action=SLATE_USB_ACTION_CONFIGURATION;response->value=(uint8_t)value;return 1;
 }
 if(request==SLATE_USB_GET_INTERFACE && direction && recipient==SLATE_USB_RECIPIENT_INTERFACE && state->configuration!=0 && index<SLATE_USB_ACTIVE_INTERFACE_COUNT(state) && value==0 && length==SLATE_USB_INTERFACE_RESPONSE_BYTES) {
  state->scratch[0]=0;
#if !defined(SLATE_USB_STORAGE_DEVICE)
  if(index==SLATE_USB_AUDIO_INTERFACE) state->scratch[0]=state->audio_alternate;
#endif
  response->length=SLATE_USB_INTERFACE_RESPONSE_BYTES;return 1;
 }
 if(request==SLATE_USB_SET_INTERFACE && !direction && recipient==SLATE_USB_RECIPIENT_INTERFACE && state->configuration!=0 && index<SLATE_USB_ACTIVE_INTERFACE_COUNT(state) && length==0) {
#if !defined(SLATE_USB_STORAGE_DEVICE)
  if(index==SLATE_USB_AUDIO_INTERFACE && value<=1) {
   response->action=SLATE_USB_ACTION_AUDIO_ALTERNATE;response->value=(uint8_t)value;return 1;
  }
#endif
  return value==0;
 }
 if((request==SLATE_USB_SET_FEATURE || request==SLATE_USB_CLEAR_FEATURE) && !direction && recipient==SLATE_USB_RECIPIENT_ENDPOINT && state->configuration!=0 &&
    value==SLATE_USB_ENDPOINT_HALT && length==0 && (index==SLATE_USB_BULK_IN || index==SLATE_USB_BULK_OUT)) {
  response->action=request==SLATE_USB_SET_FEATURE?SLATE_USB_ACTION_HALT:SLATE_USB_ACTION_CLEAR_HALT;
  response->endpoint=(uint8_t)index;return 1;
 }
 return 0;
}
void slate_usb_control_commit(struct slate_usb_control_state* state,const struct slate_usb_control_response* response) {
 if(state==0 || response==0) return;
 if(response->action==SLATE_USB_ACTION_ADDRESS) state->address=response->value;
 else if(response->action==SLATE_USB_ACTION_CONFIGURATION) {
  state->configuration=response->value;state->halt_in=0;state->halt_out=0;
#if !defined(SLATE_USB_STORAGE_DEVICE)
  state->audio_alternate=0;
 } else if(response->action==SLATE_USB_ACTION_AUDIO_ALTERNATE) {
  state->audio_alternate=response->value;
#endif
 } else if(response->action==SLATE_USB_ACTION_HALT || response->action==SLATE_USB_ACTION_CLEAR_HALT) {
  const uint8_t halted=response->action==SLATE_USB_ACTION_HALT;
  if(response->endpoint==SLATE_USB_BULK_IN) state->halt_in=halted;
  if(response->endpoint==SLATE_USB_BULK_OUT) state->halt_out=halted;
 }
}
