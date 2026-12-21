/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "usb_device.h"
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
static bool request(slate_usb_control_state& state, slate_usb_control_response& response,
                    uint8_t type, uint8_t code, uint16_t value, uint16_t index, uint16_t length) {
    const uint8_t setup[] = {type,code,static_cast<uint8_t>(value),static_cast<uint8_t>(value>>8),
        static_cast<uint8_t>(index),static_cast<uint8_t>(index>>8),static_cast<uint8_t>(length),static_cast<uint8_t>(length>>8)};
    return slate_usb_control_request(&state,setup,&response)!=0;
}

// The audio configuration appends a USB Audio Class 2 function after unchanged MIDI descriptors.
SLATE_TEST(device_and_configuration_descriptors) {
    slate_usb_control_state state{};
    slate_usb_control_response response{};
    assert(request(state,response,0x80,6,0x0100,0,255));
    assert(response.length==18 && response.bytes[0]==18 && response.bytes[7]==64);
    assert(response.bytes[8]==9 && response.bytes[9]==0x12 && response.bytes[10]==1 && response.bytes[11]==0);
    assert(response.bytes[4]==0xEF && response.bytes[5]==2 && response.bytes[6]==1 && response.bytes[15]==2);
    assert(request(state,response,0x80,6,0x0200,0,255));
    assert(response.length==141 && response.bytes[2]==141 && response.bytes[3]==0 && response.bytes[4]==2);
    constexpr uint32_t midi_descriptor_bytes = 132;
    std::array<uint8_t, midi_descriptor_bytes> midi_descriptors{};
    std::memcpy(midi_descriptors.data(), response.bytes + 9, midi_descriptor_bytes);
    state.configuration=1;
    assert(!request(state,response,0x81,10,0,2,1));
    assert(!request(state,response,1,11,1,3,0));
    assert(!request(state,response,0x82,0,0,0x82,2));
    state.audio_enabled=1;
    slate_usb_control_reset(&state);
    assert(state.audio_enabled);
    assert(request(state,response,0x80,6,0x0200,0,9));
    assert(response.length==9 && response.bytes[2]==3 && response.bytes[3]==1 && response.bytes[4]==4);
    assert(request(state,response,0x80,6,0x0200,0,512));
    assert(response.length==259 && std::memcmp(midi_descriptors.data(),response.bytes+9,midi_descriptor_bytes)==0);
    uint32_t interfaces=0, endpoints=0, jacks=0;
    uint32_t interface=0, alternate=0;
    bool pcm_format=false, audio_endpoint=false, audio_header=false, input_terminal=false, output_terminal=false;
    bool clock_source=false, stream_header=false, audio_endpoint_class=false;
    uint32_t associations=0;
    uint32_t embedded_in[2]{}, embedded_out[2]{}, embedded_in_count=0, embedded_out_count=0, endpoint_class=0;
    bool jack_seen[9]{};
    for(uint32_t position=0;position<response.length;) {
        const uint8_t* descriptor=response.bytes+position;
        assert(descriptor[0]>=2 && position+descriptor[0]<=response.length);
        if(descriptor[1]==4) {
            assert(descriptor[0]==9 && interfaces<5);
            interface=descriptor[2];
            alternate=descriptor[3];
            constexpr uint8_t expected[][5]={{0,0,0,1,0},{1,0,2,3,0},{2,0,0,1,0x20},{3,0,0,2,0x20},{3,1,1,2,0x20}};
            assert(interface==expected[interfaces][0] && alternate==expected[interfaces][1]);
            assert(descriptor[4]==expected[interfaces][2] && descriptor[5]==1 && descriptor[6]==expected[interfaces][3] &&
                   descriptor[7]==expected[interfaces][4]);
            ++interfaces;
        }
        if(descriptor[1]==11) {
            constexpr uint8_t expected[][3]={{0,2,0},{2,2,0x20}};
            assert(descriptor[0]==8 && associations<2 && descriptor[2]==expected[associations][0] &&
                   descriptor[3]==expected[associations][1] && descriptor[4]==1 && descriptor[5]==0 &&
                   descriptor[6]==expected[associations][2]);
            ++associations;
        }
        if(descriptor[1]==5) {
            if(interface==1) {
                assert(descriptor[0]==9);
                assert(endpoints<2 && descriptor[3]==2);
                assert(descriptor[2]==(endpoints==0 ? 0x01 : 0x81) && descriptor[4]==64 && descriptor[5]==0);
                ++endpoints;
            } else {
                assert(interface==3 && alternate==1 && !audio_endpoint);
                assert(descriptor[0]==7 && descriptor[2]==0x82 && descriptor[3]==0x0d && descriptor[4]==192 &&
                       descriptor[5]==0 && descriptor[6]==1);
                audio_endpoint=true;
            }
        }
        if(interface==1 && descriptor[1]==0x24 && descriptor[2]==1) {
            assert(descriptor[0]==7 && descriptor[5]==97 && descriptor[6]==0);
        }
        if(interface==1 && descriptor[1]==0x24 && (descriptor[2]==2 || descriptor[2]==3)) {
            // Jack IDs 1..4 are cable 0 (iJack 3) and 5..8 are cable 1 (iJack 4), each embedded IN, external IN, embedded OUT, external OUT.
            const bool in_jack=descriptor[2]==2;
            const uint8_t id=descriptor[4];
            assert(id>=1 && id<=8 && !jack_seen[id]);
            jack_seen[id]=true;
            ++jacks;
            const uint8_t cable=(id-1)/4, role=(id-1)%4;
            assert(descriptor[0]==(in_jack ? 6 : 9) && in_jack==(role<2));
            assert(descriptor[3]==((role&1) ? 2 : 1));
            assert(descriptor[descriptor[0]-1]==(cable==0 ? 3 : 4));
            if(!in_jack) {
                assert(descriptor[5]==1 && descriptor[7]==1);
                assert(descriptor[6]==(role==2 ? id-1 : id-3));
            }
            if(role==0) embedded_in[embedded_in_count++]=id;
            if(role==2) embedded_out[embedded_out_count++]=id;
        }
        if(interface==1 && descriptor[1]==0x25) {
            assert(descriptor[0]==6 && descriptor[2]==1 && descriptor[3]==2);
            const auto* expected=endpoint_class==0 ? embedded_in : embedded_out;
            assert(descriptor[4]==expected[0] && descriptor[5]==expected[1]);
            ++endpoint_class;
        }
        if(interface==0 && descriptor[1]==0x24 && descriptor[2]==1) {
            assert(descriptor[0]==9 && descriptor[5]==9 && descriptor[6]==0 &&
                   descriptor[7]==1 && descriptor[8]==1);
        }
        if(interface==2 && descriptor[1]==0x24 && descriptor[2]==1) {
            assert(descriptor[0]==9 && descriptor[3]==0 && descriptor[4]==2 && descriptor[5]==8 &&
                   descriptor[6]==46 && descriptor[7]==0 && descriptor[8]==0);
            audio_header=true;
        }
        if(interface==2 && descriptor[1]==0x24 && descriptor[2]==0x0A) {
            assert(descriptor[0]==8 && descriptor[3]==3 && descriptor[4]==5 && descriptor[5]==5);
            clock_source=true;
        }
        if(interface==2 && descriptor[1]==0x24 && descriptor[2]==2) {
            assert(descriptor[0]==17 && descriptor[3]==1 && descriptor[4]==3 && descriptor[5]==6 &&
                   descriptor[7]==3 && descriptor[8]==2 && descriptor[9]==3);
            input_terminal=true;
        }
        if(interface==2 && descriptor[1]==0x24 && descriptor[2]==3) {
            assert(descriptor[0]==12 && descriptor[3]==2 && descriptor[4]==1 && descriptor[5]==1 &&
                   descriptor[7]==1 && descriptor[8]==3);
            output_terminal=true;
        }
        if(interface==3 && descriptor[1]==0x24 && descriptor[2]==1) {
            assert(alternate==1 && descriptor[0]==16 && descriptor[3]==2 && descriptor[5]==1 &&
                   descriptor[6]==1 && descriptor[10]==2 && descriptor[11]==3);
            stream_header=true;
        }
        if(interface==3 && descriptor[1]==0x24 && descriptor[2]==2) {
            assert(alternate==1 && descriptor[0]==6 && descriptor[3]==1 && descriptor[4]==2 && descriptor[5]==16);
            pcm_format=true;
        }
        if(interface==3 && descriptor[1]==0x25) {
            assert(audio_endpoint && descriptor[0]==8 && descriptor[2]==1);
            audio_endpoint_class=true;
        }
        position+=descriptor[0];
    }
    assert(interfaces==5 && endpoints==2 && jacks==8 && endpoint_class==2);
    assert(embedded_in_count==2 && embedded_in[0]==1 && embedded_in[1]==5);
    assert(embedded_out_count==2 && embedded_out[0]==3 && embedded_out[1]==7);
    assert(pcm_format && audio_endpoint && audio_header && input_terminal && output_terminal);
    assert(associations==2 && clock_source && stream_header && audio_endpoint_class);
}

