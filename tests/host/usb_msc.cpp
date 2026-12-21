/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "usb_msc.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <deque>
#include <vector>

using namespace slate;
namespace {
using Bytes = std::vector<uint8_t>;
struct Transaction {
    uint8_t address;
    uint8_t endpoint;
    slate_host_pid pid;
    uint8_t packet_size;
    uint16_t requested;
    slate_host_packet_status result;
    Bytes bytes;
    uint16_t acknowledged{};
};
struct Fixture {
    UsbMsc device;
    slate_host_port port{0, false, false, true};
    std::deque<Transaction> wire;
    uint32_t now = 1000;
    uint32_t outstanding = 0;
    uint32_t tag = 0;
    size_t setups = 0;
    size_t resets = 0;
    size_t cancels = 0;
    uint8_t bulk_in = 0x84, bulk_out = 0x02, bulk_packet = 64;
    slate_host_pid in_pid = SLATE_HOST_DATA0, out_pid = SLATE_HOST_DATA0;
    uint8_t* destination = nullptr;
    bool hold = false, stale = false, retiring = false;
    void tick(uint32_t elapsed = 1000) {
        now += elapsed;
        device.step(now);
    }
    void drain() {
        for (size_t i = 0; !wire.empty() && i < 400; ++i) tick();
        assert(wire.empty());
        tick();
    }
    void attach(bool connected = true) {
        ++port.link;
        port.attached = connected;
        port.full_speed_enabled = false;
        tick();
    }
    void expect(uint8_t address, uint8_t endpoint, uint8_t max_packet, slate_host_pid pid,
                uint16_t length, Bytes bytes = {}, slate_host_packet_status status = SLATE_HOST_ACK) {
        wire.push_back({address, endpoint, pid, max_packet, length, status, std::move(bytes)});
    }
    void control(uint8_t address, const Bytes& setup, const Bytes& data = {}, uint8_t max_packet = 64,
                 bool stall = false) {
        expect(address, 0, max_packet, SLATE_HOST_SETUP, 8, setup);
        const bool input = (setup[0] & 0x80) != 0;
        const size_t requested = setup[6] | (setup[7] << 8);
        if (stall) {
            expect(address, 0x80, max_packet, SLATE_HOST_DATA1,
                   static_cast<uint8_t>(requested), {}, SLATE_HOST_STALL);
            return;
        }
        auto pid = SLATE_HOST_DATA1;
        for (size_t offset = 0; offset < requested; offset += max_packet) {
            const auto length = std::min<size_t>(requested - offset, max_packet);
            const auto actual = std::min<size_t>(data.size() - offset, length);
            expect(address, 0x80, max_packet, pid, static_cast<uint8_t>(length),
                   Bytes(data.begin() + offset, data.begin() + offset + actual));
            if (actual != length) break;
            pid = pid == SLATE_HOST_DATA1 ? SLATE_HOST_DATA0 : SLATE_HOST_DATA1;
        }
        expect(address, input ? 0 : 0x80, max_packet, SLATE_HOST_DATA1, 0);
    }
    void before_configuration(Bytes configuration = {}, bool full = true) {
        const Bytes descriptor{18, 1, 0x00, 0x02, 0, 0, 0, 64,
                               0x34, 0x12, 0x78, 0x56, 0, 1, 0, 0, 0, 1};
        control(0, {0x80, 6, 0, 1, 0, 0, 8, 0}, Bytes(descriptor.begin(), descriptor.begin() + 8), 8);
        control(0, {0x80, 6, 0, 1, 0, 0, 18, 0}, descriptor);
        control(0, {0, 5, 1, 0, 0, 0, 0, 0});
        if (configuration.empty())
            configuration = {9, 2, 32, 0, 1, 2, 0, 0x80, 50, 9, 4, 0, 0, 2, 8, 6, 0x50, 0,
                             7, 5, bulk_out, 2, bulk_packet, 0, 0, 7, 5, bulk_in, 2, bulk_packet, 0, 0};
        control(1, {0x80, 6, 0, 2, 0, 0, 9, 0}, Bytes(configuration.begin(), configuration.begin() + 9));
        if (full) control(1, {0x80, 6, 0, 2, 0, 0, configuration[2], configuration[3]}, configuration);
    }
    void configure(bool stall_lun = false, uint8_t lun = 0) {
        control(1, {0, 9, 2, 0, 0, 0, 0, 0});
        control(1, {0xA1, 0xFE, 0, 0, 0, 0, 1, 0}, {lun}, 64, stall_lun);
        in_pid = out_pid = SLATE_HOST_DATA0;
    }
    void bulk(uint8_t ep, uint8_t requested, const Bytes& bytes,
              slate_host_packet_status status = SLATE_HOST_ACK) {
        auto& pid = (ep & 0x80) != 0 ? in_pid : out_pid;
        expect(1, ep, bulk_packet, pid, requested, bytes, status);
        if (status == SLATE_HOST_ACK) pid = pid == SLATE_HOST_DATA0 ? SLATE_HOST_DATA1 : SLATE_HOST_DATA0;
    }
    void cbw(const Bytes& cdb, uint16_t bytes, slate_host_packet_status result = SLATE_HOST_ACK) {
        ++tag;
        Bytes wrapper{0x55, 0x53, 0x42, 0x43, uint8_t(tag), uint8_t(tag >> 8), 0, 0, uint8_t(bytes),
                      uint8_t(bytes >> 8), 0, 0, uint8_t(bytes && cdb[0] != 0x2a ? 0x80 : 0), 0, uint8_t(cdb.size())};
        wrapper.insert(wrapper.end(), cdb.begin(), cdb.end());
        wrapper.resize(31);
        for (size_t i = 0; i < wrapper.size(); i += bulk_packet) {
            const auto end = std::min(i + bulk_packet, wrapper.size());
            bulk(bulk_out, static_cast<uint8_t>(end - i), Bytes(wrapper.begin() + i, wrapper.begin() + end), result);
            if (result != SLATE_HOST_ACK) break;
        }
    }
    void data(uint16_t requested, const Bytes& bytes) {
        for (size_t offset = 0; offset < requested; offset += bulk_packet) {
            const auto length = std::min<size_t>(requested - offset, bulk_packet);
            const auto actual = std::min<size_t>(bytes.size() - offset, length);
            bulk(bulk_in, static_cast<uint8_t>(length), Bytes(bytes.begin() + offset, bytes.begin() + offset + actual));
            if (actual != length) break;
        }
    }
    static void advance(slate_host_pid& pid, size_t packets) {
        if (packets & 1U) pid = pid == SLATE_HOST_DATA0 ? SLATE_HOST_DATA1 : SLATE_HOST_DATA0;
    }
    // One streamed data-phase transfer; a halted transfer acknowledges `acknowledged` bytes.
    void transfer(uint8_t ep, uint16_t requested, const Bytes& bytes,
                  slate_host_packet_status status = SLATE_HOST_ACK, uint16_t acknowledged = 0) {
        const bool input = (ep & 0x80) != 0;
        auto& pid = input ? in_pid : out_pid;
        expect(1, ep, bulk_packet, pid, requested, bytes, status);
        wire.back().acknowledged = acknowledged;
        const size_t actual = input ? bytes.size() : status == SLATE_HOST_ACK ? requested : acknowledged;
        advance(pid, actual / bulk_packet +
                     (status == SLATE_HOST_ACK && (actual < requested || actual % bulk_packet != 0)));
    }
    void csw(uint8_t status = 0, uint16_t residue = 0, uint8_t tag_adjustment = 0) {
        data(13, {0x55, 0x53, 0x42, 0x53, uint8_t(tag + tag_adjustment), uint8_t(tag >> 8), 0, 0,
                  uint8_t(residue), uint8_t(residue >> 8), 0, 0, status});
    }
    void inquiry() {
        cbw({0x12, 0, 0, 0, 36, 0}, 36);
        Bytes bytes(36);
        bytes[1] = 0x80;
        bytes[4] = 31;
        data(36, bytes);
        csw();
    }
    void tur(uint8_t status = 0) {
        cbw({0x00, 0, 0, 0, 0, 0}, 0);
        csw(status);
    }
    void sense(uint8_t key, uint8_t asc, uint8_t ascq) {
        cbw({0x03, 0, 0, 0, 18, 0}, 18);
        data(18, {0x72, key, asc, ascq, 0, 0, 0, 0});
        csw(0, 10);
    }
    void capacity(uint8_t sector_size_high = 2) {
        cbw({0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 8);
        data(8, {0, 0, 0x12, 0x34, 0, 0, sector_size_high, 0});
        csw();
    }
    void ready() {
        before_configuration();
        configure();
        inquiry();
        tur();
        capacity();
    }
    void clear_in() {
        control(1, {2, 1, 0, 0, bulk_in, 0, 0, 0});
        in_pid = SLATE_HOST_DATA0;
    }
    void clear_out() {
        control(1, {2, 1, 0, 0, bulk_out, 0, 0, 0});
        out_pid = SLATE_HOST_DATA0;
    }
    void recover() {
        control(1, {0x21, 0xFF, 0, 0, 0, 0, 0, 0});
        clear_in();
        control(1, {2, 1, 0, 0, bulk_out, 0, 0, 0});
        control(1, {0xA1, 0xFE, 0, 0, 0, 0, 1, 0}, {0});
        in_pid = out_pid = SLATE_HOST_DATA0;
        inquiry();
        tur();
        capacity();
    }
    void read_cdb() { cbw({0x28, 0, 0, 0, 0x01, 0x23, 0, 0, 1, 0}, 512); }
    void write_cdb() { cbw({0x2a, 0, 0, 0, 0x01, 0x23, 0, 0, 1, 0}, 512); }
};
Fixture* bench;
}

extern "C" {
struct slate_host_port slate_host_port_step(uint32_t) { return bench->port; }
bool slate_host_link_current(uint32_t link) { return bench->port.attached && bench->port.link == link; }
void slate_host_port_reset(bool asserted) {
    assert((bench->port.attached || !asserted) && bench->outstanding == 0);
    if (asserted) ++bench->resets;
    bench->port.full_speed_enabled = !asserted;
}
bool slate_host_submit(const struct slate_host_packet* packet, const uint8_t* out, uint8_t* in) {
    auto& fixture = *bench;
    if (fixture.wire.empty()) {
        // Deliberate silence during the timeout fixture.
        assert(fixture.hold);
        return false;
    }
    const auto& expected = fixture.wire.front();
    assert(fixture.port.attached && fixture.port.full_speed_enabled && fixture.outstanding == 0 && !fixture.retiring);
    assert(packet->address == expected.address && packet->endpoint == expected.endpoint &&
           packet->pid == expected.pid && packet->max_packet == expected.packet_size &&
           packet->length == expected.requested);
    if ((packet->endpoint & 0x80) == 0 && !expected.bytes.empty())
        assert(Bytes(out, out + packet->length) == expected.bytes);
    if ((packet->endpoint & 0x80) != 0) assert(in);
    fixture.destination = in;
    fixture.outstanding = packet->identity;
    if (packet->pid == SLATE_HOST_SETUP) ++fixture.setups;
    return true;
}
bool slate_host_reap(struct slate_host_completion* result) {
    auto& fixture = *bench;
    if (fixture.hold || fixture.outstanding == 0) return false;
    if (fixture.stale) {
        fixture.stale = false;
        *result = {fixture.outstanding - 1, SLATE_HOST_ERROR, 0};
        return true;
    }
    const auto& expected = fixture.wire.front();
    uint16_t actual = expected.result == SLATE_HOST_ACK ? expected.requested : expected.acknowledged;
    if ((expected.endpoint & 0x80) != 0) {
        const size_t packets = std::max<size_t>(1, (expected.requested + expected.packet_size - 1) / expected.packet_size);
        assert(expected.bytes.size() <= packets * expected.packet_size);
        std::copy(expected.bytes.begin(), expected.bytes.end(), fixture.destination);
        actual = static_cast<uint16_t>(expected.bytes.size());
    }
    *result = {fixture.outstanding, expected.result, actual};
    fixture.outstanding = 0;
    fixture.wire.pop_front();
    return true;
}
void slate_host_cancel(uint32_t) {
    if (bench->outstanding == 0) return;
    ++bench->cancels;
    bench->wire.pop_front();
    bench->outstanding = 0;
    bench->retiring = true;
}
bool slate_host_quiescent() { return !bench->retiring && bench->outstanding == 0; }
}

namespace {
SLATE_TEST(sector_and_detach) {
    Fixture f;
    bench = &f;
    SectorRequest ticket{};
    f.tick();
    assert(f.device.read(0, 0, f.now, ticket) == SectorStatus::absent && f.resets == 0);
    f.bulk_packet = 8;
    f.ready();
    f.attach();
    f.drain();
    const auto mounted = f.device.status();
    assert(mounted.state == MediaState::ready && mounted.vendor == 0x1234 && mounted.product == 0x5678 &&
           mounted.last_lba == 0x1234 && mounted.epoch == 1 && mounted.enumeration_us > 100000);
    assert(f.device.read(mounted.epoch, mounted.last_lba + 1, f.now, ticket) == SectorStatus::range);
    assert(f.device.read(0, 0, f.now, ticket) == SectorStatus::stale);
    Bytes bytes(512);
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(i ^ 0xA5);
    f.read_cdb();
    f.transfer(f.bulk_in, 512, bytes);
    f.csw();
    assert(f.device.read(mounted.epoch, 0x123, f.now, ticket) == SectorStatus::pending);
    SectorRequest second{};
    assert(f.device.read(mounted.epoch, 1, f.now, second) == SectorStatus::busy);
    f.stale = true;
    assert(f.device.take({ticket.epoch, ticket.identity + 1}).status == SectorStatus::stale);
    f.drain();
    const auto read = f.device.take(ticket);
    assert(read.status == SectorStatus::ok && read.elapsed_us > 0);
    assert(Bytes(read.bytes, read.bytes + 512) == bytes);
    assert(f.device.take(ticket).status == SectorStatus::stale);

    f.read_cdb();
    assert(f.device.read(mounted.epoch, 0x123, f.now, ticket) == SectorStatus::pending);
    while (f.wire.size() > 1) f.tick();
    f.hold = true;
    f.tick();
    assert(f.outstanding != 0);
    f.attach(false);
    assert(f.device.take(ticket).status == SectorStatus::removed && f.cancels == 1 && f.retiring);
    f.attach();
    f.tick(200000);
    assert(f.resets == 1);
    f.hold = false;
    f.retiring = false;
    f.ready();
    f.drain();
    assert(f.resets == 2 && f.device.status().epoch == mounted.epoch + 1);
    assert(f.device.read(mounted.epoch, 1, f.now, second) == SectorStatus::stale);
}
SLATE_TEST(not_ready_and_stalls) {
    Fixture f;
    bench = &f;
    f.before_configuration();
    f.configure(true);
    f.inquiry();
    f.tur(1);
    f.sense(2, 4, 1);
    f.tur();
    f.capacity();
    f.attach();
    f.drain();
    const auto epoch = f.device.status().epoch;
    const Bytes bytes(512, 0xA5);
    f.read_cdb();
    f.transfer(f.bulk_in, 512, {}, SLATE_HOST_STALL);
    f.clear_in();
    f.csw(1, 512);
    f.sense(0x0B, 0, 0);
    f.read_cdb();
    f.transfer(f.bulk_in, 512, Bytes(bytes.begin(), bytes.begin() + 128), SLATE_HOST_NAK);
    f.transfer(f.bulk_in, 384, Bytes(bytes.begin() + 128, bytes.end()));
    f.bulk(f.bulk_in, 13, {}, SLATE_HOST_STALL);
    f.clear_in();
    f.csw();
    SectorRequest ticket{};
    assert(f.device.read(epoch, 0x123, f.now, ticket) == SectorStatus::pending);
    f.drain();
    assert(f.device.take(ticket).status == SectorStatus::ok && f.device.status().epoch == epoch && f.resets == 1);
}
SLATE_TEST(bad_responses_and_recovery) {
    for (int fault = 0; fault < 5; ++fault) {
        Fixture f;
        bench = &f;
        f.ready();
        f.attach();
        f.drain();
        auto epoch = f.device.status().epoch;
        f.read_cdb();
        if (fault == 4) {
            f.transfer(f.bulk_in, 512, Bytes(65, 1), SLATE_HOST_ERROR);
            f.wire.back().bytes.clear();
        } else {
            const uint16_t bytes = fault == 2 ? 511 : 512;
            f.transfer(f.bulk_in, 512, Bytes(bytes, 1));
            f.csw(fault == 3 ? 2 : 0, fault == 1 || fault == 2 ? 1 : 0, fault == 0 ? 1 : 0);
        }
        f.recover();
        SectorRequest ticket{};
        assert(f.device.read(epoch, 0x123, f.now, ticket) == SectorStatus::pending);
        f.drain();
        assert(f.device.take(ticket).status == SectorStatus::transport);
        assert(f.device.status().state == MediaState::ready && f.device.status().epoch == epoch + 1);
        f.cbw({0x28, 0, 0, 0, 1, 0x23, 0, 0, 1, 0}, 512, SLATE_HOST_STALL);
        assert(f.device.read(epoch + 1, 0x123, f.now, ticket) == SectorStatus::pending);
        f.drain();
        assert(f.device.take(ticket).status == SectorStatus::transport &&
               f.device.status().state == MediaState::rejected && f.resets == 1);
    }
}
SLATE_TEST(timeout_across_clock_wrap) {
    Fixture f;
    bench = &f;
    f.now = UINT32_MAX - 500000;
    f.ready();
    f.attach();
    f.drain();
    const auto start = f.now;
    const auto epoch = f.device.status().epoch;
    f.read_cdb();
    SectorRequest ticket{};
    assert(f.device.read(epoch, 0x123, f.now, ticket) == SectorStatus::pending);
    f.hold = true;
    f.tick();
    f.tick(998999);
    assert(f.now < start && f.device.take(ticket).status == SectorStatus::pending);
    f.tick(1);
    const auto result = f.device.take(ticket);
    assert(result.status == SectorStatus::timeout && result.elapsed_us == 1000000 && f.cancels == 1);
    f.tick(3000);
    assert(f.device.status().epoch == epoch);
    f.retiring = false;
    f.hold = false;
    f.recover();
    f.drain();
    assert(f.device.status().epoch == epoch + 1 && f.device.status().state == MediaState::ready);
}
SLATE_TEST(sector_write) {
    Fixture f;
    bench = &f;
    f.ready();
    f.attach();
    f.drain();
    const auto epoch = f.device.status().epoch;
    Bytes sector(msc_sector_bytes);
    for (size_t i = 0; i < sector.size(); ++i) sector[i] = uint8_t(i ^ (i >> 8));
    f.write_cdb();
    f.transfer(f.bulk_out, msc_sector_bytes, sector);
    f.csw();
    SectorRequest request{};
    assert(f.device.write(epoch, 0x123, sector.data(), f.now, request) == SectorStatus::pending);
    std::fill(sector.begin(), sector.end(), 0);
    SectorRequest busy{};
    assert(f.device.read(epoch, 0, f.now, busy) == SectorStatus::busy);
    f.drain();
    const auto written = f.device.take(request);
    assert(written.status == SectorStatus::ok && !written.bytes);
    f.write_cdb();
    f.transfer(f.bulk_out, msc_sector_bytes, {}, SLATE_HOST_STALL);
    f.clear_out();
    f.csw(1, msc_sector_bytes);
    f.sense(7, 0x27, 0);
    assert(f.device.write(epoch, 0x123, sector.data(), f.now, request) == SectorStatus::pending);
    f.drain();
    assert(f.device.take(request).status == SectorStatus::read_only);
    assert(f.device.status().epoch == epoch);
}
SLATE_TEST(grouped_write) {
    Fixture f;
    bench = &f;
    f.ready();
    f.attach();
    f.drain();
    const auto epoch = f.device.status().epoch;
    Bytes data(msc_group_blocks_max * msc_sector_bytes);
    for (size_t i = 0; i < data.size(); ++i) data[i] = uint8_t(i ^ (i >> 8));
    SectorRequest request{};
    assert(f.device.write(epoch, 0x1234, data.data(), f.now, request, 2) == SectorStatus::range);
    assert(f.device.write(epoch, 0x123, data.data(), f.now, request, msc_group_blocks_max + 1) == SectorStatus::range);
    f.cbw({0x2a, 0, 0, 0, 0x01, 0x23, 0, 0, msc_group_blocks_max, 0}, data.size());
    // A NAK after one acknowledged packet resumes from the acknowledged prefix.
    f.transfer(f.bulk_out, uint16_t(data.size()), data, SLATE_HOST_NAK, f.bulk_packet);
    f.transfer(f.bulk_out, uint16_t(data.size() - f.bulk_packet), Bytes(data.begin() + f.bulk_packet, data.end()));
    f.csw();
    assert(f.device.write(epoch, 0x123, data.data(), f.now, request, msc_group_blocks_max) == SectorStatus::pending);
    f.drain();
    assert(f.device.take(request).status == SectorStatus::ok);
}
SLATE_TEST(short_write_is_not_replayed) {
    Fixture f;
    bench = &f;
    f.ready();
    f.attach();
    f.drain();
    const auto epoch = f.device.status().epoch;
    Bytes sector(msc_sector_bytes);
    f.write_cdb();
    f.transfer(f.bulk_out, msc_sector_bytes, {}, SLATE_HOST_STALL);
    f.clear_out();
    f.csw(0, msc_sector_bytes);
    f.recover();
    SectorRequest request{};
    assert(f.device.write(epoch, 0x123, sector.data(), f.now, request) == SectorStatus::pending);
    f.drain();
    assert(f.device.take(request).status == SectorStatus::transport && f.device.status().epoch == epoch + 1);
}
SLATE_TEST(bad_descriptors_and_geometry) {
    for (int fault = 0; fault < 6; ++fault) {
        Fixture f;
        bench = &f;
        Bytes configuration{9, 2, 32, 0, 1, 2, 0, 0x80, 50, 9, 4, 0, 0, 2, 8, 6, 0x50, 0,
                            7, 5, 2, 2, 64, 0, 0, 7, 5, 0x84, 2, 64, 0, 0};
        if (fault == 0) configuration[25] = 0;
        if (fault == 1) configuration[27] = 2;
        if (fault == 2) configuration[30] = 1;
        if (fault == 3) configuration[3] = 2;
        auto script = [&] {
            f.before_configuration(configuration, fault != 3);
            if (fault >= 4) f.configure(false, fault == 4 ? 1 : 0);
            if (fault == 5) {
                f.inquiry();
                f.tur();
                f.capacity(16);
                f.control(1, {0x21, 0xFF, 0, 0, 0, 0, 0, 0});
                f.clear_in();
                f.control(1, {2, 1, 0, 0, f.bulk_out, 0, 0, 0});
                f.out_pid = SLATE_HOST_DATA0;
                f.control(1, {0xA1, 0xFE, 0, 0, 0, 0, 1, 0}, {0});
                f.inquiry();
                f.tur();
                f.capacity(16);
            }
        };
        script();
        f.attach();
        if (fault < 4) script();
        if (fault == 4) {
            // A successful class reset cannot turn a multi-LUN key into a supported device.
            f.control(1, {0x21, 0xFF, 0, 0, 0, 0, 0, 0});
            f.clear_in();
            f.control(1, {2, 1, 0, 0, f.bulk_out, 0, 0, 0});
            f.control(1, {0xA1, 0xFE, 0, 0, 0, 0, 1, 0}, {1});
        }
        f.drain();
        for (int descriptor = 0; descriptor < 4; ++descriptor) f.tick();
        assert(f.device.status().state == MediaState::rejected);
    }
}
SLATE_TEST(group_read_streams_into_destination) {
    Fixture f;
    bench = &f;
    f.ready();
    f.attach();
    f.drain();
    const auto epoch = f.device.status().epoch;
    constexpr uint16_t blocks = 3, bytes = blocks * msc_sector_bytes;
    Bytes data(bytes);
    for (size_t i = 0; i < data.size(); ++i) data[i] = uint8_t(i * 7 + (i >> 9));
    Bytes destination(bytes);
    SectorRequest ticket{};
    assert(f.device.read_group(epoch, 0x123, nullptr, blocks, f.now, ticket) == SectorStatus::range);
    assert(f.device.read_group(epoch, 0x123, destination.data(), msc_group_blocks_max + 1, f.now, ticket) ==
           SectorStatus::range);
    assert(f.device.read_group(epoch, 0x1233, destination.data(), blocks, f.now, ticket) == SectorStatus::range);
    f.cbw({0x28, 0, 0, 0, 0x01, 0x23, 0, 0, blocks, 0}, bytes);
    const uint16_t first = msc_sector_bytes + 2 * 64;
    f.transfer(f.bulk_in, bytes, Bytes(data.begin(), data.begin() + first), SLATE_HOST_NAK);
    f.transfer(f.bulk_in, bytes - first, Bytes(data.begin() + first, data.end()));
    f.csw();
    assert(f.device.read_group(epoch, 0x123, destination.data(), blocks, f.now, ticket) == SectorStatus::pending);
    assert(f.device.streamed_blocks(ticket) == 0);
    while (f.wire.size() > 2) f.tick();
    assert(f.device.streamed_blocks(ticket) == 1 &&
           Bytes(destination.begin(), destination.begin() + msc_sector_bytes) ==
           Bytes(data.begin(), data.begin() + msc_sector_bytes));
    f.drain();
    const auto result = f.device.take(ticket);
    assert(result.status == SectorStatus::ok && result.bytes == destination.data() && destination == data);
    assert(f.device.streamed_blocks(ticket) == 0 && f.device.status().epoch == epoch);
}
}
