/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "usb_bulk.h"
#include "usb_device.h"
#include "usb_registers.h"
#include <array>
#include <cassert>
#include <map>

static std::map<uint32_t,uint32_t> registers;
extern "C" volatile uint32_t* test_platform_register(uint32_t address) { return &registers[address]; }
extern "C" uint32_t slate_platform_time_us() { return 0; }
extern "C" uint32_t slate_platform_interrupt_save() { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}

SLATE_TEST(bulk_send_receive_and_bus_reset) {
    const uint32_t input=SLATE_USB_IN_BASE+SLATE_USB_ENDPOINT_STRIDE;
    const uint32_t output=SLATE_USB_OUT_BASE+SLATE_USB_ENDPOINT_STRIDE;
    slate_usb_bulk_init();
    const slate_usb_bulk_configuration config{1,0,0,0};
    slate_usb_bulk_begin_change(&config);
    slate_usb_bulk_service();
    slate_usb_bulk_service();
    registers[SLATE_USB_GRSTCTL]=0;
    slate_usb_bulk_service();
    assert(slate_usb_bulk_is_configured());
    const auto epoch=slate_usb_drive_epoch();
    std::array<uint8_t,SLATE_USB_DRIVE_IN_BURST_BYTES> data{};
    registers[input+SLATE_USB_EP_FIFO_STATUS_OFFSET]=SLATE_USB_TX_FIFO_WORDS;
    assert(slate_usb_drive_send(data.data(),data.size(),epoch));
    assert(registers[input+SLATE_USB_EP_SIZE_OFFSET]==(data.size()/SLATE_USB_BULK_MAX_PACKET_BYTES*SLATE_USB_EP_PACKET_COUNT_ONE+data.size()));
    assert(!slate_usb_drive_send(data.data(),data.size()+1,epoch));
    constexpr uint8_t slots=8;
    for(uint8_t i=0;i<slots;++i) {
        registers[output]=0;
        if(i%2) slate_usb_bulk_out_complete();
        slate_usb_bulk_receive(&i,1,0);
        if(!(i%2)) slate_usb_bulk_out_complete();
        assert(bool(registers[output]&SLATE_USB_EP_ENABLE)==(i<slots-1));
    }
    assert(slate_usb_drive_receive(data.data(),epoch)==1 && data[0]==0);
    assert(registers[output]&SLATE_USB_EP_ENABLE);
    const uint8_t last=slots;
    slate_usb_bulk_receive(&last,1,0);
    slate_usb_bulk_out_complete();
    for(uint8_t i=1;i<=last;++i)
        assert(slate_usb_drive_receive(data.data(),epoch)==1 && data[0]==i);
    slate_usb_bulk_receive(&last,1,0);
    slate_usb_bulk_bus_reset();
    slate_usb_bulk_out_complete();
    assert(slate_usb_drive_receive(data.data(),epoch)<0);
    assert(slate_usb_drive_receive(data.data(),slate_usb_drive_epoch())<0);
}
