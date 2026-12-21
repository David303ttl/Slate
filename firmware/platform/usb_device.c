/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_device.h"
#include "usb_registers.h"
#include "usb_fifo.h"
#include "usb_ep0.h"
#include "usb_bulk.h"
#include "midi_capture.h"
#include "board_pins.h"
#include "gpio.h"
#include "timebase.h"
#include "synchronization.h"
#include "interrupts.h"
#include "nvic.h"
#include "register_wait.h"
#include "saturating_counter.h"
#include "cycles.h"
#include "timing.h"
#if !defined(SLATE_USB_STORAGE_DEVICE)
#include "usb_audio_endpoint.h"
#endif
enum { SLATE_USB_INITIALIZATION_POLLS = 100000U };
struct slate_usb_core_state {
 uint32_t reset_started_us;
 uint32_t enumeration_started_us;
 uint32_t resets;
 uint32_t faults;
 volatile uint8_t reset_pending;
 volatile uint8_t enumeration_complete;
 volatile uint8_t enumeration_armed;
 volatile uint8_t failed;
 uint8_t last_fault;
 uint8_t recovery_attempts;
#if !defined(SLATE_USB_STORAGE_DEVICE)
 uint8_t reconnecting;
 uint32_t disconnected_us;
#endif
};
struct slate_usb_core_state slate_usb_core_state;
_Static_assert(SLATE_USB_BULK_FIFO_END<=SLATE_USB_AVAILABLE_FIFO_WORDS,"USB FIFO allocation");
_Static_assert(SLATE_USB_EP0_PACKET_BYTES%SLATE_MIDI_USB_PACKET_BYTES==0,"USB MIDI packet framing");
static void usb_irq_disable(void) {
 slate_nvic_disable(SLATE_IRQ_OTG_FS);
 slate_platform_synchronize();
}
/* Quiesces the core and records the site. Initialization failures latch; runtime faults reconnect
 * until the attempt limit is spent, then latch. The attempt count resets on enumeration. */
