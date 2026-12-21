/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "usb_drive.h"
#include <new>
#include "time_units.h"
#include "msc_protocol.h"
#include "usb_device.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <deque>
#include <vector>

using namespace slate;
using namespace slate::msc;
using Packet=std::vector<uint8_t>;
using Block=std::array<uint8_t,msc_sector_bytes>;
static constexpr unsigned group_bytes=msc_group_blocks_max*msc_sector_bytes, group_packets=group_bytes/64;
// Faked key, host link and drive under test; reset before every test.
struct DriveFakes {
    std::array<Block,2*msc_group_blocks_max+1> disk{};
    std::deque<Packet> out;
    std::vector<Packet> in;
    uint32_t epoch=1, medium=1, lba=0, sequence=0;
    unsigned usb_initializations=0, usb_services=0;
    unsigned reads_started=0;
    MediaState media_state=MediaState::absent;
    bool usb_init_ok=true;
    bool stalled=false, writing=false, waiting=false, protected_key=false, block_send=false;
    const uint8_t* pending=nullptr;
    uint16_t pending_blocks=0, streamed=0;
    // Completions the key may still report before its requests stay pending.
    unsigned completions=UINT32_MAX;
    UsbMsc key;
    UsbDrive drive;
};
static DriveFakes fake;
static void reset_fakes() { fake.~DriveFakes(); new (&fake) DriveFakes{}; }
static const bool fakes_setup = slate::test::set_host_test_setup(reset_fakes);

extern "C" int slate_platform_usb_init() { ++fake.usb_initializations;return fake.usb_init_ok; }
extern "C" void slate_platform_usb_service() { ++fake.usb_services; }
extern "C" uint32_t slate_usb_drive_epoch() { return fake.epoch; }
extern "C" int slate_usb_drive_receive(uint8_t* data,uint32_t current) {
    assert(current==fake.epoch);
    if(fake.out.empty()) return -1;
    const auto packet=fake.out.front();fake.out.pop_front();
    std::copy(packet.begin(),packet.end(),data);
    return static_cast<int>(packet.size());
}
extern "C" int slate_usb_drive_send(const uint8_t* data,uint32_t count,uint32_t current) {
    assert(current==fake.epoch && count<=SLATE_USB_DRIVE_IN_BURST_BYTES);
    if(fake.block_send) return 0;
    do {
        const auto bytes=std::min<uint32_t>(count,SLATE_USB_BULK_MAX_PACKET_BYTES);
        fake.in.emplace_back(data,data+bytes);
        data+=bytes;count-=bytes;
    } while(count);
    return 1;
}
extern "C" void slate_usb_drive_stall() { fake.stalled=true; }
MscStatus UsbMsc::status() const { return {fake.media_state,fake.medium,uint32_t(fake.disk.size()-1),0,0,0,fake.media_state!=MediaState::absent}; }
static SectorStatus start_request(uint32_t selected,uint32_t address,uint16_t blocks,SectorRequest& request) {
    if(selected!=fake.medium) return SectorStatus::stale;
    assert(!fake.pending && blocks && blocks<=msc_group_blocks_max && address+blocks<=fake.disk.size());
    fake.lba=address;fake.pending_blocks=blocks;request={fake.medium,++fake.sequence};
    return SectorStatus::pending;
}
SectorStatus UsbMsc::read_group(uint32_t selected,uint32_t address,uint8_t* destination,uint16_t blocks,
                                uint32_t,SectorRequest& request) {
    const auto result=start_request(selected,address,blocks,request);
    if(result==SectorStatus::pending) {
        ++fake.reads_started;fake.writing=false;fake.pending=destination;
        for(uint16_t i=0;i<blocks;++i) std::copy(fake.disk[address+i].begin(),fake.disk[address+i].end(),destination+i*msc_sector_bytes);
    }
    return result;
}
uint16_t UsbMsc::streamed_blocks(SectorRequest) const { return fake.streamed; }
SectorStatus UsbMsc::write(uint32_t selected,uint32_t address,const uint8_t* data,uint32_t,
                           SectorRequest& request,uint16_t blocks) {
    const auto result=start_request(selected,address,blocks,request);
    if(result==SectorStatus::pending) { fake.pending=data;fake.writing=true; }
    return result;
}
SectorResult UsbMsc::take(SectorRequest request) {
    if(fake.waiting || !fake.completions) return {SectorStatus::pending,nullptr,0};
    --fake.completions;
    const auto* source=fake.pending;
    fake.pending=nullptr;
    if(request.epoch!=fake.medium) return {SectorStatus::removed,nullptr,0};
    if(fake.writing && fake.protected_key) return {SectorStatus::read_only,nullptr,0};
    if(fake.writing) for(uint16_t i=0;i<fake.pending_blocks;++i)
        std::copy_n(source+i*msc_sector_bytes,msc_sector_bytes,fake.disk[fake.lba+i].begin());
    return {SectorStatus::ok,fake.writing?nullptr:source,0};
}

