/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_device.h"
#include "usb_names.h"
#if defined(SLATE_USB_STORAGE_DEVICE)
#include "registers.h"
#else
#include "usb_audio_stream.h"
#endif
#define SLATE_USB_DEVICE_DESCRIPTOR UINT32_C(1)
#define SLATE_USB_CONFIGURATION_DESCRIPTOR UINT32_C(2)
#define SLATE_USB_STRING_DESCRIPTOR UINT32_C(3)
#define SLATE_USB_INTERFACE_DESCRIPTOR UINT32_C(4)
#define SLATE_USB_ENDPOINT_DESCRIPTOR UINT32_C(5)
#define SLATE_USB_CLASS_INTERFACE_DESCRIPTOR UINT32_C(0x24)
#define SLATE_USB_CLASS_ENDPOINT_DESCRIPTOR UINT32_C(0x25)
#define SLATE_USB_DEVICE_DESCRIPTOR_BYTES UINT32_C(18)
#define SLATE_USB_CONFIGURATION_DESCRIPTOR_BYTES UINT32_C(9)
#define SLATE_USB_INTERFACE_DESCRIPTOR_BYTES UINT32_C(9)
#define SLATE_USB_ENDPOINT_DESCRIPTOR_BYTES UINT32_C(9)
#define SLATE_USB_INTERFACE_ASSOCIATION_DESCRIPTOR UINT32_C(11)
#define SLATE_USB_INTERFACE_ASSOCIATION_BYTES UINT32_C(8)
#define SLATE_USB_MIDI_HEADER_BYTES UINT32_C(7)
#define SLATE_USB_MIDI_IN_JACK_BYTES UINT32_C(6)
#define SLATE_USB_MIDI_OUT_JACK_BYTES UINT32_C(9)
#define SLATE_USB_MIDI_CABLE_COUNT UINT32_C(2)
#define SLATE_USB_MIDI_JACK_KINDS UINT32_C(2)
#define SLATE_USB_MIDI_JACK_DIRECTIONS UINT32_C(2)
#define SLATE_USB_MIDI_JACKS_PER_CABLE (SLATE_USB_MIDI_JACK_KINDS * SLATE_USB_MIDI_JACK_DIRECTIONS)
#define SLATE_USB_MIDI_ENDPOINT_FIXED_BYTES UINT32_C(4)
#define SLATE_USB_MIDI_ENDPOINT_BYTES (SLATE_USB_MIDI_ENDPOINT_FIXED_BYTES + SLATE_USB_MIDI_CABLE_COUNT)
#define SLATE_USB_MIDI_ENDPOINT_COUNT UINT32_C(2)
#define SLATE_USB_MIDI_JACK_BYTES ((SLATE_USB_MIDI_IN_JACK_BYTES + SLATE_USB_MIDI_OUT_JACK_BYTES) * SLATE_USB_MIDI_JACK_KINDS * SLATE_USB_MIDI_CABLE_COUNT)
#define SLATE_USB_MIDI_HEADER_TOTAL_BYTES (SLATE_USB_MIDI_HEADER_BYTES + SLATE_USB_MIDI_JACK_BYTES + (SLATE_USB_ENDPOINT_DESCRIPTOR_BYTES + SLATE_USB_MIDI_ENDPOINT_BYTES) * SLATE_USB_MIDI_ENDPOINT_COUNT)
#define SLATE_USB_BCD_USB_HIGH UINT32_C(2)
#define SLATE_USB_BCD_AUDIO_HIGH UINT32_C(1)
#define SLATE_USB_BCD_AUDIO2_HIGH UINT32_C(2)
#define SLATE_USB_AUDIO2_PROTOCOL UINT32_C(0x20)
#define SLATE_USB_AUDIO_FUNCTION_SUBCLASS UINT32_C(0)
#define SLATE_USB_BCD_DEVICE_HIGH UINT32_C(1)
#define SLATE_USB_AUDIO_CLASS UINT32_C(1)
#define SLATE_USB_AUDIO_CONTROL_SUBCLASS UINT32_C(1)
#define SLATE_USB_MIDI_STREAMING_SUBCLASS UINT32_C(3)
#define SLATE_USB_HEADER_SUBTYPE UINT32_C(1)
#define SLATE_USB_MIDI_IN_JACK_SUBTYPE UINT32_C(2)
#define SLATE_USB_MIDI_OUT_JACK_SUBTYPE UINT32_C(3)
#define SLATE_USB_EMBEDDED_JACK UINT32_C(1)
#define SLATE_USB_EXTERNAL_JACK UINT32_C(2)
/* Jack IDs 1..4 belong to cable 0 and 5..8 to cable 1. */
#define SLATE_USB_MIDI_JACK_EMBEDDED_IN_OFFSET UINT32_C(0)
#define SLATE_USB_MIDI_JACK_EXTERNAL_IN_OFFSET UINT32_C(1)
#define SLATE_USB_MIDI_JACK_EMBEDDED_OUT_OFFSET UINT32_C(2)
#define SLATE_USB_MIDI_JACK_EXTERNAL_OUT_OFFSET UINT32_C(3)
#define SLATE_USB_MIDI_JACK_ID(cable, offset) (UINT32_C(1) + (cable) * SLATE_USB_MIDI_JACKS_PER_CABLE + (offset))
#define SLATE_USB_EMBEDDED_IN_JACK_ID(cable) SLATE_USB_MIDI_JACK_ID(cable, SLATE_USB_MIDI_JACK_EMBEDDED_IN_OFFSET)
#define SLATE_USB_EXTERNAL_IN_JACK_ID(cable) SLATE_USB_MIDI_JACK_ID(cable, SLATE_USB_MIDI_JACK_EXTERNAL_IN_OFFSET)
#define SLATE_USB_EMBEDDED_OUT_JACK_ID(cable) SLATE_USB_MIDI_JACK_ID(cable, SLATE_USB_MIDI_JACK_EMBEDDED_OUT_OFFSET)
#define SLATE_USB_EXTERNAL_OUT_JACK_ID(cable) SLATE_USB_MIDI_JACK_ID(cable, SLATE_USB_MIDI_JACK_EXTERNAL_OUT_OFFSET)
#define SLATE_USB_SELF_POWERED_ATTRIBUTES UINT32_C(0xC0)
#define SLATE_USB_BUS_CURRENT_2MA_UNITS UINT32_C(50)
#define SLATE_USB_BULK_TRANSFER UINT32_C(2)
#define SLATE_USB_MANUFACTURER_STRING_INDEX UINT32_C(1)
#define SLATE_USB_PRODUCT_STRING_INDEX UINT32_C(2)
#define SLATE_USB_MUSICAL_JACK_STRING_INDEX UINT32_C(3)
#define SLATE_USB_EDITOR_JACK_STRING_INDEX UINT32_C(4)
#define SLATE_USB_ENGLISH_US UINT32_C(0x0409)
#define SLATE_USB_LANGUAGE_DESCRIPTOR_BYTES UINT32_C(4)
#define SLATE_USB_STRING_DESCRIPTOR_HEADER_BYTES UINT32_C(2)
#define SLATE_USB_PRODUCT_DESCRIPTOR_BYTES (SLATE_USB_STRING_DESCRIPTOR_HEADER_BYTES + SLATE_USB_PRODUCT_NAME_UTF16LE_BYTES)
#define SLATE_USB_MANUFACTURER_DESCRIPTOR_BYTES UINT32_C(28)
#define SLATE_USB_EDITOR_JACK_DESCRIPTOR_BYTES (SLATE_USB_STRING_DESCRIPTOR_HEADER_BYTES + SLATE_USB_EDITOR_CABLE_NAME_UTF16LE_BYTES)
#define SLATE_USB_LOW_BYTE(value) ((value) & UINT8_MAX)
#define SLATE_USB_HIGH_BYTE(value) ((value) >> SLATE_USB_BITS_PER_BYTE)
#define CONFIGURATION_HEADER(bytes, interfaces) \
 SLATE_USB_CONFIGURATION_DESCRIPTOR_BYTES,SLATE_USB_CONFIGURATION_DESCRIPTOR, \
 SLATE_USB_LOW_BYTE(bytes),SLATE_USB_HIGH_BYTE(bytes), \
 interfaces,SLATE_USB_CONFIGURATION,0,SLATE_USB_SELF_POWERED_ATTRIBUTES,SLATE_USB_BUS_CURRENT_2MA_UNITS,
