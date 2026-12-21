/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_msc.h"
#include "elapsed_time.h"
#include <algorithm>
#include "msc_protocol.h"
#include "time_units.h"
#include <cstddef>

namespace msc_timing {
constexpr uint32_t enumeration_us = 3 * SLATE_MICROSECONDS_PER_SECOND;
constexpr uint32_t command_us = SLATE_MICROSECONDS_PER_SECOND;
constexpr uint32_t debounce_us = 100 * SLATE_MICROSECONDS_PER_MILLISECOND;
constexpr uint32_t reset_hold_us = 20 * SLATE_MICROSECONDS_PER_MILLISECOND;
constexpr uint32_t reset_recovery_us = 10 * SLATE_MICROSECONDS_PER_MILLISECOND;
constexpr uint32_t address_recovery_us = 2 * SLATE_MICROSECONDS_PER_MILLISECOND;
constexpr uint32_t retry_packet_us = 100;
constexpr uint32_t retry_media_us = 100 * SLATE_MICROSECONDS_PER_MILLISECOND;
}

namespace usb {
constexpr uint8_t input = 0x80, endpoint_number = 0x0F, endpoint_address = input | endpoint_number;
constexpr uint8_t control_packet_min = 8, device_address = 1;
constexpr uint8_t get_descriptor = 6, set_address = 5, set_configuration = 9, clear_feature = 1;
constexpr uint8_t device = 1, configuration = 2, interface = 4, endpoint = 5;
constexpr uint8_t device_bytes = 18, configuration_bytes = 9, interface_bytes = 9, endpoint_bytes = 7;
constexpr uint8_t descriptor_header_bytes = 2, device_packet_offset = 7;
constexpr uint8_t vendor_offset = 8, product_offset = 10, configurations_offset = 17;
constexpr uint8_t configuration_total_offset = 2, configuration_interfaces_offset = 4;
constexpr uint8_t configuration_value_offset = 5, configuration_attributes_offset = 7;
constexpr uint8_t configuration_required_attribute = 0x80;
constexpr uint8_t interface_number_offset = 2, interface_alt_offset = 3, interface_endpoints_offset = 4;
constexpr uint8_t interface_class_offset = 5, interface_subclass_offset = 6, interface_protocol_offset = 7;
constexpr uint8_t endpoint_address_offset = 2, endpoint_attributes_offset = 3, endpoint_packet_offset = 4;
constexpr uint8_t bulk_attributes = 2, endpoint_recipient = 2, msb_shift = 8;
constexpr uint8_t setup_value_offset = 2, setup_index_offset = 4, setup_length_offset = 6;
constexpr uint8_t no_feature_value = 0;
}
namespace {
using namespace msc_timing;
using namespace slate::msc;
constexpr uint8_t msc_bulk_endpoints = 2;
constexpr std::size_t msc_workspace_budget_bytes = 768;
bool valid_packet(uint16_t bytes) {
    return bytes >= usb::control_packet_min && bytes <= SLATE_HOST_PACKET_BYTES && (bytes & (bytes - 1)) == 0;
}
bool same_request(slate::SectorRequest a, slate::SectorRequest b) {
    return a.identity != 0 && a.identity == b.identity && a.epoch == b.epoch;
}
slate_host_pid toggle(slate_host_pid pid) { return pid == SLATE_HOST_DATA0 ? SLATE_HOST_DATA1 : SLATE_HOST_DATA0; }
void advance(slate_host_pid& pid, uint32_t packets) {
    if (packets & 1U) pid = toggle(pid);
}
uint8_t packet_bytes(uint16_t remaining, uint8_t limit) {
    return remaining < limit ? static_cast<uint8_t>(remaining) : limit;
}
}

