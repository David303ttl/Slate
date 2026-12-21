/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "midi_transmit.h"
#include "preset_bindings.h"
#include "usb_device.h"
#include <array>
#include <cassert>
#include <vector>

using Packet = std::array<uint8_t, SLATE_MIDI_USB_PACKET_BYTES>;
static std::vector<Packet> usb_packets;
static std::vector<uint8_t> din_bytes;
static uint32_t usb_epoch = 1;
static bool usb_ready = true;
static bool usb_writable = true;

extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" int slate_platform_din_tx_byte(uint8_t byte) { din_bytes.push_back(byte); return 1; }
extern "C" int slate_platform_usb_midi_tx_epoch(uint32_t* epoch) { *epoch = usb_epoch; return usb_ready; }
extern "C" int slate_platform_usb_midi_write(const uint8_t* packets, uint32_t size, uint32_t epoch) {
    assert(size > 0 && size <= SLATE_USB_BULK_MAX_PACKET_BYTES && size % SLATE_MIDI_USB_PACKET_BYTES == 0);
    if (epoch != usb_epoch || !usb_ready) return -1;
    if (!usb_writable) return 0;
    for (uint32_t offset = 0; offset < size; offset += SLATE_MIDI_USB_PACKET_BYTES)
        usb_packets.push_back({packets[offset], packets[offset + 1], packets[offset + 2], packets[offset + 3]});
    return 1;
}

namespace {
using Group = slate::preset::MidiGroup;
constexpr uint16_t editor_group = slate::midi_group_bit(Group::editor);
constexpr uint16_t notes_group = slate::midi_group_bit(Group::notes);
constexpr uint8_t din_thru_source = SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE_DIN;

struct Rig {
    slate::MidiService midi{};
    slate::MidiTransmit tx{};
    uint32_t now{1000};
    uint32_t note_sequence{};