// The clock source answers read-only 48 kHz CUR and RANGE plus validity; all other class requests stall.
SLATE_TEST(audio_clock_source_requests) {
    slate_usb_control_state state{};
    slate_usb_control_response response{};
    constexpr uint16_t clock=0x0302, frequency=0x0100, validity=0x0200;
    state.configuration=1;
    assert(!request(state,response,0xA1,1,frequency,clock,4));
    state.audio_enabled=1;
    assert(request(state,response,0xA1,1,frequency,clock,4) && response.length==4);
    assert((response.bytes[0] | (response.bytes[1]<<8) | (response.bytes[2]<<16) | (response.bytes[3]<<24))==48000);
    assert(request(state,response,0xA1,2,frequency,clock,64) && response.length==14);
    const uint8_t range[]={1,0,0x80,0xBB,0,0,0x80,0xBB,0,0,0,0,0,0};
    assert(std::memcmp(response.bytes,range,sizeof(range))==0);
    assert(request(state,response,0xA1,2,frequency,clock,2) && response.length==2);
    assert(request(state,response,0xA1,1,validity,clock,1) && response.length==1 && response.bytes[0]==1);
    assert(!request(state,response,0xA1,2,validity,clock,1));
    assert(!request(state,response,0x21,1,frequency,clock,4));
    assert(!request(state,response,0xA1,1,frequency,0x0102,4));
    assert(!request(state,response,0xA1,1,frequency|1,clock,4));
    assert(!request(state,response,0xA1,1,frequency,clock,0));
    state.configuration=0;
    assert(!request(state,response,0xA1,1,frequency,clock,4));
}