enum {
#if defined(SLATE_USB_STORAGE_DEVICE)
 serial_string_index=3, device_class=0, device_subclass=0, device_protocol=0
#else
 serial_string_index=0, device_class=0xEF, device_subclass=2, device_protocol=1
#endif
};
static const uint8_t device_descriptor[] = {
 SLATE_USB_DEVICE_DESCRIPTOR_BYTES,SLATE_USB_DEVICE_DESCRIPTOR,0,SLATE_USB_BCD_USB_HIGH,
 device_class,device_subclass,device_protocol,SLATE_USB_EP0_PACKET_BYTES,
 SLATE_USB_LOW_BYTE(SLATE_USB_TEST_VID),SLATE_USB_HIGH_BYTE(SLATE_USB_TEST_VID),
 SLATE_USB_LOW_BYTE(SLATE_USB_TEST_PID),SLATE_USB_HIGH_BYTE(SLATE_USB_TEST_PID),
 0,SLATE_USB_BCD_DEVICE_HIGH,SLATE_USB_MANUFACTURER_STRING_INDEX,SLATE_USB_PRODUCT_STRING_INDEX,serial_string_index,1
};
#if defined(SLATE_USB_STORAGE_DEVICE)
enum { storage_endpoint_bytes=7, storage_endpoint_count=2, mass_storage_class=8,
 scsi_transparent=6, bulk_only=0x50,
 storage_configuration_bytes=SLATE_USB_CONFIGURATION_DESCRIPTOR_BYTES+SLATE_USB_INTERFACE_DESCRIPTOR_BYTES+
 storage_endpoint_count*storage_endpoint_bytes };