    Rig() {
        usb_packets.clear();
        din_bytes.clear();
        usb_epoch = 1;
        usb_ready = true;
        usb_writable = true;
        slate_midi_capture_init();
        slate::initialize_midi(midi);
        const slate::MidiOutputConfig usb{slate::preset::midi_group_all, din_thru_source, true, false};
        tx.configure(SLATE_MIDI_USB, usb, now);
        tx.configure(SLATE_MIDI_DIN, {slate::preset::midi_group_all, SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_OFF, true, false}, now);
        now += 1000;
    }
    uint32_t generation(slate_midi_port port) const {
        slate_midi_capture_diagnostics status{};
        slate_midi_capture_status(port, &status);
        return status.generation;
    }
    void service(uint32_t steps = 1) {
        for (uint32_t step = 0; step < steps; ++step) { now += 10; tx.service(midi, now); }
    }
    void note(uint8_t key) {
        const slate_midi_event event{generation(SLATE_MIDI_DIN), now, ++note_sequence,
            static_cast<uint16_t>(key | (100u << SLATE_MIDI_DATA_BITS)), SLATE_MIDI_DIN, 0, SLATE_MIDI_NOTE_ON,
            SLATE_MIDI_EVENT_PRIORITY_MUSICAL, 0};
        tx.accept(event, SLATE_MIDI_NOTE_ON, 3, notes_group, true, now);
    }
    bool reply(uint8_t cable, uint16_t group, uint32_t data_bytes, uint8_t first = 0x20) {
        std::vector<uint8_t> frame{SLATE_MIDI_SYSEX_START};
        for (uint32_t index = 0; index < data_bytes; ++index) frame.push_back(static_cast<uint8_t>((first + index) & SLATE_MIDI_DATA_MASK));
        frame.push_back(SLATE_MIDI_SYSEX_END);
        return tx.submit(SLATE_MIDI_USB, cable, generation(SLATE_MIDI_USB), group, now, frame.data(),
                         static_cast<uint16_t>(frame.size()));
    }
};

std::vector<uint8_t> frame_bytes(uint8_t cable) {
    std::vector<uint8_t> bytes;
    for (const auto& packet : usb_packets) {
        if ((packet[0] >> SLATE_MIDI_USB_CABLE_SHIFT) != cable) continue;
        const uint8_t cin = packet[0] & 0x0F;
        if (cin < SLATE_MIDI_USB_SYSEX_CONTINUE || cin > SLATE_MIDI_USB_SYSEX_END_THREE) continue;
        const uint8_t count = cin == SLATE_MIDI_USB_SYSEX_CONTINUE ? 3 : cin - SLATE_MIDI_USB_SYSEX_CONTINUE;
        for (uint8_t index = 0; index < count; ++index) bytes.push_back(packet[1 + index]);
    }
    return bytes;
}

std::vector<uint8_t> sysex_headers(uint8_t cable) {
    std::vector<uint8_t> headers;
    for (const auto& packet : usb_packets) {
        const uint8_t cin = packet[0] & 0x0F;
        if ((packet[0] >> SLATE_MIDI_USB_CABLE_SHIFT) == cable && cin >= SLATE_MIDI_USB_SYSEX_CONTINUE &&
            cin <= SLATE_MIDI_USB_SYSEX_END_THREE) headers.push_back(packet[0]);
    }
    return headers;
}

std::vector<uint8_t> expected_frame(uint32_t data_bytes, uint8_t first = 0x20) {
    std::vector<uint8_t> frame{SLATE_MIDI_SYSEX_START};
    for (uint32_t index = 0; index < data_bytes; ++index) frame.push_back(static_cast<uint8_t>((first + index) & SLATE_MIDI_DATA_MASK));
    frame.push_back(SLATE_MIDI_SYSEX_END);
    return frame;
}

std::vector<size_t> note_positions() {
    std::vector<size_t> positions;
    for (size_t index = 0; index < usb_packets.size(); ++index)
        if (usb_packets[index][0] == (SLATE_MIDI_NOTE_ON >> 4)) positions.push_back(index);
    return positions;
}

void settle(Rig& rig) { rig.service(64); }

SLATE_TEST(replies_carry_their_cable_number) {
    for (uint8_t cable : {SLATE_MIDI_USB_CABLE_MUSICAL, SLATE_MIDI_USB_CABLE_EDITOR}) {
        for (uint32_t data_bytes : {0u, 1u, 2u, 3u, 4u, 100u, 189u}) {
            Rig rig;
            assert(rig.reply(cable, editor_group, data_bytes));
            settle(rig);
            assert(!rig.tx.replying());
            assert(frame_bytes(cable) == expected_frame(data_bytes));
            assert(frame_bytes(cable ^ 1u).empty());
            const auto headers = sysex_headers(cable);
            assert(!headers.empty() && headers.size() == usb_packets.size());
            for (size_t index = 0; index + 1 < headers.size(); ++index)
                assert(headers[index] == ((cable << SLATE_MIDI_USB_CABLE_SHIFT) | SLATE_MIDI_USB_SYSEX_CONTINUE));
            const uint8_t last_cin = headers.back() & 0x0F;
            assert(last_cin >= SLATE_MIDI_USB_SYSEX_END_ONE && last_cin <= SLATE_MIDI_USB_SYSEX_END_THREE);
        }
    }
}

SLATE_TEST(submissions_validate_cable_and_port) {
    Rig rig;
    const uint8_t wire[] = {SLATE_MIDI_SYSEX_START, 0x7D, SLATE_MIDI_SYSEX_END};
    const uint32_t generation = rig.generation(SLATE_MIDI_USB);
    assert(!rig.tx.submit(SLATE_MIDI_USB, 2, generation, editor_group, rig.now, wire, sizeof(wire)));
    assert(!rig.tx.submit(SLATE_MIDI_DIN, SLATE_MIDI_USB_CABLE_EDITOR, rig.generation(SLATE_MIDI_DIN), editor_group,
                          rig.now, wire, sizeof(wire)));
    assert(!rig.tx.replying());
    assert(rig.tx.submit(SLATE_MIDI_DIN, SLATE_MIDI_USB_CABLE_MUSICAL, rig.generation(SLATE_MIDI_DIN), editor_group,
                         rig.now, wire, sizeof(wire)));
    assert(!rig.tx.submit(SLATE_MIDI_USB, SLATE_MIDI_USB_CABLE_EDITOR, generation, editor_group, rig.now, wire, sizeof(wire)));
    settle(rig);
    assert((din_bytes == std::vector<uint8_t>{SLATE_MIDI_SYSEX_START, 0x7D, SLATE_MIDI_SYSEX_END}));
    assert(usb_packets.empty() && !rig.tx.replying());
}

SLATE_TEST(cable_one_interleaves_with_musical_traffic) {
    Rig rig;
    constexpr uint32_t data_bytes = 150;
    assert(rig.reply(SLATE_MIDI_USB_CABLE_EDITOR, editor_group, data_bytes));
    rig.service();
    const size_t first_chunk = usb_packets.size();
    assert(first_chunk > 0 && rig.tx.replying());
    for (uint8_t key = 60; key < 63; ++key) {
        rig.note(key);
        rig.service(3);
    }
    settle(rig);
    assert(!rig.tx.replying() && rig.tx.metrics(SLATE_MIDI_USB).aborted == 0);
    assert(frame_bytes(SLATE_MIDI_USB_CABLE_EDITOR) == expected_frame(data_bytes));
    const auto notes = note_positions();
    assert(notes.size() == 3);
    for (uint8_t index = 0; index < 3; ++index) {
        assert(usb_packets[notes[index]][1] == SLATE_MIDI_NOTE_ON && usb_packets[notes[index]][2] == 60 + index);
        assert(notes[index] > first_chunk - 1);
    }
    assert(notes.front() == first_chunk);
    assert((usb_packets[notes.front() + 1][0] >> SLATE_MIDI_USB_CABLE_SHIFT) == SLATE_MIDI_USB_CABLE_EDITOR);
    assert(rig.tx.metrics(SLATE_MIDI_USB).max_arm_us <= 100);
}

SLATE_TEST(cable_zero_frames_stay_contiguous) {
    Rig rig;
    constexpr uint32_t data_bytes = 150;
    assert(rig.reply(SLATE_MIDI_USB_CABLE_MUSICAL, editor_group, data_bytes));
    rig.service();
    assert(rig.tx.replying());
    rig.note(60);
    settle(rig);
    assert(frame_bytes(SLATE_MIDI_USB_CABLE_MUSICAL) == expected_frame(data_bytes));
    const auto notes = note_positions();
    assert(notes.size() == 1 && notes.front() == usb_packets.size() - 1);
    assert(rig.tx.metrics(SLATE_MIDI_USB).aborted == 0);
}

SLATE_TEST(busy_endpoint_retries_without_loss) {
    Rig rig;
    assert(rig.reply(SLATE_MIDI_USB_CABLE_EDITOR, editor_group, 189));
    rig.service();
    rig.note(60);
    usb_writable = false;
    rig.service(10);
    assert(rig.tx.replying() && note_positions().empty());
    usb_writable = true;
    rig.service();
    assert(note_positions().size() == 1);
    settle(rig);
    assert(frame_bytes(SLATE_MIDI_USB_CABLE_EDITOR) == expected_frame(189) && rig.tx.metrics(SLATE_MIDI_USB).aborted == 0);
}

SLATE_TEST(revoked_groups_terminate_only_their_cable) {
    for (uint8_t cable : {SLATE_MIDI_USB_CABLE_MUSICAL, SLATE_MIDI_USB_CABLE_EDITOR}) {
        // Causes: TX group off, RX group off, USB RX master off, capture generation change, TX master off.
        for (unsigned cause = 0; cause < 5; ++cause) {
            Rig rig;
            assert(rig.reply(cable, editor_group, 150));
            rig.service();
            assert(rig.tx.replying());
            const auto before = usb_packets.size();
            if (cause == 0) rig.tx.configure(SLATE_MIDI_USB, {static_cast<uint16_t>(slate::preset::midi_group_all & ~editor_group),
                                                              din_thru_source, true, false}, rig.now);
            if (cause == 1) (void)rig.midi.set_rx_groups(SLATE_MIDI_USB,
                static_cast<uint16_t>(rig.midi.rx_groups(SLATE_MIDI_USB) & ~editor_group), rig.now);
            if (cause == 2) assert(slate_midi_capture_set_rx_enabled(SLATE_MIDI_USB, 0));
            if (cause == 3) slate_midi_capture_reset(SLATE_MIDI_USB);
            if (cause == 4) rig.tx.configure(SLATE_MIDI_USB, {slate::preset::midi_group_all, din_thru_source, false, false}, rig.now);
            settle(rig);
            assert(!rig.tx.replying());
            assert(rig.tx.metrics(SLATE_MIDI_USB).aborted == 1);
            const auto headers = sysex_headers(cable);
            assert(headers.size() == usb_packets.size() && sysex_headers(cable ^ 1u).empty());
            assert(usb_packets.size() == before + 1);
            const auto& terminator = usb_packets.back();
            assert(terminator[0] == ((cable << SLATE_MIDI_USB_CABLE_SHIFT) | SLATE_MIDI_USB_SYSEX_END_ONE) &&
                   terminator[1] == SLATE_MIDI_SYSEX_END);
        }
    }
}

SLATE_TEST(usb_disconnect_discards_in_flight_reply) {
    Rig rig;
    assert(rig.reply(SLATE_MIDI_USB_CABLE_EDITOR, editor_group, 150));
    rig.service();
    assert(rig.tx.replying());
    usb_ready = false;
    ++usb_epoch;
    rig.service(2);
    assert(!rig.tx.replying());
}
}

