/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "diagnostic_midi.h"
#include "diagnostic_wire.h"
#include <algorithm>
#include "usb_audio_endpoint.h"
#include "midi_transmit.h"
#include "diagnostic_format.h"
#include "diagnostics.h"
#include "din.h"
#include "timing.h"
#include "timing_profile.h"
#include "application_format.h"
#include "storage_status.h"
#include <cassert>
#include <climits>
#include <cstdio>
#include <cstring>
#include <vector>
static constexpr uint32_t expected_snapshot_wire_bytes =
    slate::diagnostic_format::payload_offset +
    slate::diagnostic_snapshot_words * slate::diagnostic_format::word_bytes +
    (slate::diagnostic_snapshot_words * slate::diagnostic_format::word_bytes +
     slate::diagnostic_format::pack_group_bytes - 1) /
        slate::diagnostic_format::pack_group_bytes +
    slate::diagnostic_format::trailer_bytes;
static constexpr uint32_t expected_phase_snapshot_wire_bytes =
    slate::diagnostic_format::payload_offset +
    slate::diagnostic_phase_snapshot_words * slate::diagnostic_format::word_bytes +
    (slate::diagnostic_phase_snapshot_words * slate::diagnostic_format::word_bytes +
     slate::diagnostic_format::pack_group_bytes - 1) /
        slate::diagnostic_format::pack_group_bytes +
    slate::diagnostic_format::trailer_bytes;
static constexpr uint32_t expected_workload_snapshot_wire_bytes =
    slate::diagnostic_format::payload_offset +
    slate::diagnostic_workload_snapshot_words * slate::diagnostic_format::word_bytes +
    (slate::diagnostic_workload_snapshot_words * slate::diagnostic_format::word_bytes +
     slate::diagnostic_format::pack_group_bytes - 1) /
        slate::diagnostic_format::pack_group_bytes +
    slate::diagnostic_format::trailer_bytes;