#else
enum {
 audio_header_bytes=9, clock_source_bytes=8, input_terminal_bytes=17, output_terminal_bytes=12,
 audio_control_bytes=audio_header_bytes+clock_source_bytes+input_terminal_bytes+output_terminal_bytes,
 audio_stream_header_bytes=16, pcm_format_bytes=6, audio_endpoint_bytes=7, audio_endpoint_class_bytes=8,
 audio_capture_bytes=SLATE_USB_INTERFACE_DESCRIPTOR_BYTES*2+audio_stream_header_bytes+
  pcm_format_bytes+audio_endpoint_bytes+audio_endpoint_class_bytes,
 midi_configuration_bytes=SLATE_USB_CONFIGURATION_DESCRIPTOR_BYTES+SLATE_USB_INTERFACE_ASSOCIATION_BYTES+
  SLATE_USB_INTERFACE_DESCRIPTOR_BYTES*2+audio_header_bytes+SLATE_USB_MIDI_HEADER_TOTAL_BYTES,
 audio_configuration_bytes=midi_configuration_bytes+SLATE_USB_INTERFACE_ASSOCIATION_BYTES+SLATE_USB_INTERFACE_DESCRIPTOR_BYTES+
  audio_control_bytes+audio_capture_bytes,
 audio_stream_subclass=2, clock_source_subtype=0x0A, input_terminal_subtype=2, output_terminal_subtype=3,
 format_type_subtype=2, pcm_type_i=1, pcm_format_bit=1, io_box_category=8,
 internal_sof_clock=0x05, read_only_frequency_and_validity=0x05,
 terminal_line_connector=0x0603, terminal_usb_streaming=0x0101, stereo_left_right=3,
 isochronous_synchronous_data=0x0d, frame_interval=1
};
#endif
#if defined(SLATE_USB_STORAGE_DEVICE)
static const uint8_t configuration_descriptor[] = {
 CONFIGURATION_HEADER(storage_configuration_bytes,SLATE_USB_INTERFACE_COUNT)
 SLATE_USB_INTERFACE_DESCRIPTOR_BYTES,SLATE_USB_INTERFACE_DESCRIPTOR,0,0,storage_endpoint_count,mass_storage_class,scsi_transparent,bulk_only,0,
 storage_endpoint_bytes,SLATE_USB_ENDPOINT_DESCRIPTOR,SLATE_USB_BULK_OUT,SLATE_USB_BULK_TRANSFER,SLATE_USB_BULK_MAX_PACKET_BYTES,0,0,
 storage_endpoint_bytes,SLATE_USB_ENDPOINT_DESCRIPTOR,SLATE_USB_BULK_IN,SLATE_USB_BULK_TRANSFER,SLATE_USB_BULK_MAX_PACKET_BYTES,0,0
};
#else
#define FUNCTION_ASSOCIATION(first, count, subclass, protocol) \
 SLATE_USB_INTERFACE_ASSOCIATION_BYTES,SLATE_USB_INTERFACE_ASSOCIATION_DESCRIPTOR,first,count,SLATE_USB_AUDIO_CLASS,subclass,protocol,0,