SLATE_TEST(generated_messages_leave_at_their_due_time) {
    Rig rig;
    rig.tx.configure(SLATE_MIDI_DIN, {slate::preset::midi_group_all, SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_OFF,
                                      true, true}, rig.now);
    din_bytes.clear();
    const uint32_t due = rig.now + 500;
    rig.tx.accept_generated({due, notes_group, {SLATE_MIDI_NOTE_ON | 2, 60, 100}, 3});
    rig.service(40);
    assert(din_bytes.empty());
    rig.service(20);
    assert((din_bytes == std::vector<uint8_t>{SLATE_MIDI_NOTE_ON | 2, 60, 100}));
    assert(rig.tx.metrics(SLATE_MIDI_DIN).max_generated_late_us < 20);
    assert(rig.tx.metrics(SLATE_MIDI_DIN).generated_late == 0);
    rig.tx.accept_generated({rig.now - 5000, notes_group, {SLATE_MIDI_NOTE_OFF | 2, 60, 0}, 3});
    rig.service(10);
    assert(rig.tx.metrics(SLATE_MIDI_DIN).generated_late == 1);
    din_bytes.clear();
    rig.tx.accept_generated({rig.now, notes_group, {SLATE_MIDI_NOTE_ON | 2, 60, 100}, 3});
    rig.service(10);
    din_bytes.clear();
    rig.tx.retire_generated();
    rig.service(10);
    assert((din_bytes == std::vector<uint8_t>{SLATE_MIDI_CONTROL | 2, SLATE_MIDI_CC_ALL_SOUND_OFF, 0}));
}