// Faked platform state; reset before every test.
struct DiagnosticFakes {
    uint32_t now_us = 0;
    uint32_t synthetic_cycles = 0;
    int writable = 1;
    std::vector<uint8_t> wire;
    std::vector<uint8_t> din_wire;
    bool din_writable = true;
    bool din_complete = true;
    slate::MidiTransmit tx{};
};
static DiagnosticFakes fake;
static void reset_fakes() { fake = DiagnosticFakes{}; }
static const bool fakes_setup = slate::test::set_host_test_setup(reset_fakes);
volatile struct slate_diagnostics slate_diagnostics{};
extern "C" const uint8_t __slate_image_metadata_start__[SLATE_APPLICATION_MANIFEST_SIZE_BYTES] = {};
extern "C" uint32_t slate_platform_cycles_now(void) { return fake.synthetic_cycles; }
extern "C" int slate_platform_din_tx_byte(uint8_t byte) {
    if (!fake.din_writable) return 0;
    fake.din_wire.push_back(byte);
    return 1;
}
extern "C" int slate_platform_din_tx_complete(void) { return fake.din_complete; }
extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" uint32_t slate_platform_time_us(void) { return fake.now_us; }
extern "C" struct slate_usb_audio_stats slate_usb_audio_status(void) { return {}; }
extern "C" int slate_platform_usb_midi_tx_epoch(uint32_t* epoch) { *epoch = 1; return 1; }
extern "C" int slate_platform_usb_midi_write(const uint8_t* packets, uint32_t size, uint32_t generation) {
    assert(size > 0 && size <= 64 && size % 4 == 0 && generation != 0);
    if (fake.writable <= 0) return fake.writable;
    for (uint32_t offset = 0; offset < size; offset += 4) {
        const uint8_t cin = packets[offset];
        assert(cin >= 4 && cin <= 7);
        const uint32_t count = cin == 4 ? 3 : cin - 4;
        for (uint32_t byte = 0; byte < count; ++byte) fake.wire.push_back(packets[offset + byte + 1]);
        if (cin != 4) assert(fake.wire.back() == 0xF7);
    }
    return 1;
}
static void seed_scope(slate_timing_scope scope, uint32_t maximum, uint32_t current, uint32_t samples) {
    slate_timing_record(scope, 0, maximum);
    for (uint32_t index = 1; index < samples; ++index) slate_timing_record(scope, 0, current);
}
static void accept_cable_zero(void* context, slate_midi_port port, uint8_t cable, uint32_t generation,
                              const uint8_t* bytes, uint32_t count) {
    if (cable == SLATE_MIDI_USB_CABLE_MUSICAL) slate::accept_diagnostic_request(context, port, generation, bytes, count);
}
static void feed(slate::MidiService& midi, slate::MidiSysexConsumer& sink, const uint8_t* bytes, uint32_t size) {
    for (uint32_t offset = 0; offset < size;) {
        const uint32_t count = size - offset > 3 ? 3 : size - offset;
        uint8_t packet[4] = {static_cast<uint8_t>(offset + count == size ? 4 + count : 4),0,0,0};
        for (uint32_t byte = 0; byte < count; ++byte) packet[byte + 1] = bytes[offset++];
        slate_midi_capture_usb(packet, 1, fake.now_us);
        slate::service_midi(midi, fake.now_us, &sink);
        slate::service_midi(midi, fake.now_us, &sink);
    }
}
static void feed_din(slate::MidiService& midi, slate::MidiSysexConsumer& sink, const uint8_t* bytes, uint32_t size) {
    for (uint32_t offset = 0; offset < size; ++offset) {
        slate_midi_capture_din(bytes[offset], fake.now_us);
        slate::service_midi(midi, fake.now_us, &sink);
        slate::service_midi(midi, fake.now_us, &sink);
    }
}
static slate::RuntimeStatus readings() {
    slate::RuntimeStatus status{};
    status.timing_available = true;
    status.output_safety = {27, 3, 2};
    status.midi[SLATE_MIDI_USB].accepted = 0xFEDCBA98;
    return status;
}
static slate::DiagnosticOperation begin_reply(slate::DiagnosticMidi& service, slate::RuntimeStatus& status) {
    slate::DiagnosticOperation operation{};
    assert(slate::begin_diagnostic_reply(service, status, fake.now_us, operation));
    return operation;
}
static void seal_request(uint8_t* output, uint32_t size) { slate::test::seal_diagnostic_request(output, size); }
static void make_request(uint16_t transaction, slate::DiagnosticOperation operation, uint8_t* output, uint32_t size) {
    const auto frame = slate::test::diagnostic_request(transaction, operation);
    assert(frame.size() == size);
    std::copy(frame.begin(), frame.end(), output);
}
static void service_reply(slate::DiagnosticMidi& service, slate::MidiService& midi, uint32_t now) {
    slate::service_diagnostic_reply(service, midi, fake.tx, now);
    fake.tx.service(midi, now);
}
static void finish_reply(slate::DiagnosticMidi& service, slate::MidiService& midi) {
    for (uint32_t slice = 0; slice < 400 && slate::diagnostic_transfer(service) != slate::DiagnosticTransfer::idle; ++slice)
        service_reply(service, midi, ++fake.now_us);
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);
}
static void send_first_din_byte(slate::DiagnosticMidi& service, slate::MidiService& midi) {
    for (uint32_t slice = 0; slice < 100 && fake.din_wire.empty(); ++slice)
        service_reply(service, midi, ++fake.now_us);
    assert(fake.din_wire.size() == 1 && fake.din_wire[0] == 0xF0);
}
static void parameter_protocol() {
    using namespace slate;
    using namespace diagnostic_format;
    slate_midi_capture_init();
    MidiService midi{};
    initialize_midi(midi);
    DiagnosticMidi service{};
    MidiSysexConsumer sink{&service, accept_cable_zero};
    uint8_t request[parameter_request_bytes]{};
    const auto frame = slate::test::diagnostic_parameter_request(1, DiagnosticOperation::parameter_write, 1, 24,
                                                                 UINT32_C(0x3f666666));
    assert(frame.size() == sizeof(request));
    std::copy(frame.begin(), frame.end(), request);
    for (uint32_t byte = model_offset; byte < sizeof(request) - 1; ++byte) {
        request[byte] ^= 1;
        feed(midi, sink, request, sizeof(request));
        assert(diagnostic_transfer(service) == DiagnosticTransfer::idle);
        request[byte] ^= 1;
    }
    feed_din(midi, sink, request, sizeof(request));
    assert(diagnostic_transfer(service) == DiagnosticTransfer::idle);
    feed(midi, sink, request, sizeof(request));
    assert(diagnostic_transfer(service) == DiagnosticTransfer::requested);
    const auto decoded = requested_diagnostic_parameter(service);
    assert(decoded.timbre == 1 && decoded.parameter == 24 && decoded.value_bits == UINT32_C(0x3f666666));
    assert(!diagnostic_reply_needs_status(service));
    DiagnosticParameterReply reply{};
    reply.words[static_cast<uint32_t>(DiagnosticParameterField::tag)] = parameter_tag;
    set_diagnostic_parameter_reply(service, reply);
    auto status = readings();
    fake.wire.clear();
    assert(begin_reply(service, status) == DiagnosticOperation::parameter_write);
    finish_reply(service, midi);
    assert(fake.wire.size() == payload_offset + sizeof(reply) +
        (sizeof(reply) + pack_group_bytes - 1) / pack_group_bytes + trailer_bytes);
    feed(midi, sink, request, sizeof(request));
    assert(diagnostic_transfer(service) == DiagnosticTransfer::idle);
    // A canonical short frame cannot impersonate the extended operation.
    uint8_t short_request[request_bytes]{};
    make_request(10, DiagnosticOperation::parameter_write, short_request, sizeof(short_request));
    feed(midi, sink, short_request, sizeof(short_request));
    assert(diagnostic_transfer(service) == DiagnosticTransfer::idle);
    request[payload_offset + pack_group_bytes + 1] |= SLATE_MIDI_DATA_MASK;
    seal_request(request, sizeof(request));
    feed(midi, sink, request, sizeof(request));
    assert(diagnostic_transfer(service) == DiagnosticTransfer::idle);
}
static void profile_protocol(slate::DiagnosticMidi& service, slate::MidiService& midi,
                             slate::MidiSysexConsumer& sink, const uint8_t* query) {
    using namespace slate;
    using namespace slate::diagnostic_format;
    slate_midi_capture_init();
    initialize_midi(midi);
    timing_profile_initialize(true);
    RuntimeStatus status{};
    const auto pause_transaction = diagnostic_next_pause_transaction(service);
    uint8_t request[profile_request_bytes]{};
    const auto make = [&](DiagnosticOperation operation, uint32_t epoch, uint8_t groups, uint8_t page) {
        for (uint32_t index = 0; index < payload_offset; ++index) request[index] = query[index];
        request[length_offset] = profile_request_payload_bytes;
        uint8_t payload[profile_request_payload_bytes]{};
        payload[0] = static_cast<uint8_t>(operation);
        payload[profile_request_groups_offset] = groups;
        for (uint32_t byte = 0; byte < word_bytes; ++byte)
            payload[profile_request_epoch_offset + byte] = static_cast<uint8_t>(epoch >> (byte * CHAR_BIT));
        payload[profile_request_page_offset] = page;
        request[payload_offset] = 0;
        for (uint32_t byte = 0; byte < sizeof(payload); ++byte) {
            request[payload_offset] |= static_cast<uint8_t>((payload[byte] >> SLATE_MIDI_DATA_BITS) << byte);
            request[payload_offset + 1 + byte] = payload[byte] & SLATE_MIDI_DATA_MASK;
        }
        request[sizeof(request) - 1] = SLATE_MIDI_SYSEX_END;
        seal_request(request, sizeof(request));
    };
    const auto exchange = [&](DiagnosticOperation operation, uint32_t epoch, uint8_t groups, uint8_t page, bool valid) {
        make(operation, epoch, groups, page);
        fake.wire.clear();
        feed(midi, sink, request, sizeof(request));
        assert(diagnostic_transfer(service) == DiagnosticTransfer::requested);
        assert(!diagnostic_reply_needs_status(service));
        DiagnosticOperation accepted{};
        assert(begin_diagnostic_reply(service, status, fake.now_us, accepted) == valid);
        assert(accepted == operation);
        finish_reply(service, midi);
        assert(valid ? !fake.wire.empty() && fake.wire.size() <= midi_sysex_wire_limit_bytes : fake.wire.empty());
    };
    exchange(DiagnosticOperation::profile_arm, 0, profile_group_mask, 0, true);
    assert(timing_profile_window().state == ProfileState::armed);
    exchange(DiagnosticOperation::profile_arm, 0, profile_group_mask, 0, false);
    exchange(DiagnosticOperation::profile_stop, 1, 0, 0, false);
    timing_block_begin();
    fake.synthetic_cycles += 5;
    timing_block_complete(fake.synthetic_cycles - 5);
    assert(timing_profile_window().blocks == 0 && timing_profile_window().state == ProfileState::active);
    exchange(DiagnosticOperation::profile_page, 1, 0, 0, false);
    // Explicit wrap/64-bit fake.wire vectors, not a simulated instrument workload.
    for (uint32_t block = 0; block < 3; ++block) {
        if (block == 2) exchange(DiagnosticOperation::profile_stop, 1, 0, 0, true);
        const uint32_t start = fake.synthetic_cycles;
        timing_block_begin();
        timing_block_events(block + 1);
        for (uint32_t segment = 0; segment <= block; ++segment) timing_block_segment();
        timing_block_flags(profile_note_transition);
        timing_timbre_context(0, 0, 2, false);
        timing_timbre_context(1, 1, 3, false);
        timing_phase_record(SLATE_TIMING_BLOCK_PREPARE, start, start + 10);
        timing_phase_record(SLATE_TIMING_EVENT_COLLECTION, start + 10, start + 30);
        fake.synthetic_cycles = start + 30;
        {
            ProfileProbe render(SLATE_TIMING_A_RENDER, 32);
            {
                ProfileProbe source(ProfileDspOperation::source, 32);
                fake.synthetic_cycles += 40;
            }
            fake.synthetic_cycles += 1000000000 - 40;
        }
        {
            ProfileProbe render(SLATE_TIMING_B_RENDER, 32);
            fake.synthetic_cycles += 1000000000;
        }
        timing_phase_record(SLATE_TIMING_EVENT_RENDER, start + 30, fake.synthetic_cycles);
        timing_phase_record(SLATE_TIMING_OUTPUT_CONVERSION, fake.synthetic_cycles, fake.synthetic_cycles + 10);
        fake.synthetic_cycles = start + 3000000000u + (block == 1 ? 100 : 0);
        timing_block_complete(start);
    }
    const auto& window = timing_profile_window();
    assert(window.state == ProfileState::frozen && window.blocks == 3);
    assert(window.scopes[SLATE_TIMING_PRODUCER].total_cycles == UINT64_C(9000000100));
    const ProfileWindow frozen = window;
    exchange(DiagnosticOperation::profile_status, 0, 0, 0, true);
    exchange(DiagnosticOperation::profile_page, 0, 0, 0, false);
    exchange(DiagnosticOperation::profile_page, 1, 0, profile_page_count, false);
    exchange(DiagnosticOperation::profile_page, 1, 1, 0, false);
    exchange(DiagnosticOperation::profile_page, 1, 0, 0x80, false);
    exchange(DiagnosticOperation::profile_arm, 0, profile_group_mask, 0, false);
    exchange(DiagnosticOperation::profile_arm, 0x80000001, 0, 0, false);
    exchange(DiagnosticOperation::profile_arm, 1, 0x80, 0, false);
    exchange(DiagnosticOperation::profile_stop, 1, 0, 0, false);
    for (uint8_t page = 0; page < profile_page_count; ++page) {
        exchange(DiagnosticOperation::profile_page, 1, 0, page, true);
        for (const uint8_t byte : fake.wire) std::printf("%02x", byte);
        std::puts("");
        const auto first = fake.wire;
        exchange(DiagnosticOperation::profile_page, 1, 0, page, true);
        assert(first == fake.wire && std::memcmp(&window, &frozen, sizeof(window)) == 0);
    }
    // The existing parser rejects every corrupt byte and all DIN profile commands.
    make(DiagnosticOperation::profile_status, 0, 0, 0);
    for (uint32_t byte = 0; byte < sizeof(request); ++byte) {
        request[byte] ^= 1;
        accept_diagnostic_request(&service, SLATE_MIDI_USB, 1, request, sizeof(request));
        assert(diagnostic_transfer(service) == DiagnosticTransfer::idle);
        request[byte] ^= 1;
    }
    feed_din(midi, sink, request, sizeof(request));
    assert(diagnostic_transfer(service) == DiagnosticTransfer::idle);
    accept_diagnostic_request(&service, SLATE_MIDI_USB, 1, request, sizeof(request) - 1);
    assert(diagnostic_transfer(service) == DiagnosticTransfer::idle);
    assert(diagnostic_next_pause_transaction(service) == pause_transaction);
    timing_profile_initialize(false);
    exchange(DiagnosticOperation::profile_arm, 0, 0, 0, false);
    exchange(DiagnosticOperation::profile_status, 0, 0, 0, true);
    assert(timing_profile_window().flags == 0);
}
// Process-wide timing scopes behind the snapshot vectors.
static const bool scopes_seeded = [] {
    seed_scope(SLATE_TIMING_DAC_ISR, 456, 123, 7);
    seed_scope(SLATE_TIMING_PRODUCER, 2000, 1000, 8);
    seed_scope(SLATE_TIMING_FOREGROUND, 100, 50, 9);
    seed_scope(SLATE_TIMING_BLOCK_PREPARE, 101, 100, 8);
    seed_scope(SLATE_TIMING_EVENT_COLLECTION, 202, 200, 8);
    seed_scope(SLATE_TIMING_EVENT_RENDER, 303, 300, 8);
    seed_scope(SLATE_TIMING_OUTPUT_CONVERSION, 404, 400, 8);
    return true;
}();
constexpr uint8_t query[] = {0xF0,0x7D,1,0,1,0,0x31,1,0,0,0,1,0,0,0,0x60,0x36,2,0xF7};
constexpr uint8_t pause[] = {0xF0,0x7D,1,0,1,0,0x31,2,0,0,0,1,0,0,1,0x34,6,1,0xF7};