#define U32_BYTES(value) SLATE_USB_LOW_BYTE(value),SLATE_USB_LOW_BYTE((value)>>SLATE_USB_BITS_PER_BYTE), \
 SLATE_USB_LOW_BYTE((value)>>(SLATE_USB_BITS_PER_BYTE+SLATE_USB_BITS_PER_BYTE)),SLATE_USB_HIGH_BYTE((value)>>(SLATE_USB_BITS_PER_BYTE+SLATE_USB_BITS_PER_BYTE))

/* USB MIDI 1.0 topology per cable: OUT -> embedded IN -> external OUT;
 * external IN -> embedded OUT -> IN. Cable 0 carries musical traffic and SysEx; cable 1 carries editor SysEx only. */
#define MIDI_CABLE_JACKS(cable, string) \
 SLATE_USB_MIDI_IN_JACK_BYTES,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,SLATE_USB_MIDI_IN_JACK_SUBTYPE,SLATE_USB_EMBEDDED_JACK,SLATE_USB_EMBEDDED_IN_JACK_ID(cable),string, \
 SLATE_USB_MIDI_IN_JACK_BYTES,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,SLATE_USB_MIDI_IN_JACK_SUBTYPE,SLATE_USB_EXTERNAL_JACK,SLATE_USB_EXTERNAL_IN_JACK_ID(cable),string, \
 SLATE_USB_MIDI_OUT_JACK_BYTES,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,SLATE_USB_MIDI_OUT_JACK_SUBTYPE,SLATE_USB_EMBEDDED_JACK,SLATE_USB_EMBEDDED_OUT_JACK_ID(cable),1,SLATE_USB_EXTERNAL_IN_JACK_ID(cable),1,string, \
 SLATE_USB_MIDI_OUT_JACK_BYTES,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,SLATE_USB_MIDI_OUT_JACK_SUBTYPE,SLATE_USB_EXTERNAL_JACK,SLATE_USB_EXTERNAL_OUT_JACK_ID(cable),1,SLATE_USB_EMBEDDED_IN_JACK_ID(cable),1,string,