SLATE_TEST(generated_output_respects_switch_and_groups) {
    Rig rig;
    const auto clock_group = slate::midi_group_bit(Group::clock);
    rig.tx.configure(SLATE_MIDI_DIN, {static_cast<uint16_t>(slate::preset::midi_group_all & ~clock_group),
                                      SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_OFF, true, true}, rig.now);
    din_bytes.clear();
    usb_packets.clear();
    rig.tx.accept_generated({rig.now, clock_group, {SLATE_MIDI_CLOCK}, 1});
    rig.tx.accept_generated({rig.now, notes_group, {SLATE_MIDI_NOTE_ON, 61, 90}, 3});
    rig.service(10);
    assert((din_bytes == std::vector<uint8_t>{SLATE_MIDI_NOTE_ON, 61, 90}));
    assert(usb_packets.empty());
}

SLATE_TEST(generated_clock_owns_the_port_clock) {
    Rig rig;
    const auto clock_group = slate::midi_group_bit(Group::clock);
    rig.tx.configure(SLATE_MIDI_USB, {slate::preset::midi_group_all, din_thru_source, true, true}, rig.now);
    rig.now += 600000;
    rig.service();
    usb_packets.clear();
    const slate_midi_event clock{rig.generation(SLATE_MIDI_DIN), rig.now, ++rig.note_sequence, 0, SLATE_MIDI_DIN, 0,
                                 SLATE_MIDI_CLOCK, SLATE_MIDI_EVENT_PRIORITY_REALTIME, 0};
    rig.tx.accept(clock, SLATE_MIDI_CLOCK, 1, clock_group, true, rig.now);
    rig.note(64);
    rig.tx.accept_generated({rig.now, clock_group, {SLATE_MIDI_CLOCK}, 1});
    rig.service(10);
    uint32_t clocks = 0, notes = 0;
    for (const auto& packet : usb_packets) {
        clocks += packet[1] == SLATE_MIDI_CLOCK;
        notes += packet[1] == SLATE_MIDI_NOTE_ON;
    }
    assert(clocks == 1 && notes == 1);
}