SLATE_TEST(snapshot_pause_and_recovery_protocol) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::DiagnosticMidi service{};
    slate::MidiSysexConsumer sink{};
    sink.context = &service; sink.accept = accept_cable_zero;
    for (uint32_t changed = 0; changed < sizeof(query); ++changed) {
        uint8_t bad[sizeof(query)];
        for (uint32_t index = 0; index < sizeof(query); ++index) bad[index] = query[index];
        bad[changed] ^= 1;
        slate::accept_diagnostic_request(&service, SLATE_MIDI_USB, 1, bad, sizeof(bad));
        assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);
    }
    feed(midi, sink, query, sizeof(query));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::requested);
    auto status = readings();
    assert(begin_reply(service, status) == slate::DiagnosticOperation::snapshot);
    fake.writable = 0;
    for (uint32_t slice = 0; slice < 100; ++slice) service_reply(service, midi, ++fake.now_us);
    assert(fake.wire.empty() && slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::draining);
    fake.writable = 1;
    finish_reply(service, midi);
    assert(fake.wire.size() == expected_snapshot_wire_bytes);
    for (uint8_t byte : fake.wire) std::printf("%02x", byte);
    std::puts("");

    uint8_t malformed_profile_request[sizeof(query)];
    make_request(1, slate::DiagnosticOperation::profile_arm, malformed_profile_request, sizeof(malformed_profile_request));
    feed(midi, sink, malformed_profile_request, sizeof(malformed_profile_request));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);

    // The same parser and encoder serve DIN; UART admission and fake.wire completion differ.
    fake.wire.clear();
    feed_din(midi, sink, query, sizeof(query));
    assert(begin_reply(service, status) == slate::DiagnosticOperation::snapshot);
    fake.din_writable = false;
    for (uint32_t slice = 0; slice < 100; ++slice) service_reply(service, midi, ++fake.now_us);
    assert(fake.din_wire.empty() && fake.wire.empty() && slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::draining);
    fake.din_writable = true;
    fake.din_complete = false;
    for (uint32_t slice = 0; slice < 300; ++slice) service_reply(service, midi, ++fake.now_us);
    assert(fake.din_wire.size() == expected_snapshot_wire_bytes && fake.wire.empty());
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);
    fake.din_complete = true;
    finish_reply(service, midi);
    for (uint8_t byte : fake.din_wire) std::printf("%02x", byte);
    std::puts("");

    uint8_t phase_query[sizeof(query)];
    make_request(1, slate::DiagnosticOperation::phase_snapshot, phase_query, sizeof(phase_query));
    fake.wire.clear();
    feed(midi, sink, phase_query, sizeof(phase_query));
    assert(begin_reply(service, status) == slate::DiagnosticOperation::phase_snapshot);
    finish_reply(service, midi);
    assert(fake.wire.size() == expected_phase_snapshot_wire_bytes);
    for (uint8_t byte : fake.wire) std::printf("%02x", byte);
    std::puts("");

    fake.din_wire.clear();
    feed_din(midi, sink, phase_query, sizeof(phase_query));
    assert(begin_reply(service, status) == slate::DiagnosticOperation::phase_snapshot);
    fake.din_complete = false;
    for (uint32_t slice = 0; slice < 300; ++slice) service_reply(service, midi, ++fake.now_us);
    assert(fake.din_wire.size() == expected_phase_snapshot_wire_bytes && fake.wire.size() == expected_phase_snapshot_wire_bytes);
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);
    fake.din_complete = true;
    finish_reply(service, midi);
    for (uint8_t byte : fake.din_wire) std::printf("%02x", byte);
    std::puts("");
    assert(slate::diagnostic_next_pause_transaction(service) == 0);

    fake.wire.clear();
    feed(midi, sink, query, sizeof(query));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::requested); // Read-only snapshots may be repeated.
    assert(begin_reply(service, status) == slate::DiagnosticOperation::snapshot);
    finish_reply(service, midi);

    fake.wire.clear();
    feed(midi, sink, pause, sizeof(pause));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::requested);
    assert(begin_reply(service, status) == slate::DiagnosticOperation::pause_audio);
    assert(slate::diagnostic_next_pause_transaction(service) == 3);
    finish_reply(service, midi);

    // A phase read reports pause state without changing USB replay protection.
    make_request(2, slate::DiagnosticOperation::phase_snapshot, phase_query, sizeof(phase_query));
    fake.wire.clear();
    feed(midi, sink, phase_query, sizeof(phase_query));
    assert(begin_reply(service, status) == slate::DiagnosticOperation::phase_snapshot);
    assert(slate::diagnostic_next_pause_transaction(service) == 3);
    finish_reply(service, midi);
    assert(fake.wire.size() == expected_phase_snapshot_wire_bytes);
    for (uint8_t byte : fake.wire) std::printf("%02x", byte);
    std::puts("");

    auto workload_status = readings();
    workload_status.workload.requested_selector =
        static_cast<uint32_t>(slate::DiagnosticOperation::workload_full_open);
    workload_status.workload.staged_timbre_mask = 3;
    workload_status.workload.exact_active_values_match_mask = 3;
    workload_status.workload.receive_channel_match_mask = 3;
    workload_status.workload.failure_code = 0;
    workload_status.workload.generation[0] = UINT64_C(0x123456789ABCDEF0);
    workload_status.workload.generation[1] = UINT64_C(0xFEDCBA9876543210);
    uint8_t workload_query[sizeof(query)];
    make_request(3, slate::DiagnosticOperation::workload_status, workload_query, sizeof(workload_query));
    fake.wire.clear();
    feed(midi, sink, workload_query, sizeof(workload_query));
    assert(begin_reply(service, workload_status) == slate::DiagnosticOperation::workload_status);
    finish_reply(service, midi);
    assert(fake.wire.size() == expected_workload_snapshot_wire_bytes);
    for (uint8_t byte : fake.wire) std::printf("%02x", byte);
    std::puts("");

    // DIN snapshots cannot clear USB pause replay protection, even with a different generation.
    slate_midi_capture_reset(SLATE_MIDI_DIN);
    slate::service_midi(midi, fake.now_us, &sink);
    slate::MidiInputBoundary input_boundary{};
    assert(slate::begin_midi_input_boundary(midi, input_boundary));
    uint32_t din_generation = 0;
    assert(slate::pending_midi_recovery(midi, input_boundary,
                                        SLATE_MIDI_DIN, din_generation));
    assert(slate::acknowledge_midi_recovery(midi, input_boundary,
                                            SLATE_MIDI_DIN, din_generation));
    feed_din(midi, sink, pause, sizeof(pause));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);
    feed_din(midi, sink, query, sizeof(query));
    assert(begin_reply(service, status) == slate::DiagnosticOperation::snapshot);
    finish_reply(service, midi);
    feed(midi, sink, pause, sizeof(pause));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);

    fake.wire.clear();
    feed(midi, sink, query, sizeof(query));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::requested);
    assert(begin_reply(service, status) == slate::DiagnosticOperation::snapshot);
    finish_reply(service, midi);
    feed(midi, sink, pause, sizeof(pause));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle); // Non-adjacent pause replay.
    const uint8_t older_pause[] = {240,125,1,0,1,0,49,1,0,0,0,1,0,0,1,65,22,2,247};
    feed(midi, sink, older_pause, sizeof(older_pause));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);

    slate_midi_capture_reset(SLATE_MIDI_USB);
    slate::accept_diagnostic_request(&service, SLATE_MIDI_USB, 2, pause, sizeof(pause));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::requested);
    assert(begin_reply(service, status) == slate::DiagnosticOperation::pause_audio);
    service_reply(service, midi, ++fake.now_us);
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);
    assert(slate::begin_midi_input_boundary(midi, input_boundary));
    uint32_t generation = 0;
    assert(slate::pending_midi_recovery(midi, input_boundary,
                                        SLATE_MIDI_USB, generation) && generation == 2);
    assert(slate::acknowledge_midi_recovery(midi, input_boundary,
                                            SLATE_MIDI_USB, generation));

    uint8_t later_pause[sizeof(pause)];
    make_request(3, slate::DiagnosticOperation::pause_audio, later_pause, sizeof(later_pause));
    slate::accept_diagnostic_request(&service, SLATE_MIDI_USB, 2, later_pause, sizeof(later_pause));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::requested);
    assert(begin_reply(service, status) == slate::DiagnosticOperation::pause_audio);
    assert(slate::diagnostic_next_pause_transaction(service) == 4);
    service_reply(service, midi, fake.now_us + slate::diagnostic_format::transfer_timeout_us);
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);
    slate::accept_diagnostic_request(&service, SLATE_MIDI_USB, 2, later_pause, sizeof(later_pause));
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle); // Timeout does not forget an admitted pause.

    // Incomplete and timed-out frames never reach the synchronous consumer.
    slate::reset_diagnostic_midi(service);
    const uint8_t start[] = {4,0xF0,0x7D,1};
    slate_midi_capture_usb(start, 1, fake.now_us);
    slate::service_midi(midi, fake.now_us, &sink); slate::service_midi(midi, fake.now_us, &sink);
    fake.now_us += 100000;
    slate::service_midi(midi, fake.now_us, &sink); slate::service_midi(midi, fake.now_us, &sink);
    assert(slate::diagnostic_transfer(service) == slate::DiagnosticTransfer::idle);
    assert(slate::midi_service_metrics(midi).ports[SLATE_MIDI_USB].malformed != 0);

    // A source discontinuity terminates a started DIN SysEx without replaying its suffix.
    slate::reset_diagnostic_midi(service);
    fake.din_wire.clear();
    feed_din(midi, sink, query, sizeof(query));
    assert(begin_reply(service, status) == slate::DiagnosticOperation::snapshot);
    send_first_din_byte(service, midi);
    slate_midi_capture_reset(SLATE_MIDI_DIN);
    fake.din_writable = false;
    service_reply(service, midi, ++fake.now_us);
    assert(fake.din_wire.size() == 1);
    fake.din_writable = true;
    finish_reply(service, midi);
    assert(fake.din_wire.size() == 2 && fake.din_wire.back() == 0xF7);

    assert(slate::begin_midi_input_boundary(midi, input_boundary));
    assert(slate::pending_midi_recovery(midi, input_boundary,
                                        SLATE_MIDI_DIN, din_generation));
    assert(slate::acknowledge_midi_recovery(midi, input_boundary,
                                            SLATE_MIDI_DIN, din_generation));
    fake.din_wire.clear();
    feed_din(midi, sink, query, sizeof(query));
    assert(begin_reply(service, status) == slate::DiagnosticOperation::snapshot);
    send_first_din_byte(service, midi);
    fake.now_us += slate::diagnostic_format::transfer_timeout_us;
    service_reply(service, midi, fake.now_us);
    finish_reply(service, midi);
    assert(fake.din_wire.size() == 2 && fake.din_wire.back() == 0xF7);
}