#define MIDI_INTERFACES \
 FUNCTION_ASSOCIATION(SLATE_USB_MIDI_CONTROL_INTERFACE,SLATE_USB_MIDI_INTERFACE_COUNT,SLATE_USB_AUDIO_FUNCTION_SUBCLASS,0) \
 SLATE_USB_INTERFACE_DESCRIPTOR_BYTES,SLATE_USB_INTERFACE_DESCRIPTOR,SLATE_USB_MIDI_CONTROL_INTERFACE,0,0,SLATE_USB_AUDIO_CLASS,SLATE_USB_AUDIO_CONTROL_SUBCLASS,0,0, \
 audio_header_bytes,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,SLATE_USB_HEADER_SUBTYPE,0,SLATE_USB_BCD_AUDIO_HIGH, \
 audio_header_bytes,0,1,SLATE_USB_MIDI_INTERFACE, \
 SLATE_USB_INTERFACE_DESCRIPTOR_BYTES,SLATE_USB_INTERFACE_DESCRIPTOR,SLATE_USB_MIDI_INTERFACE,0,SLATE_USB_MIDI_ENDPOINT_COUNT,SLATE_USB_AUDIO_CLASS,SLATE_USB_MIDI_STREAMING_SUBCLASS,0,0, \
 SLATE_USB_MIDI_HEADER_BYTES,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,SLATE_USB_HEADER_SUBTYPE,0,SLATE_USB_BCD_AUDIO_HIGH,SLATE_USB_LOW_BYTE(SLATE_USB_MIDI_HEADER_TOTAL_BYTES),SLATE_USB_HIGH_BYTE(SLATE_USB_MIDI_HEADER_TOTAL_BYTES), \
 MIDI_CABLE_JACKS(0,SLATE_USB_MUSICAL_JACK_STRING_INDEX) \
 MIDI_CABLE_JACKS(1,SLATE_USB_EDITOR_JACK_STRING_INDEX) \
 SLATE_USB_ENDPOINT_DESCRIPTOR_BYTES,SLATE_USB_ENDPOINT_DESCRIPTOR,SLATE_USB_BULK_OUT,SLATE_USB_BULK_TRANSFER,SLATE_USB_BULK_MAX_PACKET_BYTES,0,0,0,0, \
 SLATE_USB_MIDI_ENDPOINT_BYTES,SLATE_USB_CLASS_ENDPOINT_DESCRIPTOR,SLATE_USB_HEADER_SUBTYPE,SLATE_USB_MIDI_CABLE_COUNT,SLATE_USB_EMBEDDED_IN_JACK_ID(0),SLATE_USB_EMBEDDED_IN_JACK_ID(1), \
 SLATE_USB_ENDPOINT_DESCRIPTOR_BYTES,SLATE_USB_ENDPOINT_DESCRIPTOR,SLATE_USB_BULK_IN,SLATE_USB_BULK_TRANSFER,SLATE_USB_BULK_MAX_PACKET_BYTES,0,0,0,0, \
 SLATE_USB_MIDI_ENDPOINT_BYTES,SLATE_USB_CLASS_ENDPOINT_DESCRIPTOR,SLATE_USB_HEADER_SUBTYPE,SLATE_USB_MIDI_CABLE_COUNT,SLATE_USB_EMBEDDED_OUT_JACK_ID(0),SLATE_USB_EMBEDDED_OUT_JACK_ID(1),

static const uint8_t midi_configuration_descriptor[] = {
 CONFIGURATION_HEADER(midi_configuration_bytes,SLATE_USB_MIDI_INTERFACE_COUNT)
 MIDI_INTERFACES
};

