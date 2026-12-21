/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "generated_midi.h"
#include "preset_bindings.h"
#include <cassert>
#include <vector>

namespace {
using namespace slate;
constexpr uint8_t channel = 3;
constexpr uint8_t status_channel = channel - 1;

std::vector<GeneratedMessage> drain(GeneratedMidi& midi) {
    std::vector<GeneratedMessage> messages;
    GeneratedMessage message{};
    while (midi.take(message)) messages.push_back(message);
    return messages;
}

bool is(const GeneratedMessage& message, uint8_t status, uint8_t data = 0, uint8_t value = 0) {
    return message.bytes[0] == status && (message.length == 1 || (message.bytes[1] == data && message.bytes[2] == value));
}

SharedTransport running_transport(int32_t bpm) {
    SharedTransport transport{};
    transport.initialize();
    slate_parameter_value tempo{};
    tempo.discrete = bpm;
    assert(transport.write_setting(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO, tempo, 0));
    transport.command(TransportCommand::start, 0);
    return transport;
}
}

SLATE_TEST(notes_follow_the_generated_key) {
    GeneratedMidi midi{};
    midi.play(0, 60, 100, 0);
    assert(drain(midi).empty());
    assert(midi.set_channel(0, channel) && midi.channel(0) == channel);
    midi.play(0, 60, 100, 0);
    midi.play(0, 60, 100, 1);
    midi.settle(0, true, 2);
    auto sent = drain(midi);
    assert(sent.size() == 1 && is(sent[0], SLATE_MIDI_NOTE_ON | status_channel, 60, 100));
    midi.play(0, 64, 90, 3);
    sent = drain(midi);
    assert(sent.size() == 2 && is(sent[0], SLATE_MIDI_NOTE_ON | status_channel, 64, 90) &&
           is(sent[1], SLATE_MIDI_NOTE_OFF | status_channel, 64 - 4, 0));
    midi.settle(0, false, 4);
    midi.settle(0, false, 5);
    sent = drain(midi);
    assert(sent.size() == 1 && is(sent[0], SLATE_MIDI_NOTE_OFF | status_channel, 64, 0));
    assert(sent[0].group == midi_group_bit(preset::MidiGroup::notes));
}

SLATE_TEST(channel_change_ends_the_note_on_the_old_channel) {
    GeneratedMidi midi{};
    assert(midi.set_channel(1, channel));
    midi.play(1, 48, 80, 0);
    assert(midi.set_channel(1, GeneratedMidi::channel_off));
    assert(!midi.set_channel(1, SLATE_MIDI_CHANNEL_COUNT + 1));
    midi.play(1, 50, 80, 1);
    const auto sent = drain(midi);
    assert(sent.size() == 2 && is(sent[1], SLATE_MIDI_NOTE_OFF | status_channel, 48, 0));
}

SLATE_TEST(due_time_maps_samples_onto_the_block_timeline) {
    GeneratedMidi midi{};
    assert(midi.set_channel(0, channel));
    constexpr uint32_t start_us = 5000;
    midi.begin_block(1000, start_us);
    midi.play(0, 60, 100, 1000);
    midi.play(0, 61, 100, 1000 + SLATE_AUDIO_BLOCK_FRAMES);
    const auto sent = drain(midi);
    const uint32_t block_us = SLATE_AUDIO_BLOCK_FRAMES * SLATE_AUDIO_FRAME_CYCLES / core_cycles_per_microsecond;
    assert(sent[0].due_us == start_us && sent[1].due_us == start_us + block_us);
}

SLATE_TEST(clock_sends_twenty_four_pulses_per_quarter) {
    constexpr int32_t bpm = 120;
    constexpr uint64_t samples_per_second = SLATE_CORE_CLOCK_HZ / SLATE_AUDIO_FRAME_CYCLES;
    constexpr uint64_t quarter = samples_per_second * 60 / bpm;
    const auto transport = running_transport(bpm);
    GeneratedMidi midi{};
    uint32_t pulses = 0;
    for (uint64_t sample = 0; sample < quarter * 4; sample += SLATE_AUDIO_BLOCK_FRAMES) {
        midi.clock(transport, sample, sample + SLATE_AUDIO_BLOCK_FRAMES);
        for (const auto& message : drain(midi)) {
            assert(is(message, SLATE_MIDI_CLOCK) && message.length == 1);
            ++pulses;
        }
    }
    assert(pulses == 4 * midi_clocks_per_quarter_note);
    SharedTransport stopped{};
    stopped.initialize();
    midi.clock(stopped, 0, quarter);
    assert(drain(midi).empty());
}

SLATE_TEST(transport_commands_send_realtime_messages) {
    SharedTransport transport{};
    transport.initialize();
    GeneratedMidi midi{};
    transport.command(TransportCommand::start, 0);
    midi.transport(TransportCommand::start, false, transport, 0, 0);
    transport.command(TransportCommand::resume, 1);
    midi.transport(TransportCommand::resume, true, transport, 1, 0);
    transport.command(TransportCommand::stop, 2);
    midi.transport(TransportCommand::stop, true, transport, 2, 0);
    midi.transport(TransportCommand::song_position, false, transport, 3, 0x0201);
    transport.command(TransportCommand::resume, 4);
    midi.transport(TransportCommand::resume, false, transport, 4, 0);
    midi.observe_running(false, 5);
    const auto sent = drain(midi);
    assert(sent.size() == 5 && is(sent[0], SLATE_MIDI_START) && is(sent[1], SLATE_MIDI_STOP) &&
           is(sent[2], SLATE_MIDI_SONG_POSITION, 0x01, 0x04) && is(sent[3], SLATE_MIDI_CONTINUE) &&
           is(sent[4], SLATE_MIDI_STOP));
    assert(sent[0].group == midi_group_bit(preset::MidiGroup::transport));
}

SLATE_TEST(overflow_reports_loss_once) {
    GeneratedMidi midi{};
    assert(midi.set_channel(0, channel));
    for (uint32_t key = 0; key <= GeneratedMidi::queue_capacity; ++key)
        midi.play(0, static_cast<uint8_t>(key), 100, key);
    assert(midi.rejected() != 0 && midi.consume_loss() && !midi.consume_loss());
}
