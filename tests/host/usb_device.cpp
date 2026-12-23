/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "platform_registers.h"
#include "usb_device.h"
#include "usb_registers.h"
#include "usb_fifo.h"
#include "usb_audio_endpoint.h"
#include "usb_audio_stream.h"
#include "usb_bulk.h"
#include "nvic.h"
#include "midi_capture.h"
#include "midi_service.h"
#include "midi_test_support.h"
#include <cassert>
#include <deque>
#include <vector>
#include <initializer_list>
#include <cstring>
#include <cstdio>
struct Register { uint32_t address; uint32_t value; };
static Register registers[96];
static uint32_t register_count;
static uint32_t now_us;
static bool stuck_reset;
static bool stuck_mode;
static bool reading_fifo;
static bool fifo_write_pending;
static uint32_t fifo_slot;
static uint32_t fifo_reads;
static uint32_t global_masks;
static bool tracking_endpoint_irq_accesses;
static uint32_t endpoint_in_irq_accesses;
static uint32_t endpoint_out_irq_accesses;
static uint32_t last_endpoint_in_irq_accesses;
static uint32_t last_endpoint_out_irq_accesses;
static std::deque<uint32_t> incoming;
static std::vector<uint8_t> transmitted;
static std::vector<uint8_t> packet_lengths;
static std::vector<uint32_t> midi_words;
static std::vector<uint8_t> editor_frame;
static uint8_t editor_cable;
static void accept_editor_frame(void*,slate_midi_port,uint8_t cable,uint32_t,const uint8_t* bytes,uint32_t count) {
    editor_cable=cable;
    editor_frame.assign(bytes,bytes+count);
}
static bool midi_fifo_pending;
static uint32_t midi_fifo_slot;
static std::vector<uint32_t> audio_words;
static bool audio_fifo_pending;
static uint32_t audio_fifo_slot;
static constexpr auto audio_input = SLATE_USB_IN_BASE + 2 * SLATE_USB_ENDPOINT_STRIDE;
extern "C" volatile uint32_t* test_platform_register(uint32_t address) {
    assert(global_masks==0);
    if(tracking_endpoint_irq_accesses) {
        for(uint32_t number=0;number<SLATE_USB_OWNED_ENDPOINTS;++number) {
            const uint32_t input=SLATE_USB_IN_BASE+number*SLATE_USB_ENDPOINT_STRIDE+SLATE_USB_EP_INTERRUPT_OFFSET;
            const uint32_t output=SLATE_USB_OUT_BASE+number*SLATE_USB_ENDPOINT_STRIDE+SLATE_USB_EP_INTERRUPT_OFFSET;
            if(address==input) ++endpoint_in_irq_accesses;
            if(address==output) ++endpoint_out_irq_accesses;
        }
    }
    if(midi_fifo_pending) { midi_words.push_back(registers[midi_fifo_slot].value);midi_fifo_pending=false; }
    if(audio_fifo_pending) { audio_words.push_back(registers[audio_fifo_slot].value);audio_fifo_pending=false; }
    uint32_t selected=register_count;
    for(uint32_t index=0;index<register_count;++index) if(registers[index].address==address) selected=index;
    if(selected==register_count) { assert(register_count<96);registers[register_count++]={address,0}; }
    uint32_t& value=registers[selected].value;
    if(address==SLATE_USB_FIFO_BASE+SLATE_USB_FIFO_STRIDE) { midi_fifo_pending=true;midi_fifo_slot=selected; }
    if(address==SLATE_USB_FIFO_BASE+2*SLATE_USB_FIFO_STRIDE) { audio_fifo_pending=true;audio_fifo_slot=selected; }
    if(address==SLATE_USB_GRSTCTL && !stuck_reset) {
        if(value&SLATE_USB_CORE_RESET) {
            assert((*test_platform_register(SLATE_USB_GUSBCFG)&0x40)!=0);
            *test_platform_register(SLATE_USB_GUSBCFG)=0xA40;
            *test_platform_register(SLATE_USB_DCTL)=0;
        }
        value=SLATE_USB_AHB_IDLE;
    }
    if(address==SLATE_USB_GINTSTS) {
        if(stuck_mode || (*test_platform_register(SLATE_USB_GUSBCFG)&0x40000000)==0) value|=1;
        else value&=~1u;
    }
    if(address==SLATE_USB_FIFO_BASE) {
        if(reading_fifo) { assert(!incoming.empty());value=incoming.front();incoming.pop_front();++fifo_reads; }
        else {
            if(fifo_write_pending) {
                const uint32_t previous=registers[fifo_slot].value;
                for(uint32_t byte=0;byte<4;++byte) transmitted.push_back(static_cast<uint8_t>(previous>>(byte*8)));
            }
            fifo_write_pending=true;fifo_slot=selected;
        }
    }
    return &value;
}
static uint32_t& raw(uint32_t address) {
    for(uint32_t index=0;index<register_count;++index) if(registers[index].address==address) return registers[index].value;
    volatile uint32_t* result=test_platform_register(address);
    return *const_cast<uint32_t*>(result);
}
extern "C" uint32_t slate_platform_time_us(void) { return now_us; }
extern "C" int slate_platform_wait_us(uint32_t delay) {
    if(delay==50000) {
        assert((raw(SLATE_USB_GUSBCFG)&0x40000000)!=0);
        assert((raw(SLATE_USB_GCCFG)&0x10000)!=0);
        assert(raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT);
    }
    now_us+=delay;return 1;
}
extern "C" void slate_platform_synchronize(void) {}
extern "C" uint32_t slate_platform_interrupt_save(void) { return global_masks++; }
extern "C" void slate_platform_interrupt_restore(uint32_t mask) { assert(global_masks==mask+1);global_masks=mask; }
static slate_midi_capture_diagnostics capture_status() {
    slate_midi_capture_diagnostics result{};
    slate_midi_capture_status(SLATE_MIDI_USB, &result);
    return result;
}
extern "C" void OTG_FS_IRQHandler(void);
static void hardware_step() {
    if(raw(SLATE_USB_DCTL)&SLATE_USB_SET_GLOBAL_OUT_NAK) raw(SLATE_USB_GINTSTS)|=SLATE_USB_GLOBAL_OUT_NAK_EFFECTIVE;
    if(raw(SLATE_USB_DCTL)&SLATE_USB_CLEAR_GLOBAL_OUT_NAK) raw(SLATE_USB_GINTSTS)&=~SLATE_USB_GLOBAL_OUT_NAK_EFFECTIVE;
    raw(SLATE_USB_DCTL)&=~(SLATE_USB_SET_GLOBAL_OUT_NAK|SLATE_USB_CLEAR_GLOBAL_OUT_NAK|SLATE_USB_CLEAR_GLOBAL_IN_NAK);
    if(raw(audio_input)&SLATE_USB_EP_DISABLE) raw(audio_input)&=~(SLATE_USB_EP_ENABLE|SLATE_USB_EP_DISABLE);
    for(uint32_t number=0;number<2;++number) {
        const uint32_t input=SLATE_USB_IN_BASE+number*SLATE_USB_ENDPOINT_STRIDE;
        const uint32_t output=SLATE_USB_OUT_BASE+number*SLATE_USB_ENDPOINT_STRIDE;
        if(raw(input)&SLATE_USB_EP_DISABLE) raw(input)&=~(SLATE_USB_EP_ENABLE|SLATE_USB_EP_DISABLE);
        if(raw(output)&SLATE_USB_EP_DISABLE) raw(output)&=~(SLATE_USB_EP_ENABLE|SLATE_USB_EP_DISABLE);
        if((raw(input)&(SLATE_USB_EP_ENABLE|SLATE_USB_EP_SET_NAK))==(SLATE_USB_EP_ENABLE|SLATE_USB_EP_SET_NAK))
            raw(input+SLATE_USB_EP_INTERRUPT_OFFSET)|=SLATE_USB_EP_IN_NAK_EFFECTIVE;
    }
}
static void service() {
    hardware_step();
    const uint32_t previous=raw(SLATE_USB_IN_BASE)&SLATE_USB_EP_ENABLE;
    slate_platform_usb_service();
    assert(global_masks==0);
    if(fifo_write_pending) {
        const uint32_t value=registers[fifo_slot].value;
        for(uint32_t byte=0;byte<4;++byte) transmitted.push_back(static_cast<uint8_t>(value>>(byte*8)));
        fifo_write_pending=false;
    }
    if(!previous && (raw(SLATE_USB_IN_BASE)&SLATE_USB_EP_ENABLE)) {
        const uint8_t count=static_cast<uint8_t>(raw(SLATE_USB_IN_BASE+SLATE_USB_EP_SIZE_OFFSET)&0x7F);
        packet_lengths.push_back(count);
        if(count%4!=0) transmitted.resize(transmitted.size()-(4-count%4));
    }
    hardware_step();++now_us;
}
static void irq() {
    const uint32_t pending=raw(SLATE_USB_GINTSTS)&raw(SLATE_USB_GINTMSK);
    endpoint_in_irq_accesses=0;
    endpoint_out_irq_accesses=0;
    tracking_endpoint_irq_accesses=true;
    reading_fifo=true;OTG_FS_IRQHandler();reading_fifo=false;
    tracking_endpoint_irq_accesses=false;
    last_endpoint_in_irq_accesses=endpoint_in_irq_accesses;
    last_endpoint_out_irq_accesses=endpoint_out_irq_accesses;
    if((pending&SLATE_USB_IRQ_RESET)==0) {
        if((pending&SLATE_USB_IRQ_IN)==0) assert(last_endpoint_in_irq_accesses==0);
        if((pending&SLATE_USB_IRQ_OUT)==0) assert(last_endpoint_out_irq_accesses==0);
    }
    // W1C completion registers are cleared by the writes made in the handler.
    for(uint32_t number=0;number<2;++number) {
        raw(SLATE_USB_IN_BASE+number*SLATE_USB_ENDPOINT_STRIDE+SLATE_USB_EP_INTERRUPT_OFFSET)=0;
        raw(SLATE_USB_OUT_BASE+number*SLATE_USB_ENDPOINT_STRIDE+SLATE_USB_EP_INTERRUPT_OFFSET)=0;
    }
    raw(SLATE_USB_GINTSTS)&=SLATE_USB_GLOBAL_OUT_NAK_EFFECTIVE;
    if(pending & (SLATE_USB_IRQ_IN | SLATE_USB_IRQ_INCOMPLETE_ISO_IN))
        raw(audio_input + SLATE_USB_EP_INTERRUPT_OFFSET)=0;
}
static void complete_setup() {
    raw(SLATE_USB_GRXSTSP)=(4u<<17);
    raw(SLATE_USB_GINTSTS)|=SLATE_USB_IRQ_RX_FIFO;irq();
    raw(SLATE_USB_OUT_BASE)&=~SLATE_USB_EP_ENABLE;
    raw(SLATE_USB_OUT_BASE+SLATE_USB_EP_INTERRUPT_OFFSET)=SLATE_USB_EP_SETUP_COMPLETE;
    raw(SLATE_USB_GINTSTS)|=SLATE_USB_IRQ_OUT;irq();
    assert(last_endpoint_in_irq_accesses==0 && last_endpoint_out_irq_accesses!=0);
}
static void setup(std::initializer_list<uint8_t> bytes, bool complete=true) {
    assert(bytes.size()==8);uint32_t words[2]{};uint32_t position=0;
    for(uint8_t byte:bytes) { words[position/4]|=static_cast<uint32_t>(byte)<<((position%4)*8);++position; }
    incoming.push_back(words[0]);incoming.push_back(words[1]);
    raw(SLATE_USB_GRXSTSP)=(6u<<17)|(8u<<4);
    raw(SLATE_USB_GINTSTS)|=SLATE_USB_IRQ_RX_FIFO;
    irq();
    if(complete) complete_setup();
}
static void complete_in() {
    assert(raw(SLATE_USB_IN_BASE)&SLATE_USB_EP_ENABLE);
    raw(SLATE_USB_IN_BASE)&=~SLATE_USB_EP_ENABLE;
    raw(SLATE_USB_IN_BASE+SLATE_USB_EP_INTERRUPT_OFFSET)=1;
    raw(SLATE_USB_GINTSTS)|=SLATE_USB_IRQ_IN;irq();
    assert(last_endpoint_in_irq_accesses!=0 && last_endpoint_out_irq_accesses==0);
}
static void wait_for_in() {
    for(uint32_t step=0;step<12 && (raw(SLATE_USB_IN_BASE)&SLATE_USB_EP_ENABLE)==0;++step) service();
    assert(raw(SLATE_USB_IN_BASE)&SLATE_USB_EP_ENABLE);
}
static void expect_configuration(uint8_t interfaces, uint16_t bytes, std::initializer_list<uint8_t> packets) {
    setup({0x80,6,0,2,0,0,0,2});
    transmitted.clear();packet_lengths.clear();
    for (const auto count : packets) {
        wait_for_in();
        assert(packet_lengths.back()==count);
        complete_in();
    }
    service();
    assert(packet_lengths.size()==packets.size());
    assert(transmitted.size()==bytes && (transmitted[2] | (transmitted[3]<<8))==bytes && transmitted[4]==interfaces);
}
static uint32_t change_audio_mode(bool enabled, uint32_t previous_epoch) {
    const auto source_generation=capture_status().generation;
    slate_platform_usb_audio_set(enabled);
    auto mode=slate_platform_usb_audio_mode();
    assert(mode.enabled==enabled && mode.reconnecting && !mode.failed);
    assert(raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT);
    assert(capture_status().generation==source_generation+1);
    assert(!slate_usb_audio_status().active);
    uint32_t epoch=0;
    uint8_t midi_packet[4]={};
    assert(!slate_platform_usb_midi_tx_epoch(&epoch) && epoch!=previous_epoch);
    assert(slate_platform_usb_midi_write(midi_packet,sizeof(midi_packet),previous_epoch)==-1);
    service();
    assert(raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT);
    now_us+=250000;service();
    assert(!(raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT));
    raw(SLATE_USB_DSTS)=SLATE_USB_ENUM_FS_48MHZ;
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_RESET|SLATE_USB_IRQ_ENUMERATED;
    irq();service();
    mode=slate_platform_usb_audio_mode();
    assert(mode.enabled==enabled && !mode.reconnecting && !mode.failed);
    assert(!slate_platform_usb_midi_tx_epoch(&epoch));
    expect_configuration(enabled?4:2,enabled?259:141,enabled?
        std::initializer_list<uint8_t>{64,64,64,64,3}:std::initializer_list<uint8_t>{64,64,13});
    setup({0,5,12,0,0,0,0,0});wait_for_in();complete_in();service();
    setup({0,9,1,0,0,0,0,0});wait_for_in();complete_in();
    for(uint32_t step=0;step<10;++step) service();
    assert(slate_platform_usb_midi_tx_epoch(&epoch) && epoch!=previous_epoch);
    assert(slate_platform_usb_midi_write(midi_packet,sizeof(midi_packet),previous_epoch)==-1);
    assert(!slate_usb_audio_status().active);
    return epoch;
}
static void audio_sof(uint32_t frame) {
    now_us += SLATE_USB_AUDIO_FRAME_US;
    raw(SLATE_USB_DSTS) = SLATE_USB_ENUM_FS_48MHZ | (frame << SLATE_USB_FRAME_SHIFT);
    raw(SLATE_USB_GINTSTS) = SLATE_USB_IRQ_SOF;
    irq();
    static_cast<void>(test_platform_register(SLATE_USB_DSTS));
}
static void audio_complete(uint32_t flags = SLATE_USB_EP_TRANSFER_COMPLETE) {
    raw(audio_input) &= ~SLATE_USB_EP_ENABLE;
    raw(audio_input + SLATE_USB_EP_INTERRUPT_OFFSET) = flags;
    raw(SLATE_USB_DAINT) = 1U << SLATE_USB_AUDIO_ENDPOINT_NUMBER;
    raw(SLATE_USB_GINTSTS) = SLATE_USB_IRQ_IN;
    irq();
    static_cast<void>(test_platform_register(SLATE_USB_DSTS));
    raw(SLATE_USB_DAINT) = 0;
}
static void audio_endpoint_coexists(uint32_t midi_epoch) {
    const uint32_t generation = capture_status().generation;
    raw(audio_input + SLATE_USB_EP_FIFO_STATUS_OFFSET) = 64;
    setup({1,11,1,0,3,0,0,0});wait_for_in();
    assert(!slate_usb_audio_status().active);
    assert(!(raw(SLATE_USB_GINTMSK) & SLATE_USB_IRQ_SOF));
    complete_in();service();
    assert(slate_usb_audio_status().active);
    assert(raw(SLATE_USB_GINTMSK) & SLATE_USB_IRQ_SOF);
    slate_audio_frame block[SLATE_AUDIO_BLOCK_FRAMES];
    for (auto& frame : block) frame = {SLATE_AUDIO_CODE_MAX, 0};
    audio_sof(SLATE_USB_FRAME_MASK - 3);
    raw(SLATE_USB_GINTSTS) = SLATE_USB_IRQ_INCOMPLETE_ISO_IN;
    irq();
    for (uint32_t i = 0; i < 9; ++i) slate_usb_audio_publish(block);
    for (uint32_t i = 0; i < 5; ++i) service();
    assert(slate_usb_audio_status().buffered_frames == 0);
    assert(slate_usb_audio_status().dropped_frames == 0);
    assert(slate_usb_audio_status().missed_packets == 0);
    audio_sof(SLATE_USB_FRAME_MASK - 2);
    audio_sof(SLATE_USB_FRAME_MASK - 1);
    audio_complete();
    for (auto word : audio_words) assert(word == 0);
    audio_words.clear();
    service();
    for (uint32_t i = 0; i < 4; ++i) slate_usb_audio_publish(block);
    service();service();
    audio_sof(SLATE_USB_FRAME_MASK);
    raw(audio_input + SLATE_USB_EP_INTERRUPT_OFFSET) = 0;
    audio_sof(SLATE_USB_FRAME_MASK);
    assert(raw(audio_input + SLATE_USB_EP_INTERRUPT_OFFSET) == SLATE_USB_EP_TX_FIFO_EMPTY_TOKEN);
    audio_complete();
    assert((raw(audio_input) & (SLATE_USB_EP_ENABLE | SLATE_USB_EP_EVEN_FRAME)) ==
           (SLATE_USB_EP_ENABLE | SLATE_USB_EP_EVEN_FRAME));
    assert(audio_words.size() == 48);
    for (auto word : audio_words) assert(word == 0x80007fff);
    assert(raw(audio_input + SLATE_USB_EP_SIZE_OFFSET) ==
           (SLATE_USB_EP_PERIODIC_COUNT_ONE | SLATE_USB_EP_PACKET_COUNT_ONE | 192U));
    const uint8_t midi_packet[] = {9, 0x90, 60, 100};
    assert(slate_platform_usb_midi_write(midi_packet, sizeof(midi_packet), midi_epoch) == 1);
    assert(midi_words.back() == 0x643c9009);
    raw(SLATE_USB_IN_BASE + SLATE_USB_ENDPOINT_STRIDE) &= ~SLATE_USB_EP_ENABLE;
    incoming.push_back(0x643c9009);
    raw(SLATE_USB_GRXSTSP) = 1U | (4U << 4) | (2U << 17);
    raw(SLATE_USB_GINTSTS) = SLATE_USB_IRQ_RX_FIFO;
    irq();
    slate_midi_capture captured{};
    assert(slate_midi_capture_pop(SLATE_MIDI_USB, &captured));
    assert(std::memcmp(captured.bytes, midi_packet, sizeof(midi_packet)) == 0);
    service();
    audio_sof(0);
    audio_complete();
    assert(slate_usb_audio_status().packets == 3);
    assert(raw(audio_input) & SLATE_USB_EP_ODD_FRAME);
    assert(audio_words.size() == 96);
    for (auto word : audio_words) assert(word == 0x80007fff);

    audio_words.clear();
    audio_sof(1);
    audio_complete();
    assert(slate_usb_audio_status().packets == 4);
    assert(slate_usb_audio_status().silence_frames == SLATE_USB_AUDIO_PACKET_FRAMES);
    assert(audio_words.size() == 48);
    for (auto word : audio_words) assert(word == 0);

    for (uint32_t i = 0; i < 4; ++i) slate_usb_audio_publish(block);
    service();service();
    audio_sof(2);
    audio_complete(SLATE_USB_EP_TRANSFER_COMPLETE | SLATE_USB_EP_TX_FIFO_EMPTY_TOKEN);
    assert(slate_usb_audio_status().packets == 4);
    for (uint32_t i = 0; i < 5; ++i) service();
    assert(slate_usb_audio_status().missed_packets == 1);
    assert(slate_usb_audio_status().active && !(raw(audio_input) & SLATE_USB_EP_ENABLE));
    audio_words.clear();
    audio_sof(3);
    assert(audio_words.size() == 48);
    assert(slate_usb_audio_status().missed_packets == 2);
    for (auto word : audio_words) assert(word == 0x80007fff);
    setup({1,11,0,0,3,0,0,0});wait_for_in();
    assert(slate_usb_audio_status().active);
    complete_in();
    for (uint32_t i = 0; i < 5; ++i) service();
    assert(!slate_usb_audio_status().active && !(raw(audio_input) & SLATE_USB_EP_ENABLE));
    assert(!(raw(SLATE_USB_GINTMSK) & SLATE_USB_IRQ_SOF));
    uint32_t epoch = 0;
    assert(slate_platform_usb_midi_tx_epoch(&epoch) && epoch == midi_epoch);
    assert(capture_status().generation == generation);

    setup({1,11,1,0,3,0,0,0});wait_for_in();complete_in();service();
    for (uint32_t i = 0; i < 4; ++i) slate_usb_audio_publish(block);
    service();
    audio_sof(4);
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_SUSPEND;irq();
    assert(!slate_usb_audio_status().active);
    for (uint32_t i = 0; i < 4; ++i) service();
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_WAKE;irq();service();
    assert(slate_usb_audio_status().active);
    audio_words.clear();
    audio_sof(5);
    assert(audio_words.size() == 48);
    for (auto word : audio_words) assert(word == 0);
    audio_complete();
}
static slate_usb_diagnostics diagnostics_now() {
    slate_usb_diagnostics result{};
    slate_platform_usb_diagnostics(&result);
    return result;
}
static void fresh_device() {
    stuck_reset=false;stuck_mode=false;
    assert(slate_platform_usb_init());
}
static void reset_and_enumerate() {
    raw(SLATE_USB_DSTS)=SLATE_USB_ENUM_FS_48MHZ;
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_RESET|SLATE_USB_IRQ_ENUMERATED;irq();service();
}
static void host_reset() {
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_RESET;irq();
}
/* Host reset followed by silence until the enumeration deadline expires. */
static void expire_enumeration() {
    host_reset();
    now_us+=SLATE_USB_ENUMERATION_TIMEOUT_US-1;service();
    assert(!slate_platform_usb_audio_mode().reconnecting);
    now_us+=1;service();
}
static void complete_reconnect() {
    assert(slate_platform_usb_audio_mode().reconnecting);
    now_us+=SLATE_USB_RECONNECT_DISCONNECT_US;service();
    assert(!slate_platform_usb_audio_mode().reconnecting && !(raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT));
}
/* Foreground gap longer than the former 1 ms register deadline. */
enum { FOREGROUND_GAP_US = 5000U };

