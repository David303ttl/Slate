/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "midi_service.h"
#include "midi_test_support.h"
#include "preset_bindings.h"
#include <cassert>
#include <cstddef>
#include <initializer_list>
static uint32_t timestamp;
static uint32_t interrupt_save_calls;
static uint32_t interrupt_restore_calls;
extern "C" uint32_t slate_platform_interrupt_save(void) { ++interrupt_save_calls; return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) { ++interrupt_restore_calls; }
static slate::MidiServiceMetrics metrics(const slate::MidiService& service) { return slate::midi_service_metrics(service); }
static bool recovery(slate::MidiService& service, slate_midi_port port,
                     slate::MidiInputBoundary& boundary, uint32_t& generation) {
    if (!slate::begin_midi_input_boundary(service, boundary)) return false;
    return slate::pending_midi_recovery(service, boundary, port, generation);
}
static void drain_capture(slate::MidiService& service) {
    for (unsigned count = 0; count < 260; ++count) slate::service_midi(service, timestamp);
}
static void din(slate::MidiService& service, std::initializer_list<uint8_t> bytes) {
    for (uint8_t byte : bytes) {
        slate_midi_capture_din(byte, ++timestamp);
        slate::service_midi(service, timestamp);
        slate::service_midi(service, timestamp);
    }
}
static void usb(slate::MidiService& service, std::initializer_list<uint8_t> bytes) {
    uint8_t packet[4]{};
    unsigned index = 0;
    for (uint8_t byte : bytes) packet[index++] = byte;
    slate_midi_capture_usb(packet, 1, ++timestamp);
    slate::service_midi(service, timestamp);
    slate::service_midi(service, timestamp);
}
static void send_note(slate::MidiService& service, slate_midi_port port, uint8_t status, uint8_t key, uint8_t velocity) {
    if (port == SLATE_MIDI_DIN) din(service, {status, key, velocity});
    else usb(service, {static_cast<uint8_t>(status >> 4), status, key, velocity});
}
SLATE_TEST(message_groups_keep_parser_framing) {
    using slate::midi_group_bit;
    using Group = slate::preset::MidiGroup;
    struct Message { Group group; uint8_t cin; uint8_t bytes[3]; uint8_t count; };
    const Message messages[] = {
        {Group::notes, 9, {0x90, 60, 100}, 3},
        {Group::pressure, 10, {0xA0, 60, 100}, 3},
        {Group::pressure, 13, {0xD0, 100}, 2},
        {Group::bend, 14, {0xE0, 0, 100}, 3},
        {Group::sustain, 11, {0xB0, SLATE_MIDI_CC_SUSTAIN, 127}, 3},
        {Group::cc, 11, {0xB0, SLATE_MIDI_CC_EXPRESSION, 100}, 3},
        {Group::parameter_cc, 11, {0xB0, SLATE_MIDI_CC_NRPN_MSB, 100}, 3},
        {Group::program, 11, {0xB0, SLATE_MIDI_CC_BANK_SELECT_MSB, 100}, 3},
        {Group::program, 12, {0xC0, 100}, 2},
        {Group::clock, 15, {0xF8}, 1},
        {Group::transport, 3, {0xF2, 6, 0}, 3},
        {Group::transport, 15, {0xFA}, 1},
        {Group::system, 2, {0xF1, 17}, 2},
        {Group::system, 15, {0xFE}, 1}
    };
    for (auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        slate_midi_capture_init();
        slate::MidiService service{};
        slate::initialize_midi(service);
        const auto send = [&](const Message& message) {
            if (port == SLATE_MIDI_DIN)
                for (unsigned index = 0; index < message.count; ++index) din(service, {message.bytes[index]});
            else usb(service, {message.cin, message.bytes[0], message.bytes[1], message.bytes[2]});
        };
        const auto check = [&](uint16_t mask) {
            service.set_rx_groups(port, mask, timestamp);
            for (const auto& message : messages) {
                send(message);
                slate_midi_event event{};
                assert(slate::test::pop_at_input_boundary(service, event) == ((mask & midi_group_bit(message.group)) != 0));
                assert(!slate::test::pop_at_input_boundary(service, event));
            }
        };
        check(0);
        for (const auto& message : messages) check(midi_group_bit(message.group));
        check(slate::preset::midi_group_all);
    }

    slate_midi_capture_init();
    slate::MidiService service{};
    slate::initialize_midi(service);
    din(service, {0x90, 60, 90, 61});
    service.set_rx_groups(SLATE_MIDI_DIN, midi_group_bit(Group::clock), timestamp);
    din(service, {0xF8});
    service.set_rx_groups(SLATE_MIDI_DIN, slate::preset::midi_group_all, timestamp);
    din(service, {100, 62, 101});
    slate_midi_event event{};
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == SLATE_MIDI_CLOCK);
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == SLATE_MIDI_NOTE_ON &&
           (event.payload & SLATE_MIDI_DATA_MASK) == 62);
    assert(!slate::test::pop_at_input_boundary(service, event));
}
SLATE_TEST(ordinary_overflow) {
    for (slate_midi_port port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        slate_midi_capture_init();
        slate::MidiService service{};
        slate::initialize_midi(service);
        const auto send = [&](uint8_t status, uint8_t key, uint8_t value) {
            if (port == SLATE_MIDI_DIN) din(service, {status, key, value});
            else usb(service, {static_cast<uint8_t>(status >> 4), status, key, value});
        };
        send(0x80, 60, 0);
        for (uint32_t count = 0; count < SLATE_MIDI_EVENTS_PER_PORT; ++count) send(0x90, 60, 100);
        send(0xB0, SLATE_MIDI_CC_MOD_WHEEL, 100);
        send(0x90, 61, 100);
        const auto overflow = metrics(service);
        assert(overflow.ports[port].queue_loss == 2);
        slate::MidiInputBoundary input_boundary{};
        uint32_t generation = 0;
        assert(recovery(service, port, input_boundary, generation) && generation == 2 &&
               overflow.ports[port].protected_loss == 0);
        assert(overflow.ports[port].accepted == SLATE_MIDI_EVENTS_PER_PORT + 1);
        send(0xB0, SLATE_MIDI_CC_SUSTAIN, 0);
        send(0x80, 61, 0);
        if (port == SLATE_MIDI_DIN) usb(service, {9, 0x90, 62, 100});
        else din(service, {0x90, 62, 100});
        slate_midi_event event{};
        assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0x90 && event.payload == (62 | (100 << 7)));
        assert(!slate::test::pop_at_input_boundary(service, event));
        assert(slate::acknowledge_midi_recovery(service, input_boundary,
                                                port, generation));
        send(0x90, 63, 100);
        for (uint32_t step = 0; step < 32; ++step) slate::service_midi(service, 0);
        // Input captured while recovery was pending is delivered in order once it is acknowledged.
        assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0xB0 && event.payload == SLATE_MIDI_CC_SUSTAIN);
        assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0x80 && (event.payload & 0x7F) == 61);
        assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0x90 && event.payload == (63 | (100 << 7)));
        assert(event.generation == generation && event.port == port);
    }
}
static uint32_t sysex_deliveries;
static void accept_sysex(void*, slate_midi_port, uint8_t, uint32_t, const uint8_t*, uint32_t) { ++sysex_deliveries; }
struct MidiControlProbe {
    slate_midi_event event{};
    uint32_t accepted{};
    uint32_t source_resets{};
    slate_midi_port reset_port{};
    uint32_t reset_generation{};
};
static bool accept_control(void* context, const slate_midi_event& event) {
    auto& probe = *static_cast<MidiControlProbe*>(context);
    probe.event = event;
    ++probe.accepted;
    return false;
}
static void reset_control_source(void* context, slate_midi_port port, uint32_t generation) {
    auto& probe = *static_cast<MidiControlProbe*>(context);
    ++probe.source_resets;
    probe.reset_port = port;
    probe.reset_generation = generation;
}
SLATE_TEST(control_consumer_receives_system_reset_and_parser_loss) {
    slate_midi_capture_init();
    slate::MidiService service{};
    slate::initialize_midi(service);
    MidiControlProbe probe{};
    const slate::MidiControlConsumer controls{&probe, accept_control, reset_control_source};
    const auto feed_din = [&](uint8_t byte) {
        slate_midi_capture_din(byte, ++timestamp);
        slate::service_midi(service, timestamp, nullptr, &controls);
        slate::service_midi(service, timestamp, nullptr, &controls);
    };

    feed_din(SLATE_MIDI_SYSTEM_RESET);
    assert(probe.accepted == 1 && probe.event.kind == SLATE_MIDI_SYSTEM_RESET &&
           probe.event.port == SLATE_MIDI_DIN &&
           probe.event.priority == SLATE_MIDI_EVENT_PRIORITY_PROTECTED);
    slate_midi_event event{};
    assert(slate::test::pop_at_input_boundary(service, event) &&
           event.kind == SLATE_MIDI_SYSTEM_RESET);

    feed_din(SLATE_MIDI_DATA_MASK);
    assert(probe.source_resets == 1 && probe.reset_port == SLATE_MIDI_DIN &&
           probe.reset_generation == 1);

    feed_din(SLATE_MIDI_SYSEX_START);
    for (uint32_t byte = 0; byte < slate::midi_sysex_wire_limit_bytes - 1u; ++byte)
        feed_din(0);
    assert(probe.source_resets == 2 && probe.reset_port == SLATE_MIDI_DIN &&
           probe.reset_generation == 1);
}
SLATE_TEST(usb_packet_boundaries) {
    slate_midi_capture_init();
    slate::MidiService service{};
    slate::initialize_midi(service);
    slate::MidiSysexConsumer consumer{};
    consumer.accept = accept_sysex;
    const auto packet = [&](std::initializer_list<uint8_t> bytes) {
        uint8_t wire[4]{};
        uint32_t index = 0;
        for (uint8_t byte : bytes) wire[index++] = byte;
        slate_midi_capture_usb(wire, 1, ++timestamp);
        slate::service_midi(service, timestamp, &consumer);
        slate::service_midi(service, timestamp, &consumer);
    };
    for (uint8_t cin : {6,7}) {
        packet({4,0xF0,1,2});
        const uint32_t malformed = metrics(service).ports[SLATE_MIDI_USB].malformed;
        if (cin == 6) packet({6,0xF7,0xF7,0});
        else packet({7,0xF7,3,0xF7});
        assert(metrics(service).ports[SLATE_MIDI_USB].malformed == malformed + 1 && sysex_deliveries == 0);
        packet({5,0xF7,0,0});
        assert(sysex_deliveries == 0);
    }
    packet({4,0xF0,1,2}); packet({6,3,0xF7,0});
    assert(sysex_deliveries == 1);
    packet({4,0xF0,1,2}); packet({7,3,4,0xF7});
    assert(sysex_deliveries == 2);
    for (auto invalid : {std::initializer_list<uint8_t>{9,0x90,60,0x80}, {0x29,0x90,60,80}, {2,0xF2,0,0}, {15,0xF9,0,0}}) {
        const uint32_t malformed = metrics(service).ports[SLATE_MIDI_USB].malformed;
        packet(invalid);
        slate_midi_event event{};
        assert(metrics(service).ports[SLATE_MIDI_USB].malformed == malformed + 1 && !slate::test::pop_at_input_boundary(service, event));
    }
    slate::MidiInputBoundary input_boundary{};
    assert(slate::begin_midi_input_boundary(service, input_boundary));
    uint32_t generation = 0;
    assert(!slate::pending_midi_recovery(service, input_boundary,
                                         static_cast<slate_midi_port>(-1), generation));
    assert(!slate::pending_midi_recovery(service, input_boundary,
                                         SLATE_MIDI_USB, generation));
    slate_midi_capture_reset(SLATE_MIDI_USB);
    slate::service_midi(service, timestamp); slate::service_midi(service, timestamp);
    assert(slate::begin_midi_input_boundary(service, input_boundary));
    assert(slate::pending_midi_recovery(service, input_boundary,
                                        SLATE_MIDI_USB, generation) && generation == 2);
    slate_midi_capture_reset(SLATE_MIDI_USB);
    slate::MidiInputBoundary newer_boundary{};
    assert(slate::begin_midi_input_boundary(service, newer_boundary));
    assert(!slate::acknowledge_midi_recovery(service, newer_boundary,
                                             SLATE_MIDI_USB, generation));
    assert(slate::pending_midi_recovery(service, newer_boundary,
                                        SLATE_MIDI_USB, generation) && generation == 3);
    assert(slate::acknowledge_midi_recovery(service, newer_boundary,
                                            SLATE_MIDI_USB, generation));
    assert(!slate::pending_midi_recovery(service, newer_boundary,
                                         SLATE_MIDI_USB, generation));
}
struct EditorFrames {
    struct Frame { slate_midi_port port; uint8_t cable; uint32_t generation; uint8_t bytes[slate::midi_sysex_wire_limit_bytes]; uint32_t size; };
    Frame frames[8]{};
    uint32_t count{};
    uint16_t group_bit{};
};
static void accept_frame(void* context, slate_midi_port port, uint8_t cable, uint32_t generation,
                         const uint8_t* bytes, uint32_t size) {
    auto& sink = *static_cast<EditorFrames*>(context);
    assert(sink.count < 8 && size <= slate::midi_sysex_wire_limit_bytes);
    auto& frame = sink.frames[sink.count++];
    frame.port = port;
    frame.cable = cable;
    frame.generation = generation;
    frame.size = size;
    for (uint32_t index = 0; index < size; ++index) frame.bytes[index] = bytes[index];
}
static uint16_t frame_group_bit(const uint8_t* bytes, uint32_t size) {
    return size > 1 && bytes[1] == 0x7D ? static_cast<uint16_t>(slate::midi_group_bit(slate::preset::MidiGroup::editor)) : 0;
}
static bool frame_is(const EditorFrames::Frame& frame, uint8_t cable, std::initializer_list<uint8_t> bytes) {
    if (frame.port != SLATE_MIDI_USB || frame.cable != cable || frame.size != bytes.size()) return false;
    uint32_t index = 0;
    for (uint8_t byte : bytes) if (frame.bytes[index++] != byte) return false;
    return true;
}
SLATE_TEST(usb_editor_cable_sysex) {
    slate_midi_capture_init();
    slate::MidiService service{};
    slate::initialize_midi(service);
    EditorFrames sink{};
    slate::MidiSysexConsumer consumer{&sink, accept_frame, frame_group_bit};
    const auto packet = [&](std::initializer_list<uint8_t> bytes) {
        uint8_t wire[4]{};
        uint32_t index = 0;
        for (uint8_t byte : bytes) wire[index++] = byte;
        slate_midi_capture_usb(wire, 1, ++timestamp);
        slate::service_midi(service, timestamp, &consumer);
        slate::service_midi(service, timestamp, &consumer);
    };
    slate_midi_event event{};
    const auto malformed = [&] { return metrics(service).ports[SLATE_MIDI_USB].malformed; };

    // Cable 1 SysEx, a cable 0 note and a cable 0 SysEx frame interleave without corruption.
    packet({0x14, 0xF0, 0x7D, 0x21});
    packet({0x09, 0x90, 60, 100});
    packet({0x04, 0xF0, 0x7D, 0x10});
    packet({0x14, 0x22, 0x23, 0x24});
    packet({0x04, 0x11, 0x12, 0x13});
    assert(sink.count == 0);
    packet({0x16, 0x25, 0xF7, 0});
    assert(sink.count == 1 && frame_is(sink.frames[0], 1, {0xF0, 0x7D, 0x21, 0x22, 0x23, 0x24, 0x25, 0xF7}));
    packet({0x07, 0x14, 0x15, 0xF7});
    assert(sink.count == 2 && frame_is(sink.frames[1], 0, {0xF0, 0x7D, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0xF7}));
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0x90 && event.payload == (60 | (100 << 7)));
    assert(!slate::test::pop_at_input_boundary(service, event) && malformed() == 0);

    // Non-SysEx cable 1 packets are ignored without resetting an open cable 0 SysEx or musical state.
    packet({0x04, 0xF0, 0x7D, 0x41});
    for (auto ignored : {std::initializer_list<uint8_t>{0x19, 0x90, 60, 100}, {0x1B, 0xB0, SLATE_MIDI_CC_EXPRESSION, 1}, {0x1F, 0xF8, 0, 0},
                         {0x15, 0xF6, 0, 0}, {0x1C, 0xC0, 5, 0}, {0x13, 0xF2, 1, 2}})
        packet(ignored);
    assert(malformed() == 0 && !slate::test::pop_at_input_boundary(service, event));
    packet({0x14, 0xF0, 0x7D, 0x51});
    packet({0x19, 0x90, 61, 100});
    packet({0x16, 0x52, 0xF7, 0});
    assert(sink.count == 3 && frame_is(sink.frames[2], 1, {0xF0, 0x7D, 0x51, 0x52, 0xF7}));
    packet({0x06, 0x42, 0xF7, 0});
    assert(sink.count == 4 && frame_is(sink.frames[3], 0, {0xF0, 0x7D, 0x41, 0x42, 0xF7}));
    slate::MidiInputBoundary boundary{};
    uint32_t generation = 0;
    assert(malformed() == 0 && !slate::test::pop_at_input_boundary(service, event) &&
           !recovery(service, SLATE_MIDI_USB, boundary, generation));

    // Malformed cable 1 packets abort cable 1 only.
    packet({0x04, 0xF0, 0x7D, 0x61});
    packet({0x14, 0x01, 0x02, 0x03});
    assert(malformed() == 1);
    packet({0x14, 0xF0, 0x7D, 0x71});
    packet({0x14, 0xF0, 0x7D, 0x72});
    assert(malformed() == 2);
    packet({0x14, 0xF0, 0x7D, 0x73});
    packet({0x14, 0x80, 2, 3});
    assert(malformed() == 3);
    packet({0x15, 0xF7, 0, 0});
    assert(malformed() == 4 && sink.count == 4);
    packet({0x06, 0x62, 0xF7, 0});
    assert(sink.count == 5 && frame_is(sink.frames[4], 0, {0xF0, 0x7D, 0x61, 0x62, 0xF7}));

    // A cable 1 frame beyond the 256-byte wire limit is dropped while cable 0 continues.
    packet({0x04, 0xF0, 0x7D, 0x61});
    packet({0x14, 0xF0, 0x7D, 0x11});
    constexpr uint32_t full_packets = (slate::midi_sysex_wire_limit_bytes - 1u - 3u) / 3u;
    for (uint32_t index = 0; index < full_packets; ++index) packet({0x14, 1, 2, 3});
    assert(malformed() == 4);
    packet({0x14, 1, 2, 3});
    assert(malformed() == 5);
    packet({0x06, 0x62, 0xF7, 0});
    assert(sink.count == 6 && frame_is(sink.frames[5], 0, {0xF0, 0x7D, 0x61, 0x62, 0xF7}));
    assert(!recovery(service, SLATE_MIDI_USB, boundary, generation));

    // Undeclared cables stay invalid and reset USB parsing.
    packet({0x24, 0xF0, 0x7D, 0x01});
    assert(malformed() == 6);
    packet({0x34, 0xF0, 0x7D, 0x01});
    assert(malformed() == 7);

    // The USB receive-group mask governs both cables.
    const auto editor = static_cast<uint16_t>(slate::midi_group_bit(slate::preset::MidiGroup::editor));
    const uint16_t groups = service.rx_groups(SLATE_MIDI_USB);
    assert((groups & editor) != 0);
    (void)service.set_rx_groups(SLATE_MIDI_USB, static_cast<uint16_t>(groups & ~editor), timestamp);
    const uint32_t delivered = sink.count;
    packet({0x14, 0xF0, 0x7D, 0x01});
    packet({0x15, 0xF7, 0, 0});
    packet({0x04, 0xF0, 0x7D, 0x01});
    packet({0x05, 0xF7, 0, 0});
    assert(sink.count == delivered);
    (void)service.set_rx_groups(SLATE_MIDI_USB, groups, timestamp);
    timestamp += 200000;
    drain_capture(service);
    packet({0x14, 0xF0, 0x7D, 0x01});
    packet({0x15, 0xF7, 0, 0});
    assert(sink.count == delivered + 1 && frame_is(sink.frames[delivered], 1, {0xF0, 0x7D, 0x01, 0xF7}));

    // A capture reset or stalled frame discards partial cable 1 reassembly.
    packet({0x14, 0xF0, 0x7D, 0x01});
    slate_midi_capture_reset(SLATE_MIDI_USB);
    drain_capture(service);
    assert(recovery(service, SLATE_MIDI_USB, boundary, generation));
    (void)slate::acknowledge_midi_recovery(service, boundary, SLATE_MIDI_USB, generation);
    const uint32_t reset_delivered = sink.count;
    packet({0x15, 0xF7, 0, 0});
    assert(sink.count == reset_delivered);
    packet({0x14, 0xF0, 0x7D, 0x01});
    const uint32_t before_stall = malformed();
    timestamp += 200000;
    slate::service_midi(service, timestamp, &consumer);
    slate::service_midi(service, timestamp, &consumer);
    assert(malformed() == before_stall + 1);
    packet({0x15, 0xF7, 0, 0});
    assert(sink.count == reset_delivered && malformed() == before_stall + 2);
    assert(sink.frames[0].generation == 1 && sink.frames[delivered].generation == 1);
}
static void capture_usb_batch(uint8_t* packets, uint32_t count, uint8_t first, uint32_t capture_us) {
    for (uint32_t packet = 0; packet < count; ++packet) {
        const uint32_t offset = packet * SLATE_MIDI_USB_PACKET_BYTES;
        packets[offset] = static_cast<uint8_t>(first + packet);
        packets[offset + 1U] = static_cast<uint8_t>(first + packet + 1U);
        packets[offset + 2U] = static_cast<uint8_t>(first + packet + 2U);
        packets[offset + 3U] = static_cast<uint8_t>(first + packet + 3U);
    }
    slate_midi_capture_usb(packets, count, capture_us);
}
SLATE_TEST(usb_capture_batches) {
    uint8_t packets[SLATE_MIDI_USB_PACKET_BYTES * 16U]{};
    slate_midi_capture_init();
    capture_usb_batch(packets, 16, 0, 100);
    slate_midi_capture_din(0x90, 101);
    slate_midi_capture_diagnostics usb_status{};
    slate_midi_capture_diagnostics din_status{};
    slate_midi_capture_status(SLATE_MIDI_USB, &usb_status);
    slate_midi_capture_status(SLATE_MIDI_DIN, &din_status);
    assert(usb_status.generation == 1 && usb_status.high_water == 16 && usb_status.lost == 0);
    assert(din_status.generation == 1 && din_status.high_water == 1 && din_status.lost == 0);
    slate_midi_capture raw{};
    assert(slate_midi_capture_pop(SLATE_MIDI_DIN, &raw) && raw.bytes[0] == 0x90 && raw.generation == 1);
    for (uint32_t packet = 0; packet < 16; ++packet) {
        assert(slate_midi_capture_pop(SLATE_MIDI_USB, &raw));
        assert(raw.capture_us == 100 && raw.generation == 1);
        for (uint32_t byte = 0; byte < SLATE_MIDI_USB_PACKET_BYTES; ++byte)
            assert(raw.bytes[byte] == static_cast<uint8_t>(packet + byte));
    }
    assert(!slate_midi_capture_pop(SLATE_MIDI_USB, &raw));

    slate_midi_capture_init();
    constexpr uint32_t batch_packets = 16;
    constexpr auto full_batches = SLATE_MIDI_USB_CAPACITY / batch_packets;
    constexpr auto final_batch_us = 200 + full_batches - 1;
    for (uint32_t batch = 0; batch < full_batches; ++batch)
        capture_usb_batch(packets, batch_packets, static_cast<uint8_t>(batch * batch_packets), 200 + batch);
    capture_usb_batch(packets, 2, 80, 250);
    slate_midi_capture_status(SLATE_MIDI_USB, &usb_status);
    assert(usb_status.high_water == SLATE_MIDI_USB_CAPACITY && usb_status.lost == 2 && usb_status.generation == 3);
    for (uint32_t packet = 0; packet < SLATE_MIDI_USB_CAPACITY - 2; ++packet)
        assert(slate_midi_capture_pop(SLATE_MIDI_USB, &raw));
    capture_usb_batch(packets, 4, 100, 300);
    assert(slate_midi_capture_pop(SLATE_MIDI_USB, &raw) && raw.bytes[0] == SLATE_MIDI_USB_CAPACITY - 2 &&
           raw.capture_us == final_batch_us);
    assert(slate_midi_capture_pop(SLATE_MIDI_USB, &raw) && raw.bytes[0] == SLATE_MIDI_USB_CAPACITY - 1 &&
           raw.capture_us == final_batch_us);
    for (uint32_t packet = 0; packet < 4; ++packet) {
        assert(slate_midi_capture_pop(SLATE_MIDI_USB, &raw));
        assert(raw.bytes[0] == 100 + packet && raw.capture_us == 300 && raw.generation == 3);
    }
    assert(!slate_midi_capture_pop(SLATE_MIDI_USB, &raw));

    slate_midi_capture_init();
    constexpr auto final_batch_first_packet = SLATE_MIDI_USB_CAPACITY - batch_packets;
    constexpr auto first_partial_packet = SLATE_MIDI_USB_CAPACITY - 4;
    for (uint32_t batch = 0; batch < full_batches - 1; ++batch)
        capture_usb_batch(packets, batch_packets, static_cast<uint8_t>(batch * batch_packets), 400);
    capture_usb_batch(packets, batch_packets - 4, final_batch_first_packet, 400);
    capture_usb_batch(packets, 8, first_partial_packet, 500);
    slate_midi_capture_status(SLATE_MIDI_USB, &usb_status);
    assert(usb_status.high_water == SLATE_MIDI_USB_CAPACITY && usb_status.lost == 4);
    assert(usb_status.generation == 5 && usb_status.disabled == 0);
    for (uint32_t packet = 0; packet < SLATE_MIDI_USB_CAPACITY; ++packet) {
        assert(slate_midi_capture_pop(SLATE_MIDI_USB, &raw));
        assert(raw.bytes[0] == packet && raw.generation == 1);
        assert(raw.capture_us == (packet < first_partial_packet ? 400U : 500U));
    }
    assert(!slate_midi_capture_pop(SLATE_MIDI_USB, &raw));
}
SLATE_TEST(capture_epoch_snapshots) {
    slate_midi_capture_init();
    for (slate_midi_port port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        slate_midi_capture_epoch epoch{41, 42};
        const uint32_t saves_before = interrupt_save_calls;
        const uint32_t restores_before = interrupt_restore_calls;
        assert(slate_midi_capture_epoch_snapshot(port, &epoch));
        assert(epoch.generation == 1 && epoch.disabled == 0);
        assert(interrupt_save_calls == saves_before + 1U);
        assert(interrupt_restore_calls == restores_before + 1U);
    }

    slate_midi_capture_epoch epochs[SLATE_MIDI_PORT_COUNT]{};
    const uint32_t saves_before_pair = interrupt_save_calls;
    const uint32_t restores_before_pair = interrupt_restore_calls;
    assert(slate_midi_capture_epoch_snapshots(epochs));
    assert(epochs[SLATE_MIDI_DIN].generation == 1 && epochs[SLATE_MIDI_DIN].disabled == 0);
    assert(epochs[SLATE_MIDI_USB].generation == 1 && epochs[SLATE_MIDI_USB].disabled == 0);
    assert(interrupt_save_calls == saves_before_pair + 1U);
    assert(interrupt_restore_calls == restores_before_pair + 1U);
    const uint32_t saves_before_null_pair = interrupt_save_calls;
    const uint32_t restores_before_null_pair = interrupt_restore_calls;
    assert(!slate_midi_capture_epoch_snapshots(nullptr));
    assert(interrupt_save_calls == saves_before_null_pair);
    assert(interrupt_restore_calls == restores_before_null_pair);

    slate_midi_capture_reset(SLATE_MIDI_DIN);
    slate_midi_capture_epoch din_epoch{};
    assert(slate_midi_capture_epoch_snapshot(SLATE_MIDI_DIN, &din_epoch));
    assert(din_epoch.generation == 2 && din_epoch.disabled == 0);

    slate_midi_capture_fault(SLATE_MIDI_USB);
    slate_midi_capture_epoch usb_epoch{};
    assert(slate_midi_capture_epoch_snapshot(SLATE_MIDI_USB, &usb_epoch));
    assert(usb_epoch.generation == 2 && usb_epoch.disabled == 0);
    slate_midi_capture_diagnostics usb_diagnostics{};
    slate_midi_capture_status(SLATE_MIDI_USB, &usb_diagnostics);
    assert(usb_diagnostics.generation == 2 && usb_diagnostics.faults == 1 &&
           usb_diagnostics.disabled == 0);

    slate_midi_capture_epoch invalid_epoch{71, 72};
    const uint32_t saves_before_invalid = interrupt_save_calls;
    const uint32_t restores_before_invalid = interrupt_restore_calls;
    assert(!slate_midi_capture_epoch_snapshot(static_cast<slate_midi_port>(-1),
                                               &invalid_epoch));
    assert(invalid_epoch.generation == 71 && invalid_epoch.disabled == 72);
    assert(!slate_midi_capture_epoch_snapshot(SLATE_MIDI_DIN, nullptr));
    assert(interrupt_save_calls == saves_before_invalid);
    assert(interrupt_restore_calls == restores_before_invalid);

#if defined(SLATE_MIDI_CAPTURE_TESTING)
    slate_midi_capture_init();
    slate::MidiService service{};
    slate::initialize_midi(service);
    assert(slate_midi_capture_test_seed_epoch(SLATE_MIDI_USB, UINT32_MAX, 0));
    assert(slate_midi_capture_epoch_snapshot(SLATE_MIDI_USB, &usb_epoch));
    assert(usb_epoch.generation == UINT32_MAX && usb_epoch.disabled == 0);
    slate::MidiInputBoundary input_boundary{};
    uint32_t recovery_generation = 0;
    assert(!slate::midi_capture_generation_current(service, SLATE_MIDI_USB, 1));
    assert(slate::begin_midi_input_boundary(service, input_boundary));
    assert(slate::pending_midi_recovery(service, input_boundary,
                                        SLATE_MIDI_USB, recovery_generation));
    assert(recovery_generation == UINT32_MAX);
    slate_midi_capture_reset(SLATE_MIDI_USB);
    assert(slate_midi_capture_epoch_snapshot(SLATE_MIDI_USB, &usb_epoch));
    assert(usb_epoch.generation == UINT32_MAX && usb_epoch.disabled == 1);
    assert(!slate::midi_capture_generation_current(service, SLATE_MIDI_USB, UINT32_MAX));
    assert(slate::begin_midi_input_boundary(service, input_boundary));
    assert(slate::pending_midi_recovery(service, input_boundary,
                                        SLATE_MIDI_USB, recovery_generation));
    assert(recovery_generation == UINT32_MAX);
    const uint8_t packet[SLATE_MIDI_USB_PACKET_BYTES]{};
    slate_midi_capture_usb(packet, 1, 100);
    slate_midi_capture_status(SLATE_MIDI_USB, &usb_diagnostics);
    assert(usb_diagnostics.generation == UINT32_MAX && usb_diagnostics.disabled == 1 &&
           usb_diagnostics.high_water == 0 && usb_diagnostics.lost == 0);
    slate_midi_capture raw{};
    assert(!slate_midi_capture_pop(SLATE_MIDI_USB, &raw));
    assert(!slate_midi_capture_test_seed_epoch(static_cast<slate_midi_port>(-1), 0, 0));
#endif
}
SLATE_TEST(queued_event_presence) {
    slate_midi_capture_init();
    slate::MidiService service{};
    slate::initialize_midi(service);
    assert(!service.has_queued_events());
    send_note(service, SLATE_MIDI_DIN, 0x90, 60, 100);
    assert(service.has_queued_events());
    slate::MidiInputBoundary boundary{};
    const uint32_t saves_before_boundary = interrupt_save_calls;
    const uint32_t restores_before_boundary = interrupt_restore_calls;
    assert(slate::begin_midi_input_boundary(service, boundary));
    assert(interrupt_save_calls == saves_before_boundary + 1U);
    assert(interrupt_restore_calls == restores_before_boundary + 1U);
    slate_midi_event event{};
    assert(slate::pop_midi_event(service, boundary, event));
    assert(!service.has_queued_events());
}
SLATE_TEST(generation_reconcile_preserves_other_port_order) {
    slate_midi_capture_init();
    slate::MidiService service{};
    slate::initialize_midi(service);

    // Drain half the shared protected queue, then refill it so filtering sees a full wrapped queue.
    for (uint8_t index = 1; index <= SLATE_MIDI_PROTECTED_EVENTS; ++index)
        send_note(service, index & 1 ? SLATE_MIDI_DIN : SLATE_MIDI_USB, 0x80,
                  static_cast<uint8_t>(100 + index), 0);
    slate_midi_event event{};
    for (uint32_t index = 1; index <= SLATE_MIDI_PROTECTED_EVENTS / 2; ++index) {
        assert(slate::test::pop_at_input_boundary(service, event));
        assert(event.acceptance_sequence == index && event.kind == SLATE_MIDI_NOTE_OFF);
        assert(event.port == (index & 1 ? SLATE_MIDI_DIN : SLATE_MIDI_USB));
    }

    send_note(service, SLATE_MIDI_DIN, 0x90, 54, 100);
    send_note(service, SLATE_MIDI_USB, 0x90, 55, 100);
    for (uint8_t index = 1; index <= SLATE_MIDI_PROTECTED_EVENTS / 2; ++index)
        send_note(service, index & 1 ? SLATE_MIDI_DIN : SLATE_MIDI_USB, 0x80,
                  static_cast<uint8_t>(40 + index), 0);
    const auto filled = metrics(service);
    assert(filled.protected_high_water == SLATE_MIDI_PROTECTED_EVENTS);
    assert(filled.ports[SLATE_MIDI_DIN].accepted == 13 && filled.ports[SLATE_MIDI_USB].accepted == 13);

    slate_midi_capture_reset(SLATE_MIDI_DIN);
    const uint64_t expected_sequence[] = {10, 12, 14, 16, 18, 20, 22, 24, 26};
    const uint8_t expected_key[] = {110, 112, 114, 116, 55, 42, 44, 46, 48};
    for (uint32_t index = 0; index < sizeof(expected_sequence) / sizeof(expected_sequence[0]); ++index) {
        assert(slate::test::pop_at_input_boundary(service, event));
        assert(event.port == SLATE_MIDI_USB && event.acceptance_sequence == expected_sequence[index]);
        assert((event.payload & 0x7F) == expected_key[index]);
        assert(event.kind == (index == 4 ? SLATE_MIDI_NOTE_ON : SLATE_MIDI_NOTE_OFF));
    }
    assert(!slate::test::pop_at_input_boundary(service, event));
}
static void service_both_ports(slate::MidiService& service) {
    for (uint32_t pass = 0; pass < SLATE_MIDI_PORT_COUNT; ++pass)
        slate::service_midi(service, timestamp);
}
SLATE_TEST(incomplete_din_message_expires) {
    constexpr uint32_t timeout_us = 100000;
    for (uint32_t start_us : {UINT32_C(1000), UINT32_MAX - UINT32_C(60000)}) {
        for (uint8_t partial_kind : {0, 1, 2}) {
            slate_midi_capture_init();
            slate::MidiService service{};
            slate::initialize_midi(service);
            timestamp = start_us;
            din(service, {0x90, 60, 100});
            slate_midi_event event{};
            assert(slate::test::pop_at_input_boundary(service, event));
            if (partial_kind == 0) din(service, {0x80});
            else if (partial_kind == 1) din(service, {0x80, 60});
            else din(service, {61});
            const uint32_t first_capture_us = timestamp - (partial_kind == 1 ? 1U : 0U);

            timestamp = first_capture_us + timeout_us - 2;
            din(service, {0xF8});
            assert(slate::test::pop_at_input_boundary(service, event) &&
                   event.kind == SLATE_MIDI_CLOCK);
            slate::MidiInputBoundary boundary{};
            uint32_t generation = 0;
            assert(!recovery(service, SLATE_MIDI_DIN, boundary, generation));
            timestamp = first_capture_us + timeout_us;
            service_both_ports(service);
            assert(recovery(service, SLATE_MIDI_DIN, boundary, generation));
            assert(generation == 2 && metrics(service).ports[SLATE_MIDI_DIN].malformed == 1);
            assert(!slate::test::pop_at_input_boundary(service, event));

            usb(service, {9, 0x90, 64, 100});
            assert(slate::test::pop_at_input_boundary(service, event) &&
                   event.port == SLATE_MIDI_USB && event.generation == 1);
            assert(slate::acknowledge_midi_recovery(service, boundary, SLATE_MIDI_DIN, generation));
            din(service, {60, 0});
            assert(!slate::test::pop_at_input_boundary(service, event));
            din(service, {0x90, 62, 100});
            assert(slate::test::pop_at_input_boundary(service, event) &&
                   event.port == SLATE_MIDI_DIN && event.generation == generation &&
                   event.payload == (62 | (100 << 7)));
        }
    }
}
SLATE_TEST(idle_running_status_survives_long_gaps) {
    slate_midi_capture_init();
    slate::MidiService service{};
    slate::initialize_midi(service);
    timestamp = 1000;
    din(service, {0x90, 60, 100});
    slate_midi_event event{};
    assert(slate::test::pop_at_input_boundary(service, event));
    for (uint8_t observation = 0; observation < 5; ++observation) {
        timestamp += UINT32_C(0x40000000);
        service_both_ports(service);
    }
    const uint32_t first_capture_us = timestamp + 1;
    din(service, {61, 0xF8, 100});
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == SLATE_MIDI_CLOCK);
    assert(slate::test::pop_at_input_boundary(service, event) &&
           event.kind == SLATE_MIDI_NOTE_ON && event.payload == (61 | (100 << 7)) &&
           event.capture_us == first_capture_us && event.generation == 1);
    assert(metrics(service).ports[SLATE_MIDI_DIN].malformed == 0);
}
SLATE_TEST(partial_completion_uses_consumption_deadline) {
    for (uint32_t consumed_after_us : {UINT32_C(99999), UINT32_C(100000)}) {
        slate_midi_capture_init();
        slate::MidiService service{};
        slate::initialize_midi(service);
        timestamp = 1000;
        const uint32_t first_capture_us = timestamp + 1;
        din(service, {0x90, 60});
        slate_midi_capture_din(100, first_capture_us + 99999);
        timestamp = first_capture_us + consumed_after_us;
        service_both_ports(service);
        slate::MidiInputBoundary boundary{};
        uint32_t generation = 0;
        slate_midi_event event{};
        if (consumed_after_us == 99999) {
            assert(!recovery(service, SLATE_MIDI_DIN, boundary, generation));
            assert(slate::test::pop_at_input_boundary(service, event) &&
                   event.capture_us == first_capture_us && event.payload == (60 | (100 << 7)));
        } else {
            assert(recovery(service, SLATE_MIDI_DIN, boundary, generation));
            assert(!slate::test::pop_at_input_boundary(service, event));
        }
    }
}
SLATE_TEST(queued_input_expires_without_rendering) {
    constexpr uint32_t timeout_us = 100000;
    for (slate_midi_port port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        for (uint8_t status : {SLATE_MIDI_NOTE_ON, SLATE_MIDI_NOTE_OFF}) {
            slate_midi_capture_init();
            slate::MidiService service{};
            slate::initialize_midi(service);
            timestamp = UINT32_MAX - UINT32_C(60000);
            const uint32_t first_capture_us = timestamp + 1;
            send_note(service, port, status, 60, 100);
            timestamp = first_capture_us + timeout_us - 1;
            service_both_ports(service);
            slate::MidiInputBoundary boundary{};
            uint32_t generation = 0;
            assert(!recovery(service, port, boundary, generation));
            timestamp = first_capture_us + timeout_us;
            service_both_ports(service);
            assert(recovery(service, port, boundary, generation) && generation == 2);
            const auto expired = metrics(service).ports[port];
            assert(expired.queue_loss == 1 &&
                   expired.protected_loss == (status == SLATE_MIDI_NOTE_OFF ? 1U : 0U));
            slate_midi_event event{};
            assert(!slate::test::pop_at_input_boundary(service, event));
            assert(slate::acknowledge_midi_recovery(service, boundary, port, generation));
            send_note(service, port, SLATE_MIDI_NOTE_ON, 62, 100);
            assert(slate::test::pop_at_input_boundary(service, event) &&
                   event.generation == generation && event.payload == (62 | (100 << 7)));
        }
    }
}
SLATE_TEST(raw_input_freshness_uses_consumption_time) {
    constexpr uint32_t timeout_us = 100000;
    for (slate_midi_port port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        slate_midi_capture_init();
        slate::MidiService service{};
        slate::initialize_midi(service);
        const uint8_t packet[] = {9, 0x90, 60, 100};
        timestamp = 1000;
        if (port == SLATE_MIDI_DIN) slate_midi_capture_din(0x90, timestamp);
        else slate_midi_capture_usb(packet, 1, timestamp);
        timestamp += timeout_us;
        service_both_ports(service);
        slate::MidiInputBoundary boundary{};
        uint32_t generation = 0;
        assert(recovery(service, port, boundary, generation) && generation == 2);
        assert(metrics(service).ports[port].malformed == 1);
        assert(slate::acknowledge_midi_recovery(service, boundary, port, generation));

        // An IRQ may capture after the caller sampled the service time.
        if (port == SLATE_MIDI_DIN) slate_midi_capture_din(0x90, timestamp + 1);
        else slate_midi_capture_usb(packet, 1, timestamp + 1);
        service_both_ports(service);
        service_both_ports(service);
        if (port == SLATE_MIDI_DIN) din(service, {60, 100});
        slate_midi_event event{};
        assert(slate::test::pop_at_input_boundary(service, event) &&
               event.port == port && event.generation == generation &&
               event.payload == (60 | (100 << 7)));
        assert(!recovery(service, port, boundary, generation));
    }
}
SLATE_TEST(receive_switch_flushes_only_its_capture) {
    slate_midi_capture_init();
    const uint8_t usb_note[SLATE_MIDI_USB_PACKET_BYTES] = {0x09, 0x90, 64, 96};
    slate_midi_capture_din(0x90, timestamp);
    slate_midi_capture_usb(usb_note, 1, timestamp);
    assert(slate_midi_capture_set_rx_enabled(SLATE_MIDI_DIN, 0));
    assert(!slate_midi_capture_rx_enabled(SLATE_MIDI_DIN));
    assert(slate_midi_capture_rx_enabled(SLATE_MIDI_USB));
    slate_midi_capture_din(60, timestamp);
    slate_midi_capture item{};
    assert(!slate_midi_capture_pop(SLATE_MIDI_DIN, &item));
    assert(slate_midi_capture_pop(SLATE_MIDI_USB, &item) && item.generation == 1);
    assert(slate_midi_capture_set_rx_enabled(SLATE_MIDI_DIN, 1));
    slate_midi_capture_din(0x90, timestamp);
    assert(slate_midi_capture_pop(SLATE_MIDI_DIN, &item) && item.generation == 3);
}