SLATE_TEST(string_descriptors) {
    slate_usb_control_state state{};
    slate_usb_control_response response{};
    assert(request(state,response,0x80,6,0x0302,0x0409,255));
    const uint8_t product[] = {12,3,'S',0,'l',0,'a',0,'t',0,'e',0};
    assert(response.length==sizeof(product) && std::memcmp(response.bytes,product,sizeof(product))==0);
    const uint8_t editor[] = {28,3,'S',0,'l',0,'a',0,'t',0,'e',0,' ',0,'C',0,'o',0,'n',0,'t',0,'r',0,'o',0,'l',0};
    assert(request(state,response,0x80,6,0x0303,0x0409,255));
    assert(response.length==sizeof(product) && std::memcmp(response.bytes,product,sizeof(product))==0);
    assert(request(state,response,0x80,6,0x0304,0x0409,255));
    assert(response.length==sizeof(editor) && std::memcmp(response.bytes,editor,sizeof(editor))==0);
    assert(request(state,response,0x80,6,0x0301,0x0409,255) && response.length==28 && response.bytes[2]=='P');
    assert(!request(state,response,0x80,6,0x0305,0x0409,255));
    assert(!request(state,response,0x80,6,0x0302,0x0415,255));
    assert(!request(state,response,0x80,6,0x0600,0,255));
    assert(!request(state,response,0x80,6,0x0101,0,255));
    assert(!request(state,response,0x81,6,0x0100,0,255));
}

SLATE_TEST(address_configuration_halt_and_alternate_requests) {
    slate_usb_control_state state{};
    slate_usb_control_response response{};
    state.audio_enabled=1;
    slate_usb_control_reset(&state);
    assert(request(state,response,0,5,127,0,0));
    assert(state.address==0 && response.action==SLATE_USB_ACTION_ADDRESS);
    slate_usb_control_commit(&state,&response);
    assert(state.address==127);
    assert(!request(state,response,0,5,128,0,0));
    assert(!request(state,response,0x80,5,1,0,0));
    assert(!request(state,response,0,5,1,1,0));
    assert(!request(state,response,0,5,1,0,1));
    assert(request(state,response,0x80,8,0,0,1) && response.bytes[0]==0);
    assert(request(state,response,0,9,1,0,0));
    assert(state.configuration==0);
    slate_usb_control_commit(&state,&response);
    assert(state.configuration==1);
    assert(!request(state,response,0,5,1,0,0));
    assert(!request(state,response,0,9,2,0,0));
    assert(request(state,response,0x80,0,0,0,2) && response.bytes[0]==1);
    assert(request(state,response,0x81,0,0,1,2) && response.bytes[0]==0);
    assert(!request(state,response,0x81,0,0,4,2));
    assert(request(state,response,2,3,0,0x81,0));
    assert(state.halt_in==0);
    slate_usb_control_commit(&state,&response);
    assert(state.halt_in==1);
    assert(request(state,response,0x82,0,0,0x81,2) && response.bytes[0]==1);
    assert(request(state,response,2,1,0,0x81,0));
    slate_usb_control_commit(&state,&response);
    assert(state.halt_in==0);
    assert(!request(state,response,2,3,1,0x81,0));
    assert(!request(state,response,2,3,0,0x80,0));
    assert(!request(state,response,2,3,0,0x82,0));
    assert(request(state,response,0x81,10,0,1,1) && response.bytes[0]==0);
    assert(request(state,response,1,11,0,1,0));
    assert(!request(state,response,1,11,1,1,0));
    assert(request(state,response,1,11,1,3,0) && response.action==SLATE_USB_ACTION_AUDIO_ALTERNATE);
    assert(!state.audio_alternate);
    slate_usb_control_commit(&state,&response);
    assert(request(state,response,0x81,10,0,3,1) && response.bytes[0]==1);
    assert(request(state,response,0x82,0,0,0x82,2) && response.bytes[0]==0);
    assert(!request(state,response,1,11,2,3,0));
    assert(!request(state,response,2,3,0,0x82,0));
    assert(request(state,response,1,11,0,3,0));
    slate_usb_control_commit(&state,&response);
    assert(request(state,response,0x81,10,0,3,1) && response.bytes[0]==0);
    assert(!request(state,response,0x82,0,0,0x82,2));
    assert(!request(state,response,0xA1,1,0,1,2));
    slate_usb_control_reset(&state);
    assert(state.address==0 && state.configuration==0 && state.halt_in==0);
    assert(!request(state,response,0x81,10,0,1,1));
    assert(!request(state,response,0,9,1,0,0));
}