// The USB driver keeps process-wide state, so these tests run as one session in this order.
SLATE_TEST(fifo_boundaries) {
    for (uint32_t count : {0u,1u,3u,4u,5u,63u,64u}) {
        uint8_t bytes[64];
        for (uint32_t index = 0; index < sizeof(bytes); ++index) bytes[index] = static_cast<uint8_t>(index + 1);
        transmitted.clear();
        slate_usb_fifo_write(SLATE_USB_FIFO_BASE, bytes, count);
        if (fifo_write_pending) {
            const uint32_t value = registers[fifo_slot].value;
            for (uint32_t byte = 0; byte < 4; ++byte) transmitted.push_back(static_cast<uint8_t>(value >> (byte * 8)));
            fifo_write_pending = false;
        }
        const uint32_t words = (count + 3) / 4;
        assert(transmitted.size() == words * 4);
        for (uint32_t index = 0; index < words * 4; ++index)
            assert(transmitted[index] == (index < count ? bytes[index] : 0));
        incoming.clear();
        for (uint32_t word = 0; word < words; ++word) incoming.push_back(0x44332211);
        uint8_t output[66];
        std::memset(output, 0xAA, sizeof(output));
        const uint32_t before = fifo_reads;
        reading_fifo = true;
        slate_usb_fifo_read(output + 1, count);
        reading_fifo = false;
        assert(incoming.empty() && fifo_reads - before == words && output[0] == 0xAA && output[count + 1] == 0xAA);
        for (uint32_t index = 0; index < count; ++index) assert(output[index + 1] == (index % 4 + 1) * 0x11);
    }
    transmitted.clear();
    fifo_reads = 0;
}

