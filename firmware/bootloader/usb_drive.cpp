/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_drive.h"
#include "time_units.h"
#include "msc_protocol.h"
#include "usb_device.h"
#include "word_size.h"
#include <algorithm>

namespace slate {
namespace {
using namespace msc;
constexpr uint8_t cbw_bytes=31, cdb_max_bytes=16, phase_error=2, direction_in=0x80;
constexpr uint8_t mode_sense=0x1a, mode_sense_long=0x5a, start_stop=0x1b, prevent_removal=0x1e;
constexpr uint8_t format_capacities=0x23, caching_page=0x08, all_pages=0x3f;
constexpr uint8_t illegal_request=5, medium_error=3, invalid_opcode=0x20, invalid_field=0x24;
constexpr uint8_t outside_medium=0x21, read_error=0x11, write_error=0x0c, write_protected=0x27;
constexpr uint8_t removable=0x80, spc_version=4, inquiry_format=2, inquiry_vendor=8;
constexpr uint8_t mode_header=4, long_mode_header=8, cache_page_bytes=20;
constexpr uint8_t format_bytes=12, format_descriptor_bytes=8, formatted_medium=2;
constexpr uint8_t page_offset=2, inquiry_version_offset=2, inquiry_format_offset=3;
constexpr uint8_t page_header_bytes=2, format_type_offset=8;
constexpr uint8_t eject=2, load=3, removal_prevented=0x53;
}

bool UsbDrive::ready_to_leave(UsbMsc& key, uint32_t elapsed_us) {
    constexpr uint32_t exit_timeout_us=SLATE_MICROSECONDS_PER_SECOND;
    if(elapsed_us>=exit_timeout_us) return true;
    if(request_.identity && key.take(request_).status==SectorStatus::pending) return false;
    request_={};
    return true;
}
void UsbDrive::finish_data() {
    if(wire_left_==0) phase_=Phase::status;
    else phase_=input_?Phase::short_packet:Phase::discard;
}
void UsbDrive::fail(uint8_t sense,uint8_t code) {
    sense_key_=sense;
    asc_=code;
    result_=bot::failed;
    finish_data();
}
void UsbDrive::response(uint16_t length,uint16_t allocation) {
    length_=std::min(length,allocation);
    if(length_ && (!input_ || wire_left_<length_)) {
        result_=phase_error;
        finish_data();
        return;
    }
    if(length_) phase_=Phase::send;
    else finish_data();
}
void UsbDrive::command(const uint8_t* wrapper,MscStatus media) {
    tag_=le32(wrapper+bot::tag_offset);
    wire_left_=residue_=le32(wrapper+bot::size_offset);
    input_=(wrapper[bot::flags_offset]&direction_in)!=0;
    result_=bot::passed;
    blocks_=offset_=0;
    const uint8_t* cdb=wrapper+bot::cdb_offset;
    const uint8_t op=cdb[0];
    const auto cdb_bytes=wrapper[bot::cdb_size_offset];
    if(wrapper[bot::lun_offset]!=0 || (wrapper[bot::flags_offset]&~direction_in) ||
       cdb_bytes==0 || cdb_bytes>cdb_max_bytes) { fail(illegal_request,invalid_field);return; }
    const auto minimum=op<format_capacities?scsi::short_cdb:scsi::long_cdb;
    if(cdb_bytes<minimum) { fail(illegal_request,invalid_field);return; }
    if(op==scsi::inquiry) {
        if(cdb[1] || cdb[page_offset]) { fail(illegal_request,invalid_field);return; }
        __builtin_memset(buffer_[0],0,scsi::inquiry_bytes);
        buffer_[0][1]=removable;buffer_[0][inquiry_version_offset]=spc_version;buffer_[0][inquiry_format_offset]=inquiry_format;
        buffer_[0][scsi::inquiry_length_offset]=scsi::inquiry_bytes-scsi::inquiry_length_header;
        constexpr char identity[]="Slate   Fitted USB stick0001";
        __builtin_memcpy(buffer_[0]+inquiry_vendor,identity,sizeof(identity)-1);
        response(scsi::inquiry_bytes,cdb[scsi::allocation_offset]);
        return;
    }
    if(op==scsi::request_sense) {
        __builtin_memset(buffer_[0],0,scsi::sense_bytes);
        buffer_[0][0]=scsi::fixed_current;buffer_[0][scsi::fixed_key_offset]=sense_key_;
        buffer_[0][scsi::sense_additional_offset]=scsi::sense_bytes-scsi::sense_header_bytes;
        buffer_[0][scsi::fixed_asc_offset]=asc_;
        sense_key_=asc_=0;
        response(scsi::sense_bytes,cdb[scsi::allocation_offset]);
        return;
    }
    if(op==start_stop && (cdb[scsi::allocation_offset]&load)==load) ejected_=false;
    if(ejected_ || media.state!=MediaState::ready) { fail(scsi::not_ready,scsi::medium_absent);return; }
    medium_=media.epoch;
    switch(op) {
    case scsi::test_unit_ready:
        break;
    case prevent_removal:
        prevent_=(cdb[scsi::allocation_offset]&1)!=0;
        break;
    case start_stop:
        if((cdb[scsi::allocation_offset]&load)==eject) {
            if(prevent_) { fail(illegal_request,removal_prevented);return; }
            ejected_=true;
        }
        break;
    case mode_sense:
    case mode_sense_long: {
        const bool long_form=op==mode_sense_long;
        const uint8_t header=long_form?long_mode_header:mode_header;
        const uint8_t page=cdb[page_offset]&all_pages;
        if(page!=0 && page!=all_pages && page!=caching_page) { fail(illegal_request,invalid_field);return; }
        const uint8_t bytes=header+(page?cache_page_bytes:0);
        __builtin_memset(buffer_[0],0,bytes);
        buffer_[0][long_form?1:0]=bytes-(long_form?sizeof(uint16_t):sizeof(uint8_t));
        if(page) { buffer_[0][header]=caching_page;buffer_[0][header+1]=cache_page_bytes-page_header_bytes; }
        response(bytes,long_form?be16(cdb+scsi::read_blocks_offset-1):cdb[scsi::allocation_offset]);return;
    }
    case scsi::read_capacity:
        store_be32(buffer_[0], media.last_lba);
        store_be32(buffer_[0]+scsi::block_size_offset, msc_sector_bytes);
        response(scsi::capacity_bytes,scsi::capacity_bytes);return;
    case format_capacities:
        store_be32(buffer_[0], format_descriptor_bytes);
        store_be32(buffer_[0]+word_bytes, media.last_lba+1);
        store_be32(buffer_[0]+format_type_offset, msc_sector_bytes);
        buffer_[0][format_type_offset]=formatted_medium;
        response(format_bytes,be16(cdb+scsi::read_blocks_offset-1));return;
    case scsi::read:
    case scsi::write:
        lba_=be32(cdb+scsi::read_lba_offset);
        blocks_=be16(cdb+scsi::read_blocks_offset-1);
        if(!blocks_) break;
        if(lba_>media.last_lba || uint32_t(blocks_-1)>media.last_lba-lba_) {
            fail(illegal_request,outside_medium);return;
        }
        if(input_!=(op==scsi::read) || wire_left_!=uint32_t(blocks_)*msc_sector_bytes) {
            result_=phase_error;finish_data();return;
        }
        sent_=done_=issued_=0;
        phase_=input_?Phase::read:Phase::receive;
        return;
    default: fail(illegal_request,invalid_opcode);return;
    }
    finish_data();
}

void UsbDrive::settle(UsbMsc& key) {
    const auto result=key.take(request_);
    if(result.status==SectorStatus::pending) {
        if(phase_==Phase::read)
            done_=std::max<uint16_t>(done_,uint16_t(issued_-group_+key.streamed_blocks(request_)));
        return;
    }
    request_={};
    if(phase_==Phase::command || result_==phase_error) return;
    if(result.status!=SectorStatus::ok) {
        if(result.status==SectorStatus::read_only) fail(scsi::data_protect,write_protected);
        else fail(medium_error,input_?read_error:write_error);
        return;
    }
    if(input_) done_=issued_;
    else residue_-=uint32_t(group_)*msc_sector_bytes;
}

UsbDrive::Connection UsbDrive::step(UsbMsc& key,uint32_t now_us) {
    // Attach to the PC only when the fitted key can answer its first disk probes.
    if(connection_==Connection::waiting && key.status().state==MediaState::ready)
        connection_=slate_platform_usb_init()?Connection::connected:Connection::failed;
    if(connection_==Connection::connected) {
        slate_platform_usb_service();
        // Several passes drain queued USB-B packets between USB-A service steps.
        constexpr unsigned transfer_passes=8;
        for(unsigned pass=0;pass<transfer_passes;++pass) transfer(key,now_us);
    }
    return connection_;
}

void UsbDrive::transfer(UsbMsc& key,uint32_t now_us) {
    const auto epoch=slate_usb_drive_epoch();
    if(epoch!=epoch_) {
        epoch_=epoch;
        phase_=Phase::command;
        prevent_=false;
    }
    if(request_.identity) {
        settle(key);
        if(request_.identity && phase_!=Phase::read && phase_!=Phase::receive) return;
    }
    uint8_t packet[SLATE_USB_BULK_MAX_PACKET_BYTES];
    switch(phase_) {
    case Phase::command: {
        const int bytes=slate_usb_drive_receive(packet,epoch_);
        if(bytes<0) return;
        if(bytes!=cbw_bytes || le32(packet)!=bot::cbw_signature) {
            slate_usb_drive_stall();phase_=Phase::reset;return;
        }
        command(packet,key.status());return;
    }
    case Phase::read: {
        // Fetch the next group once its buffer has been sent; stream sectors as they arrive.
        if(!request_.identity && issued_<blocks_ && issued_-sent_<=msc_group_blocks_max) {
            const auto group=std::min<uint16_t>(blocks_-issued_,msc_group_blocks_max);
            const auto status=key.read_group(medium_,lba_+issued_,block(issued_),group,now_us,request_);
            if(status==SectorStatus::pending) { group_=group;issued_+=group; }
            else if(status!=SectorStatus::busy) { fail(scsi::not_ready,scsi::medium_absent);return; }
        }
        if(sent_==done_) return;
        const uint16_t count=std::min<uint16_t>(msc_sector_bytes-offset_,SLATE_USB_DRIVE_IN_BURST_BYTES);
        if(!slate_usb_drive_send(block(sent_)+offset_,count,epoch_)) return;
        offset_+=count;wire_left_-=count;residue_-=count;
        if(offset_==msc_sector_bytes) {
            offset_=0;
            if(++sent_==blocks_) finish_data();
        }
        return;
    }
    case Phase::write: {
        const auto group=std::min<uint16_t>(blocks_,msc_group_blocks_max);
        const auto status=key.write(medium_,lba_,write_buffer(),now_us,request_,group);
        if(status==SectorStatus::pending) {
            group_=group;
            lba_+=group;blocks_-=group;offset_=0;
            second_write_buffer_=!second_write_buffer_;
            phase_=blocks_?Phase::receive:Phase::status;
        } else if(status!=SectorStatus::busy) fail(scsi::not_ready,scsi::medium_absent);
        return;
    }
    case Phase::send: {
        const uint16_t count=std::min<uint16_t>(length_-offset_,SLATE_USB_DRIVE_IN_BURST_BYTES);
        if(!slate_usb_drive_send(buffer_[0]+offset_,count,epoch_)) return;
        offset_+=count;wire_left_-=count;residue_-=count;
        if(offset_==length_) {
            if(count%SLATE_USB_BULK_MAX_PACKET_BYTES==0) finish_data();
            else phase_=Phase::status;
        }
        return;
    }
    case Phase::receive:
    case Phase::discard: {
        const int bytes=slate_usb_drive_receive(packet,epoch_);
        if(bytes<0) return;
        const auto count=static_cast<uint32_t>(bytes);
        const auto expected=std::min<uint32_t>(wire_left_,sizeof(packet));
        if(count!=expected) { result_=phase_error;phase_=Phase::status;return; }
        wire_left_-=count;
        if(phase_==Phase::discard) {
            if(!wire_left_) phase_=Phase::status;
        } else {
            __builtin_memcpy(write_buffer()+offset_,packet,count);offset_+=count;
            if(offset_==std::min<uint16_t>(blocks_,msc_group_blocks_max)*msc_sector_bytes)
                phase_=Phase::write;
        }
        return;
    }
    case Phase::short_packet:
        if(slate_usb_drive_send(packet,0,epoch_)) phase_=Phase::status;
        return;
    case Phase::status:
        store_le32(packet, bot::csw_signature);store_le32(packet+bot::tag_offset, tag_);
        store_le32(packet+bot::size_offset, residue_);packet[bot::status_offset]=result_;
        if(slate_usb_drive_send(packet,bot::csw_bytes,epoch_))
            phase_=result_==phase_error?Phase::reset:Phase::command;
        return;
    case Phase::reset: return;
    }
}
}