static const uint8_t audio_configuration_descriptor[] = {
 CONFIGURATION_HEADER(audio_configuration_bytes,SLATE_USB_INTERFACE_COUNT)
 MIDI_INTERFACES
 FUNCTION_ASSOCIATION(SLATE_USB_AUDIO_CONTROL_INTERFACE,SLATE_USB_INTERFACE_COUNT-SLATE_USB_AUDIO_CONTROL_INTERFACE,SLATE_USB_AUDIO_FUNCTION_SUBCLASS,SLATE_USB_AUDIO2_PROTOCOL)
 SLATE_USB_INTERFACE_DESCRIPTOR_BYTES,SLATE_USB_INTERFACE_DESCRIPTOR,SLATE_USB_AUDIO_CONTROL_INTERFACE,0,0,SLATE_USB_AUDIO_CLASS,SLATE_USB_AUDIO_CONTROL_SUBCLASS,SLATE_USB_AUDIO2_PROTOCOL,0,
 audio_header_bytes,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,SLATE_USB_HEADER_SUBTYPE,0,SLATE_USB_BCD_AUDIO2_HIGH,io_box_category,
 SLATE_USB_LOW_BYTE(audio_control_bytes),SLATE_USB_HIGH_BYTE(audio_control_bytes),0,
 clock_source_bytes,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,clock_source_subtype,SLATE_USB_AUDIO_CLOCK_ID,internal_sof_clock,read_only_frequency_and_validity,0,0,
 input_terminal_bytes,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,input_terminal_subtype,SLATE_USB_AUDIO_INPUT_TERMINAL_ID,
 SLATE_USB_LOW_BYTE(terminal_line_connector),SLATE_USB_HIGH_BYTE(terminal_line_connector),0,SLATE_USB_AUDIO_CLOCK_ID,
 SLATE_USB_AUDIO_CHANNELS,U32_BYTES(stereo_left_right),0,0,0,0,
 output_terminal_bytes,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,output_terminal_subtype,SLATE_USB_AUDIO_OUTPUT_TERMINAL_ID,
 SLATE_USB_LOW_BYTE(terminal_usb_streaming),SLATE_USB_HIGH_BYTE(terminal_usb_streaming),0,SLATE_USB_AUDIO_INPUT_TERMINAL_ID,SLATE_USB_AUDIO_CLOCK_ID,0,0,0,
 SLATE_USB_INTERFACE_DESCRIPTOR_BYTES,SLATE_USB_INTERFACE_DESCRIPTOR,SLATE_USB_AUDIO_INTERFACE,0,0,SLATE_USB_AUDIO_CLASS,audio_stream_subclass,SLATE_USB_AUDIO2_PROTOCOL,0,
 SLATE_USB_INTERFACE_DESCRIPTOR_BYTES,SLATE_USB_INTERFACE_DESCRIPTOR,SLATE_USB_AUDIO_INTERFACE,1,1,SLATE_USB_AUDIO_CLASS,audio_stream_subclass,SLATE_USB_AUDIO2_PROTOCOL,0,
 audio_stream_header_bytes,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,SLATE_USB_HEADER_SUBTYPE,SLATE_USB_AUDIO_OUTPUT_TERMINAL_ID,0,pcm_type_i,
 U32_BYTES(pcm_format_bit),SLATE_USB_AUDIO_CHANNELS,U32_BYTES(stereo_left_right),0,
 pcm_format_bytes,SLATE_USB_CLASS_INTERFACE_DESCRIPTOR,format_type_subtype,pcm_type_i,
 SLATE_USB_AUDIO_SAMPLE_BYTES,SLATE_USB_AUDIO_SAMPLE_BYTES*SLATE_USB_BITS_PER_BYTE,
 audio_endpoint_bytes,SLATE_USB_ENDPOINT_DESCRIPTOR,SLATE_USB_AUDIO_IN,isochronous_synchronous_data,
 SLATE_USB_LOW_BYTE(SLATE_USB_AUDIO_PACKET_BYTES),SLATE_USB_HIGH_BYTE(SLATE_USB_AUDIO_PACKET_BYTES),frame_interval,
 audio_endpoint_class_bytes,SLATE_USB_CLASS_ENDPOINT_DESCRIPTOR,SLATE_USB_HEADER_SUBTYPE,0,0,0,0,0
};
#endif
#if defined(SLATE_USB_STORAGE_DEVICE)
_Static_assert(sizeof(configuration_descriptor)==storage_configuration_bytes,"storage configuration size");
#else
_Static_assert(sizeof(midi_configuration_descriptor)==midi_configuration_bytes,"MIDI configuration size");
_Static_assert(sizeof(audio_configuration_descriptor)==audio_configuration_bytes,"audio configuration size");
#endif
static const uint8_t language_descriptor[] = {SLATE_USB_LANGUAGE_DESCRIPTOR_BYTES,SLATE_USB_STRING_DESCRIPTOR,SLATE_USB_LOW_BYTE(SLATE_USB_ENGLISH_US),SLATE_USB_HIGH_BYTE(SLATE_USB_ENGLISH_US)};
static const uint8_t product_descriptor[] = {SLATE_USB_PRODUCT_DESCRIPTOR_BYTES,SLATE_USB_STRING_DESCRIPTOR,SLATE_USB_PRODUCT_NAME_UTF16LE};
#if !defined(SLATE_USB_STORAGE_DEVICE)
static const uint8_t editor_jack_descriptor[] = {SLATE_USB_EDITOR_JACK_DESCRIPTOR_BYTES,SLATE_USB_STRING_DESCRIPTOR,SLATE_USB_EDITOR_CABLE_NAME_UTF16LE};
#endif
static const uint8_t manufacturer_descriptor[] = {SLATE_USB_MANUFACTURER_DESCRIPTOR_BYTES,SLATE_USB_STRING_DESCRIPTOR,'P',0,'a',0,'w',0,'e',0,'l',0,' ',0,'M',0,'a',0,'r',0,'c',0,'z',0,'a',0,'k',0};
_Static_assert(sizeof(device_descriptor)==SLATE_USB_DEVICE_DESCRIPTOR_BYTES,"device descriptor size");
_Static_assert(sizeof(product_descriptor)==SLATE_USB_PRODUCT_DESCRIPTOR_BYTES,"product string size");
_Static_assert(sizeof(manufacturer_descriptor)==SLATE_USB_MANUFACTURER_DESCRIPTOR_BYTES,"manufacturer string size");
#if !defined(SLATE_USB_STORAGE_DEVICE)
_Static_assert(sizeof(editor_jack_descriptor)==SLATE_USB_EDITOR_JACK_DESCRIPTOR_BYTES,"editor jack string size");
#endif
#if defined(SLATE_USB_STORAGE_DEVICE)
#define SLATE_F405_UID_BASE UINT32_C(0x1fff7a10)
enum { uid_words=3, nibble_bits=4, hex_mask=15, utf16_bytes=2, descriptor_prefix=2,
       digits_per_word=sizeof(uint32_t)*SLATE_USB_BITS_PER_BYTE/nibble_bits,
       serial_descriptor_bytes=descriptor_prefix+uid_words*digits_per_word*utf16_bytes };
