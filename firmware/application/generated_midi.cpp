/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "generated_midi.h"
#include "preset_bindings.h"

namespace slate {
namespace {
using Group = preset::MidiGroup;
constexpr uint8_t note_off_velocity = 0;
constexpr uint8_t realtime_length = 1;
constexpr uint8_t channel_length = SLATE_MIDI_USB_PAYLOAD_BYTES;
static_assert(GeneratedMidi::channel_off == 0 && SLATE_PARAMETER_MIDI_OUT_CHANNEL_DEFAULT_B == 0,
              "MIDI OUT CHANNEL zero is OFF");
}

uint32_t GeneratedMidi::due_us(uint64_t sample) const {
    const auto cycles = static_cast<int32_t>(sample - first_sample_) * static_cast<int32_t>(SLATE_AUDIO_FRAME_CYCLES);
    return start_us_ + static_cast<uint32_t>(cycles / static_cast<int32_t>(core_cycles_per_microsecond));
}

void GeneratedMidi::push(uint64_t sample, uint16_t group, uint8_t status, uint8_t data, uint8_t value,
                         uint8_t length) {
    if (queue_.try_push({due_us(sample), group, {status, data, value}, length})) return;
    ++rejected_;
    lost_ = true;
}

void GeneratedMidi::note(uint8_t channel, uint8_t key, uint8_t velocity, uint64_t sample) {
    const auto status = static_cast<uint8_t>((velocity ? SLATE_MIDI_NOTE_ON : SLATE_MIDI_NOTE_OFF) | (channel - 1u));
    push(sample, midi_group_bit(Group::notes), status, key, velocity, channel_length);
}

bool GeneratedMidi::set_channel(uint8_t timbre, uint8_t channel) {
    if (timbre >= voice_allocation_timbre_count || channel > SLATE_MIDI_CHANNEL_COUNT) return false;
    auto& state = timbres_[timbre];
    if (state.channel == channel) return true;
    settle(timbre, false, first_sample_);
    state.channel = channel;
    return true;
}

void GeneratedMidi::play(uint8_t timbre, uint8_t key, uint8_t velocity, uint64_t sample) {
    if (timbre >= voice_allocation_timbre_count) return;
    auto& state = timbres_[timbre];
    if (state.channel == channel_off || velocity == 0) return;
    if (state.sounding && state.key == key) return;
    note(state.channel, key, velocity, sample);
    if (state.sounding) note(state.channel, state.key, note_off_velocity, sample);
    state.key = key;
    state.sounding = true;
}

void GeneratedMidi::settle(uint8_t timbre, bool held, uint64_t sample) {
    if (timbre >= voice_allocation_timbre_count) return;
    auto& state = timbres_[timbre];
    if (held || !state.sounding) return;
    note(state.channel, state.key, note_off_velocity, sample);
    state.sounding = false;
}

void GeneratedMidi::clock(const SharedTransport& transport, uint64_t first_sample, uint64_t end_sample) {
    if (!transport.running() || first_sample >= end_sample) return;
    const auto window = transport.window(first_sample, end_sample);
    auto tick = transport.first_grid_tick(first_sample, grid_ticks_per_midi_clock);
    TransportDue due{};
    for (uint8_t pulse = 0; pulse < queue_capacity && transport.due(tick, window, due); ++pulse) {
        push(due.sample, midi_group_bit(Group::clock), SLATE_MIDI_CLOCK, 0, 0, realtime_length);
        tick += grid_ticks_per_midi_clock;
    }
}

void GeneratedMidi::transport(TransportCommand command, bool was_running, const SharedTransport& transport,
                              uint64_t sample, uint16_t song_position) {
    const auto group = midi_group_bit(Group::transport);
    const bool running = transport.running();
    if (command == TransportCommand::start && running) {
        push(sample, group, SLATE_MIDI_START, 0, 0, realtime_length);
        running_ = true;
    } else if (command == TransportCommand::resume && running && !was_running) {
        push(sample, group, SLATE_MIDI_CONTINUE, 0, 0, realtime_length);
        running_ = true;
    } else if (command == TransportCommand::song_position)
        push(sample, group, SLATE_MIDI_SONG_POSITION, static_cast<uint8_t>(song_position & SLATE_MIDI_DATA_MASK),
             static_cast<uint8_t>((song_position >> SLATE_MIDI_DATA_BITS) & SLATE_MIDI_DATA_MASK), channel_length);
    observe_running(running, sample);
}

void GeneratedMidi::observe_running(bool running, uint64_t sample) {
    if (running == running_) return;
    if (!running) push(sample, midi_group_bit(Group::transport), SLATE_MIDI_STOP, 0, 0, realtime_length);
    else push(sample, midi_group_bit(Group::transport), SLATE_MIDI_CONTINUE, 0, 0, realtime_length);
    running_ = running;
}
}