SLATE_TEST(enumeration_transfers_midi_audio_and_reset_faults) {
    slate_midi_capture_init();
    now_us=UINT32_MAX-30000;
    raw(SLATE_USB_IN_BASE+SLATE_USB_EP_FIFO_STATUS_OFFSET)=64;
    assert(slate_platform_usb_init());
    assert(!slate_platform_usb_audio_mode().enabled);
    assert(raw(SLATE_USB_GUSBCFG)==0x40001840);
    assert((*test_platform_register(SLATE_USB_GINTSTS)&1)==0);
    raw(SLATE_USB_GINTSTS)=0;hardware_step();
    assert(raw(SLATE_USB_GRXFSIZ)==128);
    assert(raw(SLATE_USB_TX0FSIZ)==((64u<<16)|128u));
    assert(raw(SLATE_USB_TX1FSIZ)==((64u<<16)|192u));
    const auto tx2 = raw(SLATE_USB_TX2FSIZ);
    assert((tx2 & SLATE_USB_FIFO_SPACE_MASK) == 256);
    assert((tx2 >> SLATE_USB_FIFO_DEPTH_SHIFT) == 64 && SLATE_USB_AUDIO_PACKET_FRAMES == 48);
    const uint32_t priority_word=SLATE_NVIC_PRIORITY_ADDRESS+
        (SLATE_IRQ_OTG_FS/sizeof(uint32_t))*sizeof(uint32_t);
    const uint32_t priority_shift=(SLATE_IRQ_OTG_FS%sizeof(uint32_t))*CHAR_BIT;
    const uint32_t priority_mask=static_cast<uint32_t>(UINT8_MAX)<<priority_shift;
    const uint32_t priority_value=SLATE_USB_NVIC_URGENCY<<(CHAR_BIT-SLATE_NVIC_PRIORITY_BITS);
    assert((raw(priority_word)&priority_mask)==(priority_value<<priority_shift));
    now_us+=10000;service();
    assert((raw(SLATE_USB_OUT_BASE)&SLATE_USB_EP_ENABLE)==0);
    assert((raw(SLATE_USB_GINTMSK)&SLATE_USB_IRQ_RX_FIFO)==0);
    assert((raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT)==0);
    raw(SLATE_USB_DSTS)=6;
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_ENUMERATED;irq();service();
    assert(raw(SLATE_USB_OUT_BASE)&SLATE_USB_EP_ENABLE);
    assert(raw(SLATE_USB_GINTMSK)&SLATE_USB_IRQ_RX_FIFO);
    setup({0,5,12,0,0,0,0,0},false);
    for(uint32_t step=0;step<12;++step) service();
    assert((raw(SLATE_USB_IN_BASE)&SLATE_USB_EP_ENABLE)==0);
    complete_setup();wait_for_in();
    // OTG latches the programmed address through the status transaction.
    assert((raw(SLATE_USB_DCFG)&0x7F0)==(12u<<4));
    complete_in();service();
    assert((raw(SLATE_USB_DCFG)&0x7F0)==(12u<<4));
    // A rejected replacement SETUP cancels the old transfer before stalling.
    setup({0x80,6,0,1,0,0,18,0});wait_for_in();
    setup({0xC0,1,0,0,0,0,1,0});
    for(uint32_t step=0;step<12;++step) service();
    assert((raw(SLATE_USB_IN_BASE)&SLATE_USB_EP_ENABLE)==0);
    assert(raw(SLATE_USB_IN_BASE)&SLATE_USB_EP_STALL);
    assert((raw(SLATE_USB_DCFG)&0x7F0)==(12u<<4));
    expect_configuration(2,141,{64,64,13});
    setup({0,9,1,0,0,0,0,0});wait_for_in();
    slate_usb_diagnostics diagnostics{};slate_platform_usb_diagnostics(&diagnostics);
    // A configuration takes effect before its status stage is offered.
    assert(diagnostics.configured);
    complete_in();
    // A new SETUP after ACK must not discard the acknowledged configuration.
    setup({0x80,8,0,0,0,0,1,0});
    for(uint32_t step=0;step<12;++step) service();
    slate_platform_usb_diagnostics(&diagnostics);assert(diagnostics.configured);
    assert(raw(SLATE_USB_OUT_BASE+SLATE_USB_ENDPOINT_STRIDE)&SLATE_USB_EP_ENABLE);
    complete_in();service();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    fifo_reads=0;
    const uint32_t capture_us=now_us;
    for(uint32_t packet=0;packet<16;++packet) incoming.push_back(9u|(0x90u<<8)|(60u<<16)|(100u<<24));
    raw(SLATE_USB_GRXSTSP)=1u|(64u<<4)|(2u<<17);
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_RX_FIFO;irq();
    assert(capture_status().high_water==16 && fifo_reads==16 && incoming.empty());
    for(uint32_t slice=0;slice<32;++slice) slate::service_midi(midi,now_us);
    slate_midi_event event{};
    for(uint32_t packet=0;packet<16;++packet) {
        assert(slate::test::pop_at_input_boundary(midi,event));
        assert(event.port==SLATE_MIDI_USB && event.kind==0x90 && event.payload==(60|(100<<7)));
        assert(event.capture_us==capture_us && event.acceptance_sequence==packet+1);
    }
    assert(!slate::test::pop_at_input_boundary(midi,event));
    // One bulk OUT payload interleaves cable 0 notes with a cable 1 SysEx frame.
    editor_frame.clear();editor_cable=0xFF;
    const auto packet_word=[](uint8_t b0,uint8_t b1,uint8_t b2,uint8_t b3) {
        return static_cast<uint32_t>(b0)|(static_cast<uint32_t>(b1)<<8)|(static_cast<uint32_t>(b2)<<16)|(static_cast<uint32_t>(b3)<<24);
    };
    incoming.push_back(packet_word(0x09,0x90,61,100));
    incoming.push_back(packet_word(0x14,0xF0,0x7D,0x01));
    incoming.push_back(packet_word(0x09,0x90,62,100));
    incoming.push_back(packet_word(0x14,0x02,0x03,0x04));
    incoming.push_back(packet_word(0x09,0x90,63,100));
    incoming.push_back(packet_word(0x16,0x05,0xF7,0x00));
    raw(SLATE_USB_GRXSTSP)=1u|(24u<<4)|(2u<<17);
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_RX_FIFO;irq();
    assert(incoming.empty());
    slate::MidiSysexConsumer editor_sink{};
    editor_sink.accept=accept_editor_frame;
    for(uint32_t slice=0;slice<32;++slice) slate::service_midi(midi,now_us,&editor_sink);
    for(uint8_t note=61;note<64;++note) {
        assert(slate::test::pop_at_input_boundary(midi,event));
        assert(event.port==SLATE_MIDI_USB && event.kind==0x90 && event.payload==(note|(100<<7)));
    }
    assert(!slate::test::pop_at_input_boundary(midi,event));
    assert(editor_cable==SLATE_MIDI_USB_CABLE_EDITOR);
    assert((editor_frame==std::vector<uint8_t>{0xF0,0x7D,0x01,0x02,0x03,0x04,0x05,0xF7}));
    const uint32_t midi_input=SLATE_USB_IN_BASE+SLATE_USB_ENDPOINT_STRIDE;
    uint8_t outgoing[64];
    for(uint32_t byte=0;byte<sizeof(outgoing);++byte) outgoing[byte]=static_cast<uint8_t>(byte);
    uint32_t tx_epoch = 0;
    assert(slate_platform_usb_midi_tx_epoch(&tx_epoch));
    assert(slate_platform_usb_midi_write(outgoing,3,tx_epoch)==-1);
    assert(slate_platform_usb_midi_write(outgoing,sizeof(outgoing),tx_epoch)==0);
    raw(midi_input+SLATE_USB_EP_FIFO_STATUS_OFFSET)=64;
    assert(slate_platform_usb_midi_write(outgoing,sizeof(outgoing),tx_epoch)==1);
    assert(midi_words.size()==16 && midi_words.front()==0x03020100 && midi_words.back()==0x3F3E3D3C);
    assert(raw(midi_input+SLATE_USB_EP_SIZE_OFFSET)==(0x80000|64));
    assert(slate_platform_usb_midi_write(outgoing,sizeof(outgoing),tx_epoch)==0);
    raw(midi_input)&=~SLATE_USB_EP_ENABLE;
    assert(slate_platform_usb_midi_write(outgoing,sizeof(outgoing),tx_epoch+1)==-1);
    assert(slate_midi_capture_set_rx_enabled(SLATE_MIDI_USB, 0));
    assert(slate_platform_usb_midi_write(outgoing, sizeof(outgoing), tx_epoch) == 1);
    raw(midi_input)&=~SLATE_USB_EP_ENABLE;
    assert(slate_midi_capture_set_rx_enabled(SLATE_MIDI_USB, 1));
    tx_epoch=change_audio_mode(true,tx_epoch);
    audio_endpoint_coexists(tx_epoch);
    assert(slate_platform_usb_midi_tx_epoch(&tx_epoch));
    tx_epoch=change_audio_mode(false,tx_epoch);
    const uint32_t before=capture_status().generation;
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_SUSPEND;irq();assert(capture_status().generation==before+1);
    uint32_t suspended_epoch = 0;
    assert(!slate_platform_usb_midi_tx_epoch(&suspended_epoch) && suspended_epoch != tx_epoch);
    assert(slate_platform_usb_midi_write(outgoing, sizeof(outgoing), tx_epoch) == -1);
    slate::service_midi(midi,now_us);
    slate::service_midi(midi,now_us);
    slate::MidiInputBoundary input_boundary{};
    assert(slate::begin_midi_input_boundary(midi,input_boundary));
    uint32_t recovery_generation=0;
    assert(slate::pending_midi_recovery(midi,input_boundary,SLATE_MIDI_USB,recovery_generation));
    assert(recovery_generation==capture_status().generation);
    assert(slate::acknowledge_midi_recovery(midi,input_boundary,SLATE_MIDI_USB,recovery_generation));
    assert(slate::midi_capture_generation_current(midi,SLATE_MIDI_USB,recovery_generation));
    setup({2,3,0,0,1,0,0,0});wait_for_in();complete_in();
    for(uint32_t step=0;step<10;++step) service();
    assert(raw(SLATE_USB_OUT_BASE+SLATE_USB_ENDPOINT_STRIDE)&SLATE_USB_EP_STALL);
    // Clearing a halt restarts the data toggle of the named endpoint only.
    const uint32_t bulk_input=SLATE_USB_IN_BASE+SLATE_USB_ENDPOINT_STRIDE;
    const uint32_t bulk_output=SLATE_USB_OUT_BASE+SLATE_USB_ENDPOINT_STRIDE;
    raw(bulk_input)|=SLATE_USB_EP_NEXT_IS_DATA1;
    raw(bulk_output)|=SLATE_USB_EP_NEXT_IS_DATA1;
    setup({2,1,0,0,1,0,0,0});wait_for_in();complete_in();
    for(uint32_t step=0;step<10;++step) service();
    assert((raw(SLATE_USB_OUT_BASE+SLATE_USB_ENDPOINT_STRIDE)&SLATE_USB_EP_STALL)==0);
    assert((raw(bulk_input)&(SLATE_USB_EP_DATA0|SLATE_USB_EP_DATA1))==SLATE_USB_EP_DATA1);
    assert((raw(bulk_output)&(SLATE_USB_EP_DATA0|SLATE_USB_EP_DATA1))==SLATE_USB_EP_DATA0);
    raw(bulk_input)|=SLATE_USB_EP_NEXT_IS_DATA1;
    raw(bulk_output)|=SLATE_USB_EP_NEXT_IS_DATA1;
    setup({2,1,0,0,0x81,0,0,0});wait_for_in();complete_in();
    for(uint32_t step=0;step<10;++step) service();
    assert((raw(bulk_input)&(SLATE_USB_EP_DATA0|SLATE_USB_EP_DATA1))==SLATE_USB_EP_DATA0);
    assert((raw(bulk_output)&(SLATE_USB_EP_DATA0|SLATE_USB_EP_DATA1))==SLATE_USB_EP_DATA1);
    // A packet sent right after the status stage survives until the clear is acknowledged.
    slate::service_midi(midi,now_us);slate::service_midi(midi,now_us);
    raw(bulk_output)|=SLATE_USB_EP_NEXT_IS_DATA1;
    setup({2,1,0,0,1,0,0,0});wait_for_in();
    assert((raw(bulk_output)&SLATE_USB_EP_ENABLE) && (raw(bulk_output)&SLATE_USB_EP_DATA0));
    const uint32_t cleared_generation=capture_status().generation;
    complete_in();
    const uint8_t early_note[]={9,0x90,60,100};
    slate_midi_capture_usb(early_note,1,now_us);
    for(uint32_t step=0;step<10;++step) { service();slate::service_midi(midi,now_us); }
    assert(capture_status().generation==cleared_generation);
    assert(slate::begin_midi_input_boundary(midi,input_boundary));
    assert(slate::pending_midi_recovery(midi,input_boundary,SLATE_MIDI_USB,recovery_generation));
    assert(slate::acknowledge_midi_recovery(midi,input_boundary,SLATE_MIDI_USB,recovery_generation));
    slate::service_midi(midi,now_us);slate::service_midi(midi,now_us);
    assert(slate::begin_midi_input_boundary(midi,input_boundary));
    slate_midi_event early_event{};
    assert(slate::pop_midi_event(midi,input_boundary,early_event));
    assert(early_event.kind==0x90 && early_event.payload==(60|(100<<7)));
    // Reset dominates a simultaneous status completion and abandons its action.
    setup({0,9,0,0,0,0,0,0});wait_for_in();
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_RESET|SLATE_USB_IRQ_ENUMERATED|SLATE_USB_IRQ_IN;
    raw(SLATE_USB_IN_BASE+SLATE_USB_EP_INTERRUPT_OFFSET)=1;
    OTG_FS_IRQHandler();
    assert(raw(SLATE_USB_GINTSTS)==SLATE_USB_IRQ_ENUMERATED);
    raw(SLATE_USB_GINTSTS)=0;service();
    slate_platform_usb_diagnostics(&diagnostics);assert(!diagnostics.configured && diagnostics.resets==3);
    assert(!slate_usb_audio_status().active && !(raw(SLATE_USB_GINTMSK) & SLATE_USB_IRQ_SOF));
    assert((raw(SLATE_USB_DCFG)&0x7F0)==0);
    now_us+=10000;service();
    slate_platform_usb_diagnostics(&diagnostics);assert(diagnostics.faults==0);
    assert(raw(SLATE_USB_OUT_BASE)&SLATE_USB_EP_ENABLE);
    setup({0x80,6,0,1,0,0,18,0});
    transmitted.clear();packet_lengths.clear();wait_for_in();
    assert(transmitted.size()==18 && transmitted[1]==1);
    complete_in();service();
    // A busy reset flush faults after the stage deadline, disconnects and schedules a reconnect.
    raw(SLATE_USB_GINTSTS)=SLATE_USB_IRQ_RESET;irq();stuck_reset=true;
    const uint32_t start=now_us;service();assert(now_us==start+1);
    now_us+=SLATE_USB_STAGE_DEADLINE_US;slate_platform_usb_service();
    slate_platform_usb_diagnostics(&diagnostics);
    assert(diagnostics.faults==1 && !diagnostics.configured && diagnostics.last_fault==SLATE_USB_FAULT_RESET_FLUSH);
    assert(raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT);
    assert(raw(SLATE_USB_GINTMSK)==0);
    assert(slate_platform_usb_audio_mode().reconnecting && !slate_platform_usb_audio_mode().failed);
    stuck_reset=false;stuck_mode=true;
    assert(!slate_platform_usb_init());
    slate_platform_usb_diagnostics(&diagnostics);assert(diagnostics.faults==1);
    assert(raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT);
    assert(raw(SLATE_USB_GINTMSK)==0);
    assert((raw(SLATE_USB_OUT_BASE)&SLATE_USB_EP_ENABLE)==0);
}