SLATE_TEST(usb_realtime_waits_for_a_cable_zero_reply) {
    Rig rig;
    const auto clock_group = slate::midi_group_bit(Group::clock);
    rig.tx.configure(SLATE_MIDI_USB, {slate::preset::midi_group_all, din_thru_source, true, true}, rig.now);
    usb_packets.clear();
    assert(rig.reply(SLATE_MIDI_USB_CABLE_MUSICAL, editor_group, 150));
    rig.service();
    assert(rig.tx.replying());
    rig.tx.accept_generated({rig.now, clock_group, {SLATE_MIDI_CLOCK}, 1});
    settle(rig);
    assert(frame_bytes(SLATE_MIDI_USB_CABLE_MUSICAL) == expected_frame(150));
    size_t clock = usb_packets.size();
    for (size_t index = 0; index < usb_packets.size(); ++index)
        if (usb_packets[index][1] == SLATE_MIDI_CLOCK) clock = index;
    assert(clock + 1 == usb_packets.size());
    const slate_midi_event thru{rig.generation(SLATE_MIDI_DIN), rig.now, ++rig.note_sequence, 0, SLATE_MIDI_DIN, 0,
                                SLATE_MIDI_CLOCK, SLATE_MIDI_EVENT_PRIORITY_REALTIME, 0};
    usb_packets.clear();
    rig.tx.configure(SLATE_MIDI_USB, {slate::preset::midi_group_all, din_thru_source, true, false}, rig.now);
    rig.now += 600000;
    rig.service();
    assert(rig.reply(SLATE_MIDI_USB_CABLE_MUSICAL, editor_group, 150));
    rig.service();
    rig.tx.accept(thru, SLATE_MIDI_CLOCK, 1, clock_group, true, rig.now);
    settle(rig);
    assert(frame_bytes(SLATE_MIDI_USB_CABLE_MUSICAL) == expected_frame(150));
    assert(usb_packets.back()[1] == SLATE_MIDI_CLOCK && rig.tx.metrics(SLATE_MIDI_USB).aborted == 0);
}