SLATE_TEST(profile_protocol_pages) {
    slate::MidiService midi{};
    slate::DiagnosticMidi service{};
    slate::MidiSysexConsumer sink{&service, accept_cable_zero};
    profile_protocol(service, midi, sink, query);
}

SLATE_TEST(parameter_protocol_frames) { parameter_protocol(); }

SLATE_TEST(stop_and_resume_audio) {
    auto status = readings();
    slate_midi_capture_init();
    slate::MidiService stop_midi{};
    slate::initialize_midi(stop_midi);
    slate::DiagnosticMidi stop_service{};
    uint8_t stop_request[sizeof(query)]{};
    make_request(1, slate::DiagnosticOperation::stop_audio, stop_request, sizeof(stop_request));
    slate::accept_diagnostic_request(&stop_service, SLATE_MIDI_DIN, 1, stop_request, sizeof(stop_request));
    assert(slate::diagnostic_transfer(stop_service) == slate::DiagnosticTransfer::idle);
    slate::accept_diagnostic_request(&stop_service, SLATE_MIDI_USB, 1, stop_request, sizeof(stop_request));
    assert(slate::diagnostic_transfer(stop_service) == slate::DiagnosticTransfer::requested);
    fake.wire.clear();
    assert(begin_reply(stop_service, status) == slate::DiagnosticOperation::stop_audio);
    finish_reply(stop_service, stop_midi);
    assert(fake.wire.size() == expected_snapshot_wire_bytes);
    assert(slate::diagnostic_next_pause_transaction(stop_service) == 2);
    slate::accept_diagnostic_request(&stop_service, SLATE_MIDI_USB, 1, stop_request, sizeof(stop_request));
    assert(slate::diagnostic_transfer(stop_service) == slate::DiagnosticTransfer::idle);

    uint8_t resume_request[sizeof(query)]{};
    make_request(2, slate::DiagnosticOperation::resume_audio, resume_request, sizeof(resume_request));
    slate::accept_diagnostic_request(&stop_service, SLATE_MIDI_DIN, 1, resume_request, sizeof(resume_request));
    assert(slate::diagnostic_transfer(stop_service) == slate::DiagnosticTransfer::idle);
    slate::accept_diagnostic_request(&stop_service, SLATE_MIDI_USB, 1, resume_request, sizeof(resume_request));
    assert(slate::diagnostic_transfer(stop_service) == slate::DiagnosticTransfer::requested);
    fake.wire.clear();
    assert(begin_reply(stop_service, status) == slate::DiagnosticOperation::resume_audio);
    finish_reply(stop_service, stop_midi);
    assert(fake.wire.size() == expected_snapshot_wire_bytes);
    assert(slate::diagnostic_next_pause_transaction(stop_service) == 3);
    slate::accept_diagnostic_request(&stop_service, SLATE_MIDI_USB, 1, resume_request, sizeof(resume_request));
    assert(slate::diagnostic_transfer(stop_service) == slate::DiagnosticTransfer::idle);
}