SLATE_TEST(enumeration_recovery) {
    fresh_device();
    // Pulled up without any host reset is idle, not a fault.
    now_us+=10*SLATE_USB_ENUMERATION_TIMEOUT_US;service();
    assert(diagnostics_now().faults==0 && !slate_platform_usb_audio_mode().reconnecting);
    // Each unenumerated reset recovers by reconnect until the attempt limit latches the device.
    for(uint32_t attempt=1;attempt<=SLATE_USB_RECOVERY_ATTEMPT_LIMIT;++attempt) {
        expire_enumeration();
        const auto diagnostics=diagnostics_now();
        assert(diagnostics.faults==attempt && diagnostics.last_fault==SLATE_USB_FAULT_ENUMERATION);
        assert(!slate_platform_usb_audio_mode().failed);
        complete_reconnect();
    }
    expire_enumeration();
    assert(diagnostics_now().faults==SLATE_USB_RECOVERY_ATTEMPT_LIMIT+1);
    assert(slate_platform_usb_audio_mode().failed && !slate_platform_usb_audio_mode().reconnecting);
    assert(raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT);
}

SLATE_TEST(enumeration_clears_attempts) {
    fresh_device();
    for(uint32_t attempt=1;attempt<SLATE_USB_RECOVERY_ATTEMPT_LIMIT;++attempt) {
        expire_enumeration();complete_reconnect();
    }
    reset_and_enumerate();
    assert(!slate_platform_usb_audio_mode().failed && !slate_platform_usb_audio_mode().reconnecting);
    // The attempt count restarts from zero after enumeration, so the full limit recovers again.
    for(uint32_t attempt=1;attempt<=SLATE_USB_RECOVERY_ATTEMPT_LIMIT;++attempt) {
        expire_enumeration();
        assert(!slate_platform_usb_audio_mode().failed);
        complete_reconnect();
    }
    expire_enumeration();
    assert(slate_platform_usb_audio_mode().failed);
}