static void usb_fault(enum slate_usb_fault_site site) {
 SLATE_REGISTER(SLATE_USB_GAHBCFG)=0;
 SLATE_REGISTER(SLATE_USB_GINTMSK)=0;
 SLATE_REGISTER(SLATE_USB_DCTL)|=SLATE_USB_SOFT_DISCONNECT;
 usb_irq_disable();
 slate_usb_bulk_fault();
 slate_usb_core_state.last_fault=(uint8_t)site;
 slate_usb_core_state.faults=slate_saturating_increment(slate_usb_core_state.faults);
#if defined(SLATE_USB_STORAGE_DEVICE)
 slate_usb_core_state.failed=1;
#else
 slate_usb_audio_bus_reset();
 if(site==SLATE_USB_FAULT_INITIALIZATION || slate_usb_core_state.recovery_attempts>=SLATE_USB_RECOVERY_ATTEMPT_LIMIT)
  slate_usb_core_state.failed=1;
 else {
  ++slate_usb_core_state.recovery_attempts;
  slate_usb_core_state.disconnected_us=slate_platform_time_us();
  slate_usb_core_state.reconnecting=1;
 }
#endif
}
static int usb_quiesced(void) {
#if defined(SLATE_USB_STORAGE_DEVICE)
 return slate_usb_core_state.failed!=0;
#else
 return slate_usb_core_state.failed!=0 || slate_usb_core_state.reconnecting!=0;
#endif
}
static void prepare_controller_reset(void) {
 SLATE_REGISTER(SLATE_USB_DAINTMSK)=0;
 SLATE_REGISTER(SLATE_USB_GRSTCTL)=SLATE_USB_FIFO_FLUSH_MASK|SLATE_USB_TX_FLUSH_ALL;
 SLATE_REGISTER(SLATE_USB_GINTMSK)&=~SLATE_USB_IRQ_RX_FIFO;
 slate_usb_core_state.reset_started_us=slate_platform_time_us();
 slate_usb_core_state.reset_pending=1;
 slate_usb_core_state.enumeration_complete=0;
}
static void begin_bus_reset(void) {
 slate_usb_ep0_bus_reset();
 slate_usb_bulk_bus_reset();
#if !defined(SLATE_USB_STORAGE_DEVICE)
 slate_usb_audio_bus_reset();
#endif
 prepare_controller_reset();
 if(!slate_usb_core_state.enumeration_armed) {
  slate_usb_core_state.enumeration_armed=1;
  slate_usb_core_state.enumeration_started_us=slate_platform_time_us();
 }
 slate_usb_core_state.resets=slate_saturating_increment(slate_usb_core_state.resets);
}
static int finish_reset(void) {
 if((SLATE_REGISTER(SLATE_USB_GRSTCTL)&SLATE_USB_FIFO_FLUSH_MASK)!=0) {
  if(slate_usb_stage_expired(slate_usb_core_state.reset_started_us)) usb_fault(SLATE_USB_FAULT_RESET_FLUSH);
  return 0;
 }
 if(!slate_usb_core_state.enumeration_complete) {
#if !defined(SLATE_USB_STORAGE_DEVICE)
  /* The timeout starts at the first host reset, so an unplugged device stays idle without a fault. */
  if(slate_usb_core_state.enumeration_armed &&
     slate_platform_time_us()-slate_usb_core_state.enumeration_started_us>=SLATE_USB_ENUMERATION_TIMEOUT_US)
   usb_fault(SLATE_USB_FAULT_ENUMERATION);
#endif
  return 0;
 }
 SLATE_REGISTER(SLATE_USB_DIEPMSK)=SLATE_USB_EP_TRANSFER_COMPLETE;
 SLATE_REGISTER(SLATE_USB_DOEPMSK)=SLATE_USB_EP_TRANSFER_COMPLETE|SLATE_USB_EP_SETUP_COMPLETE;
 SLATE_REGISTER(SLATE_USB_DAINTMSK)=SLATE_USB_EP0_INTERRUPT_MASK;
 slate_usb_ep0_activate();
 SLATE_REGISTER(SLATE_USB_GINTMSK)|=SLATE_USB_IRQ_RX_FIFO;
 slate_usb_core_state.reset_pending=0;
 return 1;
}
int slate_platform_usb_init(void) {
 slate_usb_core_state=(struct slate_usb_core_state){0};
 slate_usb_ep0_init();
 slate_usb_bulk_init();
 usb_irq_disable();
 slate_gpio_enable_ports(SLATE_GPIOA_CLOCK_ENABLE);
 slate_gpio_configure(SLATE_USB_GPIO_PORT,SLATE_USB_GPIO_DM_PIN,SLATE_GPIO_ALTERNATE_MODE,SLATE_GPIO_FAST_SPEED,SLATE_USB_GPIO_ALTERNATE_FUNCTION);
 slate_gpio_configure(SLATE_USB_GPIO_PORT,SLATE_USB_GPIO_DP_PIN,SLATE_GPIO_ALTERNATE_MODE,SLATE_GPIO_FAST_SPEED,SLATE_USB_GPIO_ALTERNATE_FUNCTION);
 SLATE_REGISTER(SLATE_RCC_AHB2_ENABLE)|=SLATE_USB_RCC_CLOCK;
 SLATE_REGISTER(SLATE_RCC_AHB2_RESET)|=SLATE_USB_RCC_CLOCK;
 SLATE_REGISTER(SLATE_RCC_AHB2_RESET)&=~SLATE_USB_RCC_CLOCK;
 SLATE_REGISTER(SLATE_USB_GAHBCFG)=0;
 SLATE_REGISTER(SLATE_USB_DCTL)=SLATE_USB_SOFT_DISCONNECT;
 SLATE_REGISTER(SLATE_USB_GUSBCFG)=SLATE_USB_FS_PHY_SELECT;
 if(!slate_register_wait(SLATE_USB_GRSTCTL,SLATE_USB_AHB_IDLE,SLATE_USB_AHB_IDLE,SLATE_USB_INITIALIZATION_POLLS)) {
  usb_fault(SLATE_USB_FAULT_INITIALIZATION);return 0;
 }
 SLATE_REGISTER(SLATE_USB_GRSTCTL)|=SLATE_USB_CORE_RESET;
 if(!slate_register_wait(SLATE_USB_GRSTCTL,SLATE_USB_CORE_RESET,0,SLATE_USB_INITIALIZATION_POLLS) ||
    !slate_platform_wait_us(SLATE_USB_RESET_SETTLE_US) ||
    !slate_register_wait(SLATE_USB_GRSTCTL,SLATE_USB_AHB_IDLE,SLATE_USB_AHB_IDLE,SLATE_USB_INITIALIZATION_POLLS)) {
  usb_fault(SLATE_USB_FAULT_INITIALIZATION);return 0;
 }
 SLATE_REGISTER(SLATE_USB_DCTL)=SLATE_USB_SOFT_DISCONNECT;
 SLATE_REGISTER(SLATE_USB_PCGCCTL)=0;
 SLATE_REGISTER(SLATE_USB_GCCFG)=SLATE_USB_PHY_NO_VBUS_SENSE;
 SLATE_REGISTER(SLATE_USB_GUSBCFG)=SLATE_USB_FORCE_FS_DEVICE;
 if(!slate_platform_wait_us(SLATE_USB_MODE_SETTLE_US) ||
    (SLATE_REGISTER(SLATE_USB_GINTSTS)&SLATE_USB_CURRENT_MODE_HOST)!=0) {
  usb_fault(SLATE_USB_FAULT_INITIALIZATION);return 0;
 }
 SLATE_REGISTER(SLATE_USB_DCTL)=SLATE_USB_SOFT_DISCONNECT;
 SLATE_REGISTER(SLATE_USB_DCFG)=SLATE_USB_FS_DEVICE_SPEED;
 SLATE_REGISTER(SLATE_USB_GRXFSIZ)=SLATE_USB_RX_FIFO_WORDS;
 SLATE_REGISTER(SLATE_USB_TX0FSIZ)=(SLATE_USB_TX_FIFO_WORDS<<SLATE_USB_FIFO_DEPTH_SHIFT)|SLATE_USB_RX_FIFO_WORDS;
 SLATE_REGISTER(SLATE_USB_TX1FSIZ)=(SLATE_USB_TX_FIFO_WORDS<<SLATE_USB_FIFO_DEPTH_SHIFT)|
  (SLATE_USB_RX_FIFO_WORDS+SLATE_USB_TX_FIFO_WORDS);
#if !defined(SLATE_USB_STORAGE_DEVICE)
 SLATE_REGISTER(SLATE_USB_TX2FSIZ)=(SLATE_USB_AUDIO_FIFO_WORDS<<SLATE_USB_FIFO_DEPTH_SHIFT)|SLATE_USB_BULK_FIFO_END;
 slate_usb_audio_bus_reset();
#endif
 slate_usb_ep0_reset_hardware();
 slate_usb_bulk_reset_hardware();
 prepare_controller_reset();
 if(!slate_register_wait(SLATE_USB_GRSTCTL,SLATE_USB_FIFO_FLUSH_MASK,0,SLATE_USB_INITIALIZATION_POLLS)) {
  if(!slate_usb_core_state.failed) usb_fault(SLATE_USB_FAULT_INITIALIZATION);
  return 0;
 }
 SLATE_REGISTER(SLATE_USB_GINTSTS)=UINT32_MAX;
 SLATE_REGISTER(SLATE_USB_GOTGINT)=UINT32_MAX;
 SLATE_REGISTER(SLATE_USB_GINTMSK)=SLATE_USB_IRQ_MASK&~SLATE_USB_IRQ_RX_FIFO;
 slate_nvic_set_priority(SLATE_IRQ_OTG_FS,SLATE_USB_NVIC_URGENCY);
 slate_nvic_clear_pending(SLATE_IRQ_OTG_FS);
 SLATE_REGISTER(SLATE_USB_GAHBCFG)=SLATE_USB_GLOBAL_INTERRUPT;
 SLATE_REGISTER(SLATE_USB_DCTL)&=~SLATE_USB_SOFT_DISCONNECT;
 slate_nvic_enable(SLATE_IRQ_OTG_FS);
 return 1;
}
static void service_ep0(void) {
 if(slate_usb_ep0_service()) {
  usb_fault(SLATE_USB_FAULT_CONTROL);
  return;
 }
 struct slate_usb_bulk_configuration configuration;
 if(slate_usb_ep0_take_bulk_configuration(&configuration))
  slate_usb_bulk_begin_change(&configuration);
}
#if !defined(SLATE_USB_STORAGE_DEVICE)
struct slate_usb_audio_mode slate_platform_usb_audio_mode(void) {
 return (struct slate_usb_audio_mode){(uint8_t)slate_usb_ep0_audio_enabled(),
                                     slate_usb_core_state.reconnecting, slate_usb_core_state.failed};
}
void slate_platform_usb_audio_set(int enabled) {
 if(slate_usb_core_state.failed || slate_usb_core_state.reconnecting ||
    (enabled!=0)==slate_usb_ep0_audio_enabled()) return;
 usb_irq_disable();
 SLATE_REGISTER(SLATE_USB_DCTL)|=SLATE_USB_SOFT_DISCONNECT;
 SLATE_REGISTER(SLATE_USB_GINTMSK)=0;
 SLATE_REGISTER(SLATE_USB_DAINTMSK)=0;
 slate_usb_bulk_suspend();
 slate_usb_audio_bus_reset();
 slate_usb_audio_service();
 slate_usb_ep0_set_audio_enabled(enabled);
 slate_usb_core_state.disconnected_us=slate_platform_time_us();
 slate_usb_core_state.reconnecting=1;
}
static void service_reconnect(void) {
 const uint32_t now_us=slate_platform_time_us();
 if(now_us-slate_usb_core_state.disconnected_us<SLATE_USB_RECONNECT_DISCONNECT_US) return;
 slate_usb_core_state.reconnecting=0;
 slate_usb_core_state.reset_started_us=now_us;
 slate_usb_core_state.reset_pending=1;
 slate_usb_core_state.enumeration_complete=0;
 slate_usb_core_state.enumeration_armed=0;
 SLATE_REGISTER(SLATE_USB_GAHBCFG)=SLATE_USB_GLOBAL_INTERRUPT;
 SLATE_REGISTER(SLATE_USB_GINTSTS)=UINT32_MAX;
 SLATE_REGISTER(SLATE_USB_GOTGINT)=UINT32_MAX;
 slate_nvic_clear_pending(SLATE_IRQ_OTG_FS);
 SLATE_REGISTER(SLATE_USB_GINTMSK)=SLATE_USB_IRQ_MASK&~SLATE_USB_IRQ_RX_FIFO;
 SLATE_REGISTER(SLATE_USB_DCTL)&=~SLATE_USB_SOFT_DISCONNECT;
 slate_nvic_enable(SLATE_IRQ_OTG_FS);
}
#endif
void slate_platform_usb_service(void) {
 if(slate_usb_core_state.failed) {
#if !defined(SLATE_USB_STORAGE_DEVICE)
  slate_usb_audio_service();
#endif
  return;
 }
#if !defined(SLATE_USB_STORAGE_DEVICE)
 if(slate_usb_core_state.reconnecting) {
  service_reconnect();
  return;
 }
#endif
 usb_irq_disable();
 if(slate_usb_core_state.reset_pending) (void)finish_reset();
 else if(slate_usb_ep0_has_priority()) service_ep0();
 else {
  const int bulk_result=slate_usb_bulk_service();
  if(bulk_result<0) usb_fault(SLATE_USB_FAULT_BULK);
  else if(bulk_result==0) service_ep0();
 }
#if !defined(SLATE_USB_STORAGE_DEVICE)
 if(!usb_quiesced()) slate_usb_audio_service();
#endif
 slate_platform_synchronize();
 if(!usb_quiesced()) slate_nvic_enable(SLATE_IRQ_OTG_FS);
#if !defined(SLATE_USB_STORAGE_DEVICE)
 slate_usb_audio_prepare();
#endif
}
static void receive_packet(void) {
 const uint32_t status=SLATE_REGISTER(SLATE_USB_GRXSTSP);
 const uint32_t number=status&SLATE_USB_RX_ENDPOINT_MASK;
 const uint32_t count=(status>>SLATE_USB_RX_BYTES_SHIFT)&SLATE_USB_RX_BYTES_MASK;
 const uint32_t kind=(status>>SLATE_USB_RX_STATUS_SHIFT)&SLATE_USB_RX_STATUS_MASK;
 if(count>SLATE_USB_EP0_PACKET_BYTES) {
  usb_fault(SLATE_USB_FAULT_RECEIVE);
  return;
 }
 uint8_t packet[SLATE_USB_EP0_PACKET_BYTES];
 slate_usb_fifo_read(packet,count);
 if(kind==SLATE_USB_RX_SETUP_DATA && number==0 && count==SLATE_USB_SETUP_BYTES)
  slate_usb_ep0_receive_setup(packet);
 else if(kind==SLATE_USB_RX_OUT_DATA && number==SLATE_USB_BULK_OUT && slate_usb_bulk_is_configured())
  slate_usb_bulk_receive(packet,count,slate_platform_time_us());
 else if(kind==SLATE_USB_RX_OUT_DATA && number==0)
  slate_usb_ep0_receive_out(count);
}
#if defined(SLATE_TIMING)
static inline void service_usb_interrupt(void) {
#else
void OTG_FS_IRQHandler(void) {
#endif
 const uint32_t pending=SLATE_REGISTER(SLATE_USB_GINTSTS)&SLATE_REGISTER(SLATE_USB_GINTMSK);
 if(pending&SLATE_USB_IRQ_RESET) {
  SLATE_REGISTER(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_RESET;
  begin_bus_reset();
 }
 if(pending&SLATE_USB_IRQ_ENUMERATED) {
  SLATE_REGISTER(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_ENUMERATED;
  if((SLATE_REGISTER(SLATE_USB_DSTS)&SLATE_USB_ENUM_SPEED_MASK)!=SLATE_USB_ENUM_FS_48MHZ) {
   usb_fault(SLATE_USB_FAULT_SPEED);
   return;
  }
  slate_usb_core_state.enumeration_complete=1;
  slate_usb_core_state.enumeration_armed=0;
  slate_usb_core_state.recovery_attempts=0;
 }
 /* A bus reset discards endpoint completions but retains simultaneous speed detection. */
 if(pending&SLATE_USB_IRQ_RESET) return;
#if !defined(SLATE_USB_STORAGE_DEVICE)
 const uint32_t audio_irqs=pending&(SLATE_USB_IRQ_SOF|SLATE_USB_IRQ_INCOMPLETE_ISO_IN);
 if(audio_irqs) SLATE_REGISTER(SLATE_USB_GINTSTS)=audio_irqs;
 slate_usb_audio_interrupt(pending);
#endif
 if(pending&SLATE_USB_IRQ_SUSPEND) {
  SLATE_REGISTER(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_SUSPEND;
  slate_usb_bulk_suspend();
 }
 if(pending&SLATE_USB_IRQ_WAKE) {
  SLATE_REGISTER(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_WAKE;
  slate_usb_bulk_resume();
 }
 if(pending&SLATE_USB_IRQ_RX_FIFO) receive_packet();
 if(usb_quiesced()) return;
 if(pending&(SLATE_USB_IRQ_IN|SLATE_USB_IRQ_OUT)) {
  for(uint32_t number=0;number<SLATE_USB_OWNED_ENDPOINTS;++number) {
   const uint32_t input=SLATE_USB_IN_BASE+number*SLATE_USB_ENDPOINT_STRIDE+SLATE_USB_EP_INTERRUPT_OFFSET;
   const uint32_t output=SLATE_USB_OUT_BASE+number*SLATE_USB_ENDPOINT_STRIDE+SLATE_USB_EP_INTERRUPT_OFFSET;
   if(pending&SLATE_USB_IRQ_IN) {
    const uint32_t in_flags=SLATE_REGISTER(input);
    SLATE_REGISTER(input)=in_flags;
    if(number==0 && (in_flags&SLATE_USB_EP_TRANSFER_COMPLETE)) slate_usb_ep0_in_complete();
   }
   if(pending&SLATE_USB_IRQ_OUT) {
    const uint32_t out_flags=SLATE_REGISTER(output);
    SLATE_REGISTER(output)=out_flags;
    if(number==0 && (out_flags&SLATE_USB_EP_SETUP_COMPLETE)) slate_usb_ep0_setup_complete();
    if(number==SLATE_USB_BULK_ENDPOINT_NUMBER && (out_flags&SLATE_USB_EP_TRANSFER_COMPLETE))
     slate_usb_bulk_out_complete();
   }
  }
 }
}
#if defined(SLATE_TIMING)
void OTG_FS_IRQHandler(void) {
 const uint32_t start=slate_platform_cycles_now();
 service_usb_interrupt();
 slate_timing_record_usb_irq(start,slate_platform_cycles_now());
}
#endif
void slate_platform_usb_diagnostics(struct slate_usb_diagnostics* result) {
 if(result==0) return;
 const uint32_t mask=slate_platform_interrupt_save();
 result->resets=slate_usb_core_state.resets;
 result->faults=slate_usb_core_state.faults;
 result->last_fault=slate_usb_core_state.last_fault;
 struct slate_usb_ep0_diagnostics ep0;
 slate_usb_ep0_diagnostics(&ep0);
 result->setups=ep0.setups;
 result->setup_replacements=ep0.setup_replacements;
 result->in_completions=ep0.in_completions;
 result->request=ep0.request;
 result->value=ep0.value;
 result->configured=(uint32_t)slate_usb_bulk_is_configured();
 result->control_stage=slate_usb_core_state.reset_pending?SLATE_USB_TRANSFER_RESET:slate_usb_ep0_stage();
 slate_platform_interrupt_restore(mask);
}
#if !defined(SLATE_USB_STORAGE_DEVICE)
int slate_platform_usb_midi_tx_epoch(uint32_t* epoch) {
 const uint32_t mask=slate_platform_interrupt_save();
 const int result=slate_usb_bulk_midi_epoch(epoch) && !slate_usb_core_state.failed;
 slate_platform_interrupt_restore(mask);
 return result;
}
int slate_platform_usb_midi_write(const uint8_t* packets,uint32_t bytes,uint32_t epoch) {
 if(slate_usb_core_state.reconnecting) return -1;
 usb_irq_disable();
 const int result=slate_usb_core_state.failed?-1:slate_usb_bulk_midi_write(packets,bytes,epoch);
 slate_platform_synchronize();
 if(!slate_usb_core_state.failed) slate_nvic_enable(SLATE_IRQ_OTG_FS);
 return result;
}
#endif