static_assert(offsetof(slate_midi_event, generation) == 0);
static_assert(offsetof(slate_midi_event, capture_us) == 4);
static_assert(offsetof(slate_midi_event, acceptance_sequence) == 8);
static_assert(offsetof(slate_midi_event, payload) == 16);
static_assert(offsetof(slate_midi_event, port) == 18);
static_assert(offsetof(slate_midi_event, channel) == 19);
static_assert(offsetof(slate_midi_event, kind) == 20);
static_assert(offsetof(slate_midi_event, priority) == 21);

// Parsing, framing, queue limits and capture recovery on one service.
SLATE_TEST(parser_queues_and_source_recovery) {
    slate_midi_capture_init();
    slate::MidiService service{};
    slate::initialize_midi(service);
    slate_midi_event event{};
    timestamp = UINT32_MAX - 4;
    din(service, {0x92, 60, 0xF8, 100, 61, 0});
    assert(slate::test::pop_at_input_boundary(service, event));
    assert(event.kind == 0xF8 && event.channel == UINT8_MAX && event.port == 0 && event.acceptance_sequence == 1);
    assert(slate::test::pop_at_input_boundary(service, event));
    assert(event.kind == 0x90 && event.channel == 2 && event.payload == (60 | 100 << 7) && event.generation == 1);
    assert(event.capture_us == UINT32_MAX - 3);
    assert(slate::test::pop_at_input_boundary(service, event));
    assert(event.kind == 0x80 && event.payload == 61 && event.priority == 2);
    assert(event.capture_us == 0);
    assert(!slate::test::pop_at_input_boundary(service, event));
    usb(service, {0x09, 0x93, 62, 80});
    assert(slate::test::pop_at_input_boundary(service, event));
    assert(event.channel == 3 && event.port == 1 && event.kind == 0x90);
    usb(service, {0x29, 0x90, 60, 80});
    usb(service, {0x08, 0x90, 60, 80});
    usb(service, {0x09, 0x90, 0x80, 80});
    usb(service, {0x01, 0, 0, 0});
    usb(service, {0x02, 0xF2, 0, 0});
    assert(metrics(service).ports[SLATE_MIDI_USB].malformed == 5 && !slate::test::pop_at_input_boundary(service, event));
    din(service, {0xC1, 12, 13, 0xD1, 100, 0xE1, 0, 64});
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0xC0 && event.payload == 12);
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0xC0 && event.payload == 13);
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0xD0 && event.payload == 100);
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0xE0 && event.payload == 8192);
    din(service, {0xF0, 0x7D, 1, 0xFA, 2, 0xF7});
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0xFA);
    assert(!slate::test::pop_at_input_boundary(service, event));
    din(service, {60, 80});
    assert(!slate::test::pop_at_input_boundary(service, event));
    usb(service, {4, 0xF0, 0x7D, 1});
    usb(service, {4, 0x90, 60, 80});
    assert(!slate::test::pop_at_input_boundary(service, event));
    for (unsigned count = 0; count < 64; ++count) din(service, {0x90, 60, 100});
    for (unsigned count = 0; count < 16; ++count) din(service, {0x80, 60, 0});
    auto current = metrics(service);
    assert(current.protected_high_water == 16 && current.ports[SLATE_MIDI_DIN].queue_high_water == 64);
    din(service, {0x80, 60, 0});
    current = metrics(service);
    assert(current.ports[SLATE_MIDI_DIN].queue_loss == 1 && current.ports[SLATE_MIDI_DIN].protected_loss == 1);
    slate::MidiInputBoundary input_boundary{};
    uint32_t generation = 0;
    assert(recovery(service, SLATE_MIDI_DIN, input_boundary, generation) && generation == 2);
    assert(!slate::test::pop_at_input_boundary(service, event));
    uint32_t cleanups = 0;
    if (recovery(service, SLATE_MIDI_DIN, input_boundary, generation)) {
        ++cleanups;
        assert(slate::acknowledge_midi_recovery(service, input_boundary,
                                                SLATE_MIDI_DIN, generation));
    }
    din(service, {60, 100});
    assert(!slate::test::pop_at_input_boundary(service, event));
    din(service, {0x90, 60, 100});
    assert(slate::test::pop_at_input_boundary(service, event) && event.generation == 2);
    assert(cleanups == 1);
    for (unsigned count = 0; count < 129; ++count) slate_midi_capture_din(0, timestamp);
    slate_midi_capture_diagnostics capture{};
    slate_midi_capture_status(SLATE_MIDI_DIN, &capture);
    assert(capture.high_water == 128 && capture.lost == 1);
    slate::service_midi(service, timestamp);
    slate::service_midi(service, timestamp);
    assert(recovery(service, SLATE_MIDI_DIN, input_boundary, generation) && generation == 3);
    assert(!slate::acknowledge_midi_recovery(service, input_boundary,
                                             SLATE_MIDI_DIN, 2));
    assert(slate::pending_midi_recovery(service, input_boundary,
                                        SLATE_MIDI_DIN, generation) && generation == 3);
    (void)slate::acknowledge_midi_recovery(service, input_boundary,
                                           SLATE_MIDI_DIN, generation);
    drain_capture(service);
    din(service, {0x90, 61, 100});
    assert(slate::test::pop_at_input_boundary(service, event) && event.generation == 3);
    usb(service, {9, 0x90, 62, 100});
    slate_midi_capture_reset(SLATE_MIDI_USB);
    assert(!slate::test::pop_at_input_boundary(service, event));
    assert(recovery(service, SLATE_MIDI_USB, input_boundary, generation) && generation == 2);
    (void)slate::acknowledge_midi_recovery(service, input_boundary,
                                           SLATE_MIDI_USB, generation);
    usb(service, {0xF, 0xFC, 0, 0});
    assert(slate::test::pop_at_input_boundary(service, event) && event.kind == 0xFC && event.generation == 2);
}