SLATE_TEST(toggle_rejected) {
    fresh_device();
    reset_and_enumerate();
    slate_platform_usb_audio_set(1);
    const uint32_t generation=capture_status().generation;
    auto mode=slate_platform_usb_audio_mode();
    assert(mode.enabled && mode.reconnecting && !mode.failed);
    slate_platform_usb_audio_set(0);
    slate_platform_usb_audio_set(1);
    mode=slate_platform_usb_audio_mode();
    assert(mode.enabled && mode.reconnecting && !mode.failed);
    assert(capture_status().generation==generation && (raw(SLATE_USB_DCTL)&SLATE_USB_SOFT_DISCONNECT));
    complete_reconnect();
    reset_and_enumerate();
    mode=slate_platform_usb_audio_mode();
    assert(mode.enabled && !mode.reconnecting && !mode.failed);
    slate_platform_usb_audio_set(0);
    assert(slate_platform_usb_audio_mode().reconnecting && !slate_platform_usb_audio_mode().enabled);
}

SLATE_TEST(stage_deadlines) {
    // A control stage waiting for TX0 space survives a foreground gap shorter than the stage deadline.
    fresh_device();
    reset_and_enumerate();
    raw(SLATE_USB_IN_BASE+SLATE_USB_EP_FIFO_STATUS_OFFSET)=0;
    setup({0x80,6,0,1,0,0,18,0});
    for(uint32_t step=0;step<12;++step) service();
    now_us+=FOREGROUND_GAP_US;service();
    assert(diagnostics_now().faults==0 && !slate_platform_usb_audio_mode().reconnecting);
    raw(SLATE_USB_IN_BASE+SLATE_USB_EP_FIFO_STATUS_OFFSET)=64;
    packet_lengths.clear();
    wait_for_in();
    assert(packet_lengths.back()==18);
    complete_in();service();
    // A control stage that never gains space faults at the stage deadline.
    raw(SLATE_USB_IN_BASE+SLATE_USB_EP_FIFO_STATUS_OFFSET)=0;
    setup({0x80,6,0,1,0,0,18,0});
    for(uint32_t step=0;step<12;++step) service();
    now_us+=SLATE_USB_STAGE_DEADLINE_US/2;service();
    assert(diagnostics_now().faults==0);
    now_us+=SLATE_USB_STAGE_DEADLINE_US/2;service();
    assert(diagnostics_now().faults==1 && diagnostics_now().last_fault==SLATE_USB_FAULT_CONTROL);
    assert(slate_platform_usb_audio_mode().reconnecting);
    // A bulk flush held by the controller survives a foreground gap, then completes.
    fresh_device();
    reset_and_enumerate();
    stuck_reset=true;
    const slate_usb_bulk_configuration configuration{1,0,0,0};
    slate_usb_bulk_begin_change(&configuration);
    for(uint32_t step=0;step<8;++step) service();
    now_us+=FOREGROUND_GAP_US;service();
    assert(diagnostics_now().faults==0);
    raw(SLATE_USB_GRSTCTL)&=~SLATE_USB_TX_FLUSH;
    stuck_reset=false;
    for(uint32_t step=0;step<4;++step) service();
    assert(slate_usb_bulk_is_configured() && diagnostics_now().faults==0);
    // A bulk flush that never completes faults at the stage deadline.
    fresh_device();
    reset_and_enumerate();
    stuck_reset=true;
    slate_usb_bulk_begin_change(&configuration);
    for(uint32_t step=0;step<8;++step) service();
    now_us+=SLATE_USB_STAGE_DEADLINE_US/2;service();
    assert(diagnostics_now().faults==0);
    now_us+=SLATE_USB_STAGE_DEADLINE_US/2;service();
    assert(diagnostics_now().faults==1 && diagnostics_now().last_fault==SLATE_USB_FAULT_BULK);
    assert(slate_platform_usb_audio_mode().reconnecting);
    stuck_reset=false;
}