static void host_command(uint8_t op,uint32_t bytes,bool input,uint32_t address=0,uint16_t count=0) {
    Packet cbw(31);
    store_le32(cbw.data(), bot::cbw_signature);store_le32(cbw.data()+4, 1234);
    store_le32(cbw.data()+8, bytes);cbw[12]=input?0x80:0;cbw[14]=10;cbw[15]=op;
    store_be32(cbw.data()+17, address);cbw[22]=uint8_t(count>>8);cbw[23]=uint8_t(count);
    fake.out.push_back(cbw);fake.in.clear();
}
static void tick() { for(unsigned i=0;i<4*group_packets;++i) fake.drive.step(fake.key,i); }
static void status(uint8_t code,uint32_t residue) {
    tick();assert(!fake.in.empty());
    const auto& csw=fake.in.back();
    assert(csw.size()==13 && le32(csw.data())==bot::csw_signature && le32(csw.data()+4)==1234);
    assert(csw[12]==code && le32(csw.data()+8)==residue);
}
extern "C" volatile uint32_t* test_platform_register(uint32_t address) {
    static uint32_t uid[]={0x12345678,0x90abcdef,0xfeedface};
    assert(address>=0x1fff7a10 && address<=0x1fff7a18);
    return &uid[(address-0x1fff7a10)/4];
}
SLATE_TEST(descriptors_and_class_requests) {
    uint16_t length;
    const auto* serial=slate_usb_descriptor(3,3,0x409,&length);
    assert(serial && length==50 && serial[2]=='1' && serial[48]=='E');
    const auto* config=slate_usb_descriptor(2,0,0,&length);
    assert(config && length==32 && config[4]==1 && config[13]==2 && config[14]==8 && config[15]==6 && config[16]==0x50);
    assert(config[20]==1 && config[27]==0x81);
    slate_usb_control_state state{};state.configuration=1;
    slate_usb_control_response reply{};
    uint8_t max_lun[]={0xa1,0xfe,0,0,0,0,1,0};
    assert(slate_usb_control_request(&state,max_lun,&reply) && reply.length==1 && !reply.bytes[0]);
    max_lun[4]=1;assert(!slate_usb_control_request(&state,max_lun,&reply));
    const uint8_t reset[]={0x21,0xff,0,0,0,0,0,0};
    assert(slate_usb_control_request(&state,reset,&reply) && reply.action==SLATE_USB_ACTION_STORAGE_RESET);
}
SLATE_TEST(connection_waits_for_ready_media) {
    using Connection=UsbDrive::Connection;
    for(const auto state:{MediaState::absent,MediaState::enumerating,MediaState::recovering,MediaState::rejected}) {
        fake.media_state=state;
        assert(fake.drive.step(fake.key,0)==Connection::waiting);
        assert(fake.usb_initializations==0 && fake.usb_services==0);
    }
    fake.media_state=MediaState::ready;
    assert(fake.drive.step(fake.key,0)==Connection::connected);
    assert(fake.usb_initializations==1 && fake.usb_services==1);
    fake.media_state=MediaState::absent;
    assert(fake.drive.step(fake.key,0)==Connection::connected);
    assert(fake.usb_initializations==1 && fake.usb_services==2);
    fake.media_state=MediaState::ready;
    UsbDrive failed;
    fake.usb_init_ok=false;
    assert(failed.step(fake.key,0)==Connection::failed);
    assert(failed.step(fake.key,0)==Connection::failed);
    assert(fake.usb_initializations==2 && fake.usb_services==2);
    fake.usb_init_ok=true;
}
SLATE_TEST(block_io_bounds_errors_reset_eject_and_exit_timeout) {
    fake.media_state=MediaState::ready;
    assert(fake.drive.step(fake.key,0)==UsbDrive::Connection::connected);
    host_command(scsi::read_capacity,8,true);status(0,0);
    assert(fake.in.size()==2 && be32(fake.in[0].data())==fake.disk.size()-1 && be32(fake.in[0].data()+4)==512);
    host_command(scsi::write,1024,false,1,2);
    for(unsigned i=0;i<16;++i) fake.out.emplace_back(64,uint8_t(i+1));
    fake.waiting=true;tick();assert(fake.in.empty() && fake.disk[1]==Block{} && !fake.drive.ready_to_leave(fake.key,0));
    assert(fake.pending_blocks==2);
    fake.waiting=false;status(0,0);assert(fake.disk[0]==Block{} && fake.disk[3]==Block{});
    host_command(scsi::read,1024,true,1,2);
    const auto reads_before=fake.reads_started;
    fake.block_send=true;fake.waiting=true;tick();
    assert(fake.reads_started==reads_before+1 && fake.in.empty());
    // Sectors go to the PC as the fake.key streams them, before its command completes.
    fake.block_send=false;fake.streamed=1;tick();
    assert(fake.in.size()==8 && fake.in[0]==Packet(64,1) && fake.in[7]==Packet(64,8));
    fake.waiting=false;fake.streamed=0;status(0,0);assert(fake.in.size()==17);
    for(unsigned i=0;i<16;++i) assert(fake.in[i]==Packet(64,uint8_t(i+1)));
    const auto intact=fake.disk;
    // Reads beyond one group prefetch the next group into the other buffer.
    for(unsigned i=0;i<fake.disk.size();++i) fake.disk[i].fill(uint8_t(i*3+1));
    const auto pattern=fake.disk;
    host_command(scsi::read,fake.disk.size()*512,true,0,fake.disk.size());
    const auto groups_before=fake.reads_started;
    status(0,0);
    assert(fake.reads_started==groups_before+3 && fake.in.size()==fake.disk.size()*8+1);
    for(unsigned i=0;i<fake.disk.size()*8;++i) assert(fake.in[i]==Packet(64,pattern[i/8][0]));
    host_command(scsi::read,fake.disk.size()*512,true,0,fake.disk.size());
    fake.block_send=true;tick();fake.block_send=false;
    assert(fake.reads_started==groups_before+5 && fake.in.empty());
    status(0,0);assert(fake.reads_started==groups_before+6);
    fake.disk=intact;
    host_command(scsi::write,2*group_bytes+512,false,0,fake.disk.size());
    for(unsigned i=0;i<2*group_packets+8;++i) fake.out.emplace_back(64,uint8_t(i+1));
    fake.waiting=true;tick();assert(fake.out.size()==8 && fake.in.empty() && fake.disk==intact && fake.pending_blocks==msc_group_blocks_max);
    fake.waiting=false;
    status(0,0);
    for(unsigned i=0;i<2*group_bytes+512;++i) assert(fake.disk[i/512][i%512]==uint8_t(i/64+1));
    assert(fake.pending_blocks==1);
    fake.disk=intact;
    for(unsigned received:{group_packets+4,2*group_packets}) {
        host_command(scsi::write,2*group_bytes,false,0,2*msc_group_blocks_max);
        for(unsigned i=0;i<received;++i) fake.out.emplace_back(64,255);
        fake.waiting=true;tick();assert(fake.out.empty() && fake.in.empty() && fake.pending);
        for(unsigned i=received;i<2*group_packets;++i) fake.out.emplace_back(64,255);
        fake.protected_key=true;fake.waiting=false;status(1,2*group_bytes);
        assert(fake.out.empty() && fake.disk==intact);fake.protected_key=false;
    }
    host_command(scsi::write,2*group_bytes,false,0,2*msc_group_blocks_max);
    for(unsigned i=0;i<2*group_packets;++i) fake.out.emplace_back(64,255);
    fake.waiting=true;tick();assert(fake.out.empty() && fake.pending);
    ++fake.epoch;++fake.medium;fake.waiting=false;tick();assert(fake.in.empty() && fake.disk==intact && !fake.pending);
    host_command(scsi::write,2*group_bytes,false,0,2*msc_group_blocks_max);
    for(unsigned i=0;i<2*group_packets;++i) fake.out.emplace_back(64,255);
    fake.waiting=true;tick();fake.waiting=false;fake.completions=1;fake.drive.step(fake.key,0);
    fake.completions=UINT32_MAX;fake.protected_key=true;status(1,group_bytes);fake.protected_key=false;
    assert(fake.disk[0][0]==255 && fake.disk[1][0]==255 && fake.disk[msc_group_blocks_max]==intact[msc_group_blocks_max] && fake.disk.back()==intact.back());
    fake.disk=intact;
    fake.protected_key=true;host_command(scsi::write,1024,false,1,2);
    for(unsigned i=0;i<16;++i) fake.out.emplace_back(64,255);
    status(1,1024);assert(fake.disk==intact);fake.protected_key=false;
    host_command(scsi::write,1024,false,fake.disk.size()-1,2);
    for(unsigned i=0;i<16;++i) fake.out.emplace_back(64,255);
    status(1,1024);assert(fake.out.empty() && fake.disk==intact);
    fake.protected_key=true;host_command(scsi::write,512,false,1,1);
    for(unsigned i=0;i<8;++i) fake.out.emplace_back(64,255);
    status(1,512);assert(fake.disk==intact);fake.protected_key=false;
    host_command(scsi::request_sense,18,true);fake.out.back()[19]=18;status(0,0);
    assert(fake.in.front()[2]==scsi::data_protect);
    host_command(scsi::write,1024,false,1,2);
    for(unsigned i=0;i<8;++i) fake.out.emplace_back(64,255);
    fake.waiting=true;tick();++fake.epoch;++fake.medium;fake.waiting=false;tick();assert(fake.in.empty() && fake.disk==intact && fake.drive.ready_to_leave(fake.key,0));
    fake.out.emplace_back(10,0);tick();assert(fake.stalled);
    ++fake.epoch;host_command(0x1b,0,false);fake.out.back()[19]=2;status(0,0);
    host_command(scsi::test_unit_ready,0,false);status(1,0);
    host_command(0x1b,0,false);fake.out.back()[19]=3;status(0,0);
    host_command(scsi::write,512,false,1,1);
    for(unsigned i=0;i<8;++i) fake.out.emplace_back(64,255);
    fake.waiting=true;tick();
    assert(!fake.drive.ready_to_leave(fake.key,SLATE_MICROSECONDS_PER_SECOND-1));
    assert(fake.drive.ready_to_leave(fake.key,SLATE_MICROSECONDS_PER_SECOND));
    assert(fake.in.empty() && fake.disk==intact);
}