uint8_t slate_usb_drive_serial[serial_descriptor_bytes];
static const uint8_t* drive_serial(uint16_t* length) {
 const char digits[]="0123456789ABCDEF";
 unsigned offset=descriptor_prefix;
 slate_usb_drive_serial[0]=serial_descriptor_bytes;
 slate_usb_drive_serial[1]=SLATE_USB_STRING_DESCRIPTOR;
 for(unsigned word=0;word<uid_words;++word) {
  const uint32_t id=SLATE_REGISTER(SLATE_F405_UID_BASE+word*sizeof(uint32_t));
  for(unsigned digit=digits_per_word;digit>0;--digit) {
   slate_usb_drive_serial[offset]=(uint8_t)digits[(id>>((digit-1)*nibble_bits))&hex_mask];
   offset+=utf16_bytes;
  }
 }
 *length=serial_descriptor_bytes;
 return slate_usb_drive_serial;
}
#endif
#if defined(SLATE_USB_STORAGE_DEVICE)
const uint8_t* slate_usb_descriptor(uint8_t type,uint8_t index,uint16_t language,uint16_t* length) {
#else
const uint8_t* slate_usb_descriptor(uint8_t type,uint8_t index,uint16_t language,int audio_enabled,uint16_t* length) {
#endif
 if(length==0) return 0;
 *length=0;
 if(type==SLATE_USB_DEVICE_DESCRIPTOR && index==0 && language==0) { *length=sizeof(device_descriptor);return device_descriptor; }
 if(type==SLATE_USB_CONFIGURATION_DESCRIPTOR && index==0 && language==0) {
#if defined(SLATE_USB_STORAGE_DEVICE)
  *length=sizeof(configuration_descriptor);
  return configuration_descriptor;
#else
  if(audio_enabled) {
   *length=sizeof(audio_configuration_descriptor);
   return audio_configuration_descriptor;
  }
  *length=sizeof(midi_configuration_descriptor);
  return midi_configuration_descriptor;
#endif
 }
 if(type!=SLATE_USB_STRING_DESCRIPTOR) return 0;
 if(index==0) { *length=sizeof(language_descriptor);return language_descriptor; }
 if(language!=SLATE_USB_ENGLISH_US) return 0;
#if defined(SLATE_USB_STORAGE_DEVICE)
 if(index==serial_string_index) return drive_serial(length);
#else
 if(index==SLATE_USB_MUSICAL_JACK_STRING_INDEX) { *length=sizeof(product_descriptor);return product_descriptor; }
 if(index==SLATE_USB_EDITOR_JACK_STRING_INDEX) { *length=sizeof(editor_jack_descriptor);return editor_jack_descriptor; }
#endif
 if(index==SLATE_USB_MANUFACTURER_STRING_INDEX) { *length=sizeof(manufacturer_descriptor);return manufacturer_descriptor; }
 if(index==SLATE_USB_PRODUCT_STRING_INDEX) { *length=sizeof(product_descriptor);return product_descriptor; }
 return 0;
}