namespace slate {
static_assert(sizeof(UsbMsc) <= msc_workspace_budget_bytes, "bounded MSC workspace");

MscStatus UsbMsc::status() const {
    auto media = MediaState::enumerating;
    if (!attached_) media = MediaState::absent;
    else if (state_ == State::rejected) media = MediaState::rejected;
    else if (retired_ || (!enumerated_ && recovery_used_)) media = MediaState::recovering;
    else if (enumerated_) media = MediaState::ready;
    return {media, epoch_, last_lba_, enumeration_us_, vendor_, product_, attached_};
}
SectorStatus UsbMsc::read(uint32_t epoch, uint32_t lba, uint32_t now_us, SectorRequest& request) {
    return submit(Work::read, epoch, lba, nullptr, now_us, request, 1, workspace_);
}
SectorStatus UsbMsc::read_group(uint32_t epoch, uint32_t lba, uint8_t* destination, uint16_t blocks,
                               uint32_t now_us, SectorRequest& request) {
    if (!destination) {
        request = {};
        return SectorStatus::range;
    }
    return submit(Work::read, epoch, lba, nullptr, now_us, request, blocks, destination);
}
uint16_t UsbMsc::streamed_blocks(SectorRequest request) const {
    if (!same_request(request, request_) || work_ != Work::read) return 0;
    return static_cast<uint16_t>((phase_ == Phase::data ? offset_ : data_actual_) / msc_sector_bytes);
}
SectorStatus UsbMsc::write(uint32_t epoch, uint32_t lba, const uint8_t* bytes, uint32_t now_us,
                           SectorRequest& request, uint16_t blocks) {
    return submit(Work::write, epoch, lba, bytes, now_us, request, blocks, nullptr);
}
SectorStatus UsbMsc::submit(Work work, uint32_t epoch, uint32_t lba, const uint8_t* bytes,
                            uint32_t now_us, SectorRequest& request, uint16_t blocks, uint8_t* destination) {
    request = {};
    if (!enumerated_ || retired_ || !slate_host_link_current(link_)) return SectorStatus::absent;
    if (epoch != epoch_) return SectorStatus::stale;
    if (state_ != State::mounted || request_.identity != 0) return SectorStatus::busy;
    if (lba > last_lba_ || (work == Work::write && !bytes) || blocks == 0 ||
        blocks > msc_group_blocks_max || uint32_t(blocks - 1) > last_lba_ - lba) return SectorStatus::range;
    if (tag_ == UINT32_MAX || packet_identity_ == UINT32_MAX || request_identity_ == UINT32_MAX)
        return SectorStatus::transport;
    blocks_ = static_cast<uint8_t>(blocks);
    read_bytes_ = destination;
    request_ = {epoch_, ++request_identity_};
    request = request_;
    result_ = SectorStatus::pending;
    read_retried_ = false;
    read_operation_ = work == Work::read;
    operation_us_ = now_us;
    operation_lba_ = lba;
    if (work == Work::write) {
        if (blocks == 1) {
            __builtin_memcpy(workspace_, bytes, msc_sector_bytes);
            write_bytes_ = workspace_;
        } else write_bytes_ = bytes;
    }
    begin(work, now_us);
    return result_;
}
SectorResult UsbMsc::take(SectorRequest request) {
    if (!same_request(request, request_)) return {SectorStatus::stale, nullptr, 0};
    if (result_ == SectorStatus::ok && !slate_host_link_current(link_)) result_ = SectorStatus::removed;
    const SectorResult result{result_, result_ == SectorStatus::ok && read_operation_ ? read_bytes_ : nullptr,
                              elapsed_us_};
    if (result_ != SectorStatus::pending) request_ = {};
    return result;
}
void UsbMsc::finish_operation(SectorStatus result, uint32_t now_us) {
    if (request_.identity != 0 && result_ == SectorStatus::pending) {
        result_ = result;
        elapsed_us_ = now_us - operation_us_;
    }
}
bool UsbMsc::new_epoch(uint32_t now_us) {
    if (epoch_ == UINT32_MAX) {
        state_ = State::rejected;
        return false;
    }
    ++epoch_;
    retired_ = false;
    state_us_ = now_us;
    return true;
}
void UsbMsc::change_link(slate_host_port port, uint32_t now_us) {
    finish_operation(SectorStatus::removed, now_us);
    if (result_ == SectorStatus::ok) result_ = SectorStatus::removed;
    if (state_ == State::reset_hold) slate_host_port_reset(false);
    slate_host_cancel(now_us);
    pending_ = false;
    retired_ = true;
    attached_ = port.attached;
    link_ = port.link;
    configured_ = false;
    enumerated_ = false;
    recovery_used_ = false;
    attached_us_ = now_us;
    enumeration_us_ = 0;
    last_lba_ = 0;
    vendor_ = 0;
    product_ = 0;
    state_ = State::quiesce;
}
void UsbMsc::start_reset(uint32_t now_us) {
    configured_ = false;
    control_packet_ = usb::control_packet_min;
    slate_host_port_reset(true);
    state_us_ = now_us;
    state_ = State::reset_hold;
}
void UsbMsc::fail(SectorStatus reason, uint32_t now_us) {
    finish_operation(reason, now_us);
    if (result_ == SectorStatus::ok) result_ = reason;
    slate_host_cancel(now_us);
    pending_ = false;
    retired_ = true;
    if (enumerated_) attached_us_ = now_us;
    enumerated_ = false;
    if (recovery_used_ || elapsed(now_us, attached_us_, enumeration_us)) {
        state_ = State::rejected;
    } else {
        state_ = State::quiesce;
        recovery_used_ = true;
    }
}
void UsbMsc::step(uint32_t now_us) {
    const auto port = slate_host_port_step(now_us);
    if (port.link != link_ || port.attached != attached_) change_link(port, now_us);
    if (state_ == State::detached || state_ == State::rejected) return;
    if (!attached_) {
        if (slate_host_quiescent()) state_ = State::detached;
        return;
    }
    if (request_.identity && result_ == SectorStatus::pending && elapsed(now_us, operation_us_, command_us)) {
        fail(SectorStatus::timeout, now_us);
        return;
    }
    if (!enumerated_ && elapsed(now_us, attached_us_, enumeration_us)) {
        fail(SectorStatus::timeout, now_us);
        return;
    }
    switch (state_) {
    case State::quiesce:
        if (!port.operational || !slate_host_quiescent() || !new_epoch(now_us)) return;
        if (recovery_used_) {
            if (configured_ && port.full_speed_enabled) begin(Work::reset, now_us);
            else start_reset(now_us);
        } else {
            state_ = State::debounce;
        }
        break;
    case State::debounce:
        if (elapsed(now_us, state_us_, debounce_us)) start_reset(now_us);
        break;
    case State::reset_hold:
        if (!elapsed(now_us, state_us_, reset_hold_us)) return;
        slate_host_port_reset(false);
        state_us_ = now_us;
        state_ = State::reset_wait;
        break;
    case State::reset_wait:
        if (elapsed(now_us, state_us_, reset_recovery_us) && port.full_speed_enabled)
            begin(Work::device_prefix, now_us);
        break;
    case State::media_wait:
        if (elapsed(now_us, state_us_, retry_media_us))
            begin(enumerated_ ? Work::read : Work::ready, now_us);
        break;
    case State::descriptors:
        descriptor_step(now_us);
        break;
    case State::control:
    case State::bulk:
        if (elapsed(now_us, command_us_, command_us))
            fail(SectorStatus::timeout, now_us);
        else service_transfer(now_us);
        break;
    default:
        break;
    }
}
void UsbMsc::begin_control(uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint16_t length) {
    setup_[0] = type;
    setup_[1] = request;
    store_le16(setup_ + usb::setup_value_offset, value);
    store_le16(setup_ + usb::setup_index_offset, index);
    store_le16(setup_ + usb::setup_length_offset, length);
    length_ = length;
    offset_ = 0;
    phase_ = Phase::setup;
    control_pid_ = SLATE_HOST_DATA1;
    state_ = State::control;
}
void UsbMsc::begin_bulk(uint8_t opcode, uint8_t cdb_length, uint16_t length) {
    __builtin_memset(wrapper_, 0, sizeof(wrapper_));
    store_le32(wrapper_, bot::cbw_signature);
    store_le32(wrapper_ + bot::tag_offset, ++tag_);
    store_le32(wrapper_ + bot::size_offset, length);
    wrapper_[bot::flags_offset] = length && work_ != Work::write ? usb::input : 0;
    wrapper_[bot::lun_offset] = bot::lun;
    wrapper_[bot::cdb_size_offset] = cdb_length;
    wrapper_[bot::cdb_offset] = opcode;
    data_length_ = length;
    offset_ = 0;
    data_actual_ = 0;
    csw_retried_ = false;
    phase_ = Phase::cbw;
    state_ = State::bulk;
}
void UsbMsc::begin(Work work, uint32_t now_us) {
    work_ = work;
    command_us_ = now_us;
    nacked_ = false;
    switch (work) {
    case Work::device_prefix:
    case Work::device:
        begin_control(usb::input, usb::get_descriptor, usb::device << usb::msb_shift, 0,
                      work == Work::device_prefix ? usb::control_packet_min : usb::device_bytes);
        break;
    case Work::address:
        begin_control(0, usb::set_address, usb::device_address, 0, 0);
        break;
    case Work::config_prefix:
    case Work::config:
        begin_control(usb::input, usb::get_descriptor, usb::configuration << usb::msb_shift, 0,
                      work == Work::config_prefix ? usb::configuration_bytes : le16(workspace_ + usb::configuration_total_offset));
        break;
    case Work::configure:
        begin_control(0, usb::set_configuration, configuration_, 0, 0);
        break;
    case Work::lun:
        begin_control(bot::interface_class_in, bot::get_max_lun, 0, interface_, bot::max_lun_bytes);
        break;
    case Work::reset:
        begin_control(bot::interface_class_out, bot::reset, 0, interface_, 0);
        break;
    case Work::reset_clear_in:
    case Work::reset_clear_out:
        begin_control(usb::endpoint_recipient, usb::clear_feature, usb::no_feature_value,
                      work == Work::reset_clear_out ? bulk_out_ : bulk_in_, 0);
        break;
    default:
        if (tag_ == UINT32_MAX) {
            fail(SectorStatus::transport, now_us);
            return;
        }
        if (work == Work::read || work == Work::write) {
            const uint8_t blocks = blocks_;
            begin_bulk(work == Work::read ? scsi::read : scsi::write, scsi::long_cdb,
                       static_cast<uint16_t>(blocks * msc_sector_bytes));
            store_be32(wrapper_ + bot::cdb_offset + scsi::read_lba_offset, operation_lba_);
            wrapper_[bot::cdb_offset + scsi::read_blocks_offset] = blocks;
        } else if (work == Work::capacity) {
            begin_bulk(scsi::read_capacity, scsi::long_cdb, scsi::capacity_bytes);
        } else if (work == Work::ready) {
            begin_bulk(scsi::test_unit_ready, scsi::short_cdb, 0);
        } else {
            const bool inquiry = work == Work::inquiry;
            const uint8_t bytes = inquiry ? scsi::inquiry_bytes : scsi::sense_bytes;
            begin_bulk(inquiry ? scsi::inquiry : scsi::request_sense, scsi::short_cdb, bytes);
            wrapper_[bot::cdb_offset + scsi::allocation_offset] = bytes;
        }
        break;
    }
}
void UsbMsc::service_transfer(uint32_t now_us) {
    const bool before_address = work_ <= Work::address;
    if (work_ == Work::config_prefix && !elapsed(now_us, state_us_, address_recovery_us)) return;
    struct slate_host_packet packet{packet_identity_, static_cast<uint8_t>(before_address ? 0 : usb::device_address),
                                    0, control_packet_, 0, SLATE_HOST_DATA1};
    const uint8_t* out = nullptr;
    uint8_t* in = packet_;
    switch (phase_) {
    case Phase::setup:
        out = setup_;
        packet.length = sizeof(setup_);
        packet.pid = SLATE_HOST_SETUP;
        break;
    case Phase::control_data:
        packet.endpoint = usb::input;
        packet.length = packet_bytes(length_ - offset_, control_packet_);
        packet.pid = control_pid_;
        break;
    case Phase::control_status:
        if ((setup_[0] & usb::input) == 0) packet.endpoint = usb::input;
        break;
    case Phase::cbw:
        packet.endpoint = bulk_out_;
        packet.max_packet = out_packet_;
        packet.length = packet_bytes(cbw_bytes - offset_, out_packet_);
        packet.pid = out_pid_;
        out = wrapper_ + offset_;
        break;
    case Phase::data:
        if (work_ == Work::write) {
            packet.endpoint = bulk_out_;
            packet.max_packet = out_packet_;
            packet.length = data_length_ - offset_;
            packet.pid = out_pid_;
            out = write_bytes_ + offset_;
            break;
        }
        [[fallthrough]];
    case Phase::csw:
        packet.endpoint = bulk_in_;
        packet.max_packet = in_packet_;
        packet.length = packet_bytes((phase_ == Phase::data ? data_length_ : bot::csw_bytes) - offset_, in_packet_);
        if (phase_ == Phase::data && work_ == Work::read) {
            packet.length = data_length_ - offset_;
            in = read_bytes_ + offset_;
        }
        packet.pid = in_pid_;
        break;
    }
    if (!pending_) {
        if (nacked_ && !elapsed(now_us, nak_us_, retry_packet_us)) return;
        if (packet_identity_ == UINT32_MAX) {
            fail(SectorStatus::transport, now_us);
            return;
        }
        packet.identity = packet_identity_ + 1;
        if (slate_host_submit(&packet, out, in)) {
            packet_identity_ = packet.identity;
            pending_ = true;
            nacked_ = false;
        }
        return;
    }
    slate_host_completion result{};
    if (!slate_host_reap(&result) || result.identity != packet_identity_) return;
    pending_ = false;
    if (packet.length > packet.max_packet &&
        (result.status == SLATE_HOST_NAK || result.status == SLATE_HOST_STALL)) {
        // Only packets acknowledged before the halt belong to the completed prefix.
        if (result.actual >= packet.length || result.actual % packet.max_packet != 0) {
            fail(SectorStatus::transport, now_us);
            return;
        }
        offset_ += result.actual;
        advance((packet.endpoint & usb::input) ? in_pid_ : out_pid_, result.actual / packet.max_packet);
    }
    switch (result.status) {
    case SLATE_HOST_ACK:
        if (result.actual > packet.length || ((packet.endpoint & usb::input) == 0 && result.actual != packet.length))
            fail(SectorStatus::transport, now_us);
        else finish_packet(result.actual, packet.length, now_us);
        break;
    case SLATE_HOST_NAK:
        nacked_ = true;
        nak_us_ = now_us;
        break;
    case SLATE_HOST_STALL:
        packet_stalled(now_us);
        break;
    default:
        fail(SectorStatus::transport, now_us);
        break;
    }
}
void UsbMsc::finish_packet(uint16_t actual, uint16_t requested, uint32_t now_us) {
    switch (phase_) {
    case Phase::setup:
        phase_ = length_ == 0 ? Phase::control_status : Phase::control_data;
        break;
    case Phase::control_data:
        __builtin_memcpy(workspace_ + offset_, packet_, actual);
        offset_ += actual;
        control_pid_ = toggle(control_pid_);
        if (actual < requested || offset_ == length_) phase_ = Phase::control_status;
        break;
    case Phase::control_status:
        control_done(now_us);
        break;
    case Phase::cbw:
        offset_ += actual;
        out_pid_ = toggle(out_pid_);
        if (offset_ == cbw_bytes) {
            offset_ = 0;
            phase_ = data_length_ == 0 ? Phase::csw : Phase::data;
        }
        break;
    case Phase::data:
        if (work_ == Work::write) advance(out_pid_, actual / out_packet_);
        else {
            if (work_ != Work::read) __builtin_memcpy(workspace_ + offset_, packet_, actual);
            advance(in_pid_, actual / in_packet_ + (actual < requested || actual % in_packet_ != 0));
        }
        offset_ += actual;
        if (actual < requested || offset_ == data_length_) {
            data_actual_ = offset_;
            offset_ = 0;
            phase_ = Phase::csw;
        }
        break;
    case Phase::csw:
        __builtin_memcpy(wrapper_ + offset_, packet_, actual);
        offset_ += actual;
        in_pid_ = toggle(in_pid_);
        if (offset_ == bot::csw_bytes) bulk_done(now_us);
        else if (actual < requested) fail(SectorStatus::transport, now_us);
        break;
    }
}
void UsbMsc::packet_stalled(uint32_t now_us) {
    if (work_ == Work::lun && phase_ != Phase::setup) {
        begin(Work::inquiry, now_us);
    } else if (phase_ == Phase::data) {
        data_actual_ = offset_;
        bulk_clear_ = work_ == Work::write ? bulk_out_ : bulk_in_;
        begin_control(usb::endpoint_recipient, usb::clear_feature, usb::no_feature_value, bulk_clear_, 0);
        csw_retried_ = false;
    } else if (phase_ == Phase::csw && offset_ == 0 && !csw_retried_) {
        csw_retried_ = true;
        bulk_clear_ = bulk_in_;
        begin_control(usb::endpoint_recipient, usb::clear_feature, usb::no_feature_value, bulk_in_, 0);
    } else {
        fail(SectorStatus::transport, now_us);
    }
}
void UsbMsc::control_done(uint32_t now_us) {
    if (offset_ != length_) {
        fail(SectorStatus::transport, now_us);
        return;
    }
    if (work_ >= Work::inquiry && work_ <= Work::write) {
        (bulk_clear_ == bulk_in_ ? in_pid_ : out_pid_) = SLATE_HOST_DATA0;
        phase_ = Phase::csw;
        state_ = State::bulk;
        return;
    }
    switch (work_) {
    case Work::device_prefix:
    case Work::device:
        if (workspace_[0] != usb::device_bytes || workspace_[1] != usb::device ||
            !valid_packet(workspace_[usb::device_packet_offset]) ||
            (work_ == Work::device && (workspace_[usb::device_packet_offset] != control_packet_ ||
                                       workspace_[usb::configurations_offset] == 0))) break;
        control_packet_ = workspace_[usb::device_packet_offset];
        if (work_ == Work::device_prefix) begin(Work::device, now_us);
        else {
            vendor_ = le16(workspace_ + usb::vendor_offset);
            product_ = le16(workspace_ + usb::product_offset);
            begin(Work::address, now_us);
        }
        return;
    case Work::address:
        state_us_ = now_us;
        begin(Work::config_prefix, now_us);
        return;
    case Work::config_prefix:
    case Work::config: {
        const auto total = le16(workspace_ + usb::configuration_total_offset);
        if (workspace_[0] != usb::configuration_bytes || workspace_[1] != usb::configuration ||
            total < usb::configuration_bytes || total > sizeof(workspace_) ||
            workspace_[usb::configuration_interfaces_offset] == 0 ||
            workspace_[usb::configuration_value_offset] == 0 ||
            (workspace_[usb::configuration_attributes_offset] & usb::configuration_required_attribute) == 0)
            break;
        if (work_ == Work::config_prefix) {
            configuration_ = workspace_[usb::configuration_value_offset];
            begin(Work::config, now_us);
        } else {
            if (total != length_ || workspace_[usb::configuration_value_offset] != configuration_) break;
            offset_ = usb::configuration_bytes;
            descriptor_interfaces_ = 0;
            descriptor_endpoints_ = 0;
            descriptor_expected_ = 0;
            saw_interface_ = false;
            selecting_ = false;
            bulk_in_ = 0;
            bulk_out_ = 0;
            state_ = State::descriptors;
        }
        return;
    }
    case Work::configure:
        configured_ = true;
        in_pid_ = SLATE_HOST_DATA0;
        out_pid_ = SLATE_HOST_DATA0;
        begin(Work::lun, now_us);
        return;
    case Work::lun:
        if (workspace_[0] != bot::lun) break;
        begin(Work::inquiry, now_us);
        return;
    case Work::reset:
        begin(Work::reset_clear_in, now_us);
        return;
    case Work::reset_clear_in:
        begin(Work::reset_clear_out, now_us);
        return;
    case Work::reset_clear_out:
        in_pid_ = SLATE_HOST_DATA0;
        out_pid_ = SLATE_HOST_DATA0;
        begin(Work::lun, now_us);
        return;
    default:
        break;
    }
    fail(SectorStatus::transport, now_us);
}
void UsbMsc::descriptor_step(uint32_t now_us) {
    const uint8_t interfaces = workspace_[usb::configuration_interfaces_offset];
    if (offset_ == length_) {
        if (descriptor_interfaces_ == interfaces && descriptor_endpoints_ == descriptor_expected_ &&
            bulk_in_ != 0 && bulk_out_ != 0) begin(Work::configure, now_us);
        else fail(SectorStatus::transport, now_us);
        return;
    }
    const auto remaining = length_ - offset_;
    const uint8_t* const d = workspace_ + offset_;
    if (remaining < usb::descriptor_header_bytes || d[0] < usb::descriptor_header_bytes || d[0] > remaining) {
        fail(SectorStatus::transport, now_us);
        return;
    }
    offset_ += d[0];
    if (d[1] == usb::interface) {
        if (d[0] < usb::interface_bytes || descriptor_endpoints_ != descriptor_expected_ ||
            d[usb::interface_number_offset] >= interfaces) {
            fail(SectorStatus::transport, now_us);
            return;
        }
        const bool base = d[usb::interface_alt_offset] == 0;
        if ((base && d[usb::interface_number_offset] != descriptor_interfaces_) ||
            (!base && (!saw_interface_ || d[usb::interface_number_offset] != descriptor_interfaces_ - 1))) {
            fail(SectorStatus::transport, now_us);
            return;
        }
        if (base) ++descriptor_interfaces_;
        saw_interface_ = true;
        descriptor_expected_ = d[usb::interface_endpoints_offset];
        descriptor_endpoints_ = 0;
        endpoint_seen_ = 0;
        selecting_ = base && d[usb::interface_class_offset] == bot::msc &&
                     d[usb::interface_subclass_offset] == bot::transparent_scsi &&
                     d[usb::interface_protocol_offset] == bot::bulk_only;
        if (selecting_) {
            if (descriptor_expected_ != msc_bulk_endpoints || bulk_in_ != 0 || bulk_out_ != 0) {
                fail(SectorStatus::transport, now_us);
                return;
            }
            interface_ = d[usb::interface_number_offset];
        }
    } else if (d[1] == usb::endpoint) {
        if (d[0] < usb::endpoint_bytes || !saw_interface_ || descriptor_endpoints_ == descriptor_expected_) {
            fail(SectorStatus::transport, now_us);
            return;
        }
        const uint8_t address = d[usb::endpoint_address_offset];
        const uint8_t number = address & usb::endpoint_number;
        const bool input = (address & usb::input) != 0;
        const uint32_t bit = uint32_t{1} << (number + (input ? usb::endpoint_number + 1 : 0));
        if (number == 0 || (address & ~usb::endpoint_address) != 0 || (endpoint_seen_ & bit) != 0) {
            fail(SectorStatus::transport, now_us);
            return;
        }
        endpoint_seen_ |= bit;
        ++descriptor_endpoints_;
        if (!selecting_) return;
        const uint16_t bytes = le16(d + usb::endpoint_packet_offset);
        if (d[usb::endpoint_attributes_offset] != usb::bulk_attributes || !valid_packet(bytes) ||
            (input ? bulk_in_ : bulk_out_) != 0) {
            fail(SectorStatus::transport, now_us);
            return;
        }
        (input ? bulk_in_ : bulk_out_) = address;
        (input ? in_packet_ : out_packet_) = static_cast<uint8_t>(bytes);
    } else if (d[1] == usb::configuration || d[1] == usb::device) {
        fail(SectorStatus::transport, now_us);
    }
}
void UsbMsc::bulk_done(uint32_t now_us) {
    const uint8_t status = wrapper_[bot::status_offset];
    const uint32_t residue = le32(wrapper_ + bot::size_offset);
    const uint32_t undelivered = data_length_ - static_cast<uint32_t>(data_actual_);
    if (le32(wrapper_) != bot::csw_signature || le32(wrapper_ + bot::tag_offset) != tag_ ||
        (work_ == Work::write && status == bot::failed ? residue < undelivered || residue > data_length_ :
            residue != undelivered) ||
        (status != bot::passed && status != bot::failed)) {
        fail(SectorStatus::transport, now_us);
        return;
    }
    if (status == bot::failed) {
        if (work_ == Work::sense) fail(SectorStatus::media, now_us);
        else {
            sensed_ = work_;
            begin(Work::sense, now_us);
        }
        return;
    }
    if (work_ == Work::sense) {
        sense_done(now_us);
        return;
    }
    if (data_actual_ != data_length_) {
        fail(SectorStatus::transport, now_us);
        return;
    }
    switch (work_) {
    case Work::inquiry:
        if (workspace_[0] == scsi::direct_access &&
            workspace_[scsi::inquiry_length_offset] >= scsi::inquiry_bytes - scsi::inquiry_length_header) {
            begin(Work::ready, now_us);
            return;
        }
        break;
    case Work::ready:
        begin(Work::capacity, now_us);
        return;
    case Work::capacity:
        last_lba_ = be32(workspace_);
        if (last_lba_ != UINT32_MAX && be32(workspace_ + scsi::block_size_offset) == msc_sector_bytes) {
            enumeration_us_ = now_us - attached_us_;
            enumerated_ = true;
            state_ = State::mounted;
            return;
        }
        break;
    case Work::read:
    case Work::write:
        finish_operation(SectorStatus::ok, now_us);
            state_ = State::mounted;
        return;
    default:
        break;
    }
    fail(SectorStatus::media, now_us);
}
void UsbMsc::sense_done(uint32_t now_us) {
    const uint8_t response = workspace_[0] & scsi::sense_response_mask;
    const bool fixed = response == scsi::fixed_current;
    if (data_actual_ < scsi::sense_min_bytes || (!fixed && response != scsi::descriptor_current) ||
        (fixed && (data_actual_ <= scsi::fixed_asc_offset + scsi::sense_ascq_delta ||
                   workspace_[scsi::sense_additional_offset] <= scsi::fixed_asc_offset +
                       scsi::sense_ascq_delta - scsi::sense_header_bytes))) {
        fail(SectorStatus::media, now_us);
        return;
    }
    const uint8_t key = workspace_[fixed ? scsi::fixed_key_offset : scsi::descriptor_key_offset] & scsi::sense_key_mask;
    const uint8_t asc_offset = fixed ? scsi::fixed_asc_offset : scsi::descriptor_asc_offset;
    const uint8_t asc = workspace_[asc_offset];
    const uint8_t ascq = workspace_[asc_offset + scsi::sense_ascq_delta];
    const bool warming = key == scsi::not_ready && asc == scsi::logical_unit_not_ready && ascq == scsi::becoming_ready;
    if (sensed_ == Work::read) {
        if (!read_retried_ && (warming || key == scsi::aborted_command)) {
            read_retried_ = true;
        } else if (key == scsi::unit_attention || (key == scsi::not_ready && asc == scsi::medium_absent)) {
            fail(SectorStatus::media, now_us);
            return;
        } else {
            finish_operation(SectorStatus::media, now_us);
                    state_ = State::mounted;
            return;
        }
    } else if (sensed_ == Work::write) {
        if (key == scsi::unit_attention || (key == scsi::not_ready && asc == scsi::medium_absent)) {
            fail(SectorStatus::media, now_us);
        } else {
            finish_operation(key == scsi::data_protect ? SectorStatus::read_only :
                SectorStatus::media,
                now_us);
                    state_ = State::mounted;
        }
        return;
    } else if ((sensed_ != Work::ready && sensed_ != Work::capacity) ||
               (key != scsi::not_ready && key != scsi::unit_attention)) {
        fail(SectorStatus::media, now_us);
        return;
    }
    state_us_ = now_us;
    state_ = State::media_wait;
}
}
