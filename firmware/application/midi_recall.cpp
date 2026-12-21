/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "midi_recall.h"

namespace slate {
namespace {
constexpr bool recall_library_kind(uint8_t value, preset::Kind& kind) {
    switch (value) {
    case SLATE_MIDI_RECALL_LIBRARY_PROGRAM: kind = preset::Kind::program; return true;
    case SLATE_MIDI_RECALL_LIBRARY_ACID_PATTERN: kind = preset::Kind::acid_pattern; return true;
    case SLATE_MIDI_RECALL_LIBRARY_LINEAR_PATTERN: kind = preset::Kind::linear_pattern; return true;
    case SLATE_MIDI_RECALL_LIBRARY_EUCLIDEAN_PATTERN: kind = preset::Kind::euclidean_pattern; return true;
    default: return false;
    }
}

uint8_t channel_mask(const SynthesisRuntime& synthesis, uint8_t channel) {
    uint8_t mask = 0;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if (synthesis.receive_channel(timbre) == channel) mask |= timbre_bit(timbre);
    return mask;
}
}  // namespace

bool MidiRecall::selects(const slate_midi_event& event) {
    if (event.port >= SLATE_MIDI_PORT_COUNT || event.channel >= SLATE_MIDI_CHANNEL_COUNT) return false;
    if (event.kind == SLATE_MIDI_PROGRAM) return true;
    const auto controller = static_cast<uint8_t>(event.payload & SLATE_MIDI_DATA_MASK);
    return event.kind == SLATE_MIDI_CONTROL &&
        (controller == SLATE_MIDI_CC_BANK_SELECT_MSB || controller == SLATE_MIDI_CC_BANK_SELECT_LSB);
}

bool MidiRecall::port_current(uint8_t port, uint32_t generation) const {
    return (selectors_.port_valid_mask & (1u << port)) != 0 && generation_[port] == generation;
}

void MidiRecall::synchronize_channel(const SynthesisRuntime& synthesis, uint8_t channel) {
    if (channel >= SLATE_MIDI_CHANNEL_COUNT) return;
    const uint32_t current = synthesis.receive_channel_generation(channel);
    const auto bit = static_cast<uint16_t>(1u << channel);
    if ((selectors_.channel_valid_mask & bit) != 0 && selectors_.channel_generations[channel] == current) return;
    selectors_.channel_generations[channel] = current;
    selectors_.channel_valid_mask |= bit;
    for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) selectors_.entries[port][channel] = {};
}

MidiRecall::Decoded MidiRecall::decode(const slate_midi_event& event, const SynthesisRuntime& synthesis,
                                       uint8_t active_project, uint32_t media_epoch, MidiRecallEntry& entry) {
    if (event.kind == SLATE_MIDI_CONTROL) {
        const auto controller = static_cast<uint8_t>(event.payload & SLATE_MIDI_DATA_MASK);
        synchronize_channel(synthesis, event.channel);
        const auto value = static_cast<uint8_t>((event.payload >> SLATE_MIDI_DATA_BITS) & SLATE_MIDI_DATA_MASK);
        auto& selector = selectors_.entries[event.port][event.channel];
        if (controller == SLATE_MIDI_CC_BANK_SELECT_MSB) {
            selector.msb = static_cast<uint8_t>(Selectors::valid_bit | value);
            selector.lsb = 0;
        } else {
            selector.lsb = static_cast<uint8_t>(Selectors::valid_bit | value);
        }
        return Decoded::consumed;
    }
    synchronize_channel(synthesis, event.channel);
    const auto matches = channel_mask(synthesis, event.channel);
    if (!matches) return Decoded::consumed;
    const auto selection = bank_selection(synthesis, static_cast<slate_midi_port>(event.port), event.channel);
    const uint8_t library = selection.msb_valid ? selection.msb : SLATE_MIDI_RECALL_LIBRARY_PROGRAM;
    preset::Kind kind{};
    if (!recall_library_kind(library, kind)) return Decoded::consumed;
    uint8_t mask = 0;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if (receives(kind == preset::Kind::program, timbre)) mask |= timbre_bit(timbre);
    mask &= matches;
    if (!mask) return Decoded::consumed;
    entry = {};
    entry.source.generation = event.generation;
    entry.source.route = synthesis.receive_channel_generation(event.channel);
    entry.source.port = event.port;
    entry.source.channel = event.channel;
    entry.source.project = active_project;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        if ((mask & timbre_bit(timbre)) != 0) entry.source.target_routes[timbre] = synthesis.receive_route_generation(timbre);
    entry.epoch = media_epoch;
    entry.kind = kind;
    entry.mask = mask;
    entry.bank = selection.lsb_valid ? selection.lsb : 0;
    entry.slot = static_cast<uint8_t>((event.payload & SLATE_MIDI_DATA_MASK) + 1u);
    return Decoded::recall;
}

MidiBankSelection MidiRecall::bank_selection(const SynthesisRuntime& synthesis, slate_midi_port port,
                                             uint8_t channel) const {
    if (port >= SLATE_MIDI_PORT_COUNT || channel >= SLATE_MIDI_CHANNEL_COUNT) return {};
    const auto port_bit = static_cast<uint8_t>(1u << port);
    slate_midi_capture_epoch epoch{};
    if ((selectors_.port_valid_mask & port_bit) == 0 ||
        !slate_midi_capture_epoch_snapshot(port, &epoch) || epoch.disabled ||
        epoch.generation != generation_[port])
        return {};
    const auto channel_bit = static_cast<uint16_t>(1u << channel);
    if ((selectors_.channel_valid_mask & channel_bit) == 0 ||
        selectors_.channel_generations[channel] != synthesis.receive_channel_generation(channel))
        return {};
    const auto& entry = selectors_.entries[port][channel];
    return {
        static_cast<uint8_t>(entry.msb & Selectors::value_mask),
        static_cast<uint8_t>(entry.lsb & Selectors::value_mask),
        (entry.msb & Selectors::valid_bit) != 0,
        (entry.lsb & Selectors::valid_bit) != 0,
    };
}

void MidiRecall::reset_source(uint8_t port, uint32_t generation) {
    if (port >= SLATE_MIDI_PORT_COUNT) return;
    generation_[port] = generation;
    selectors_.port_valid_mask |= static_cast<uint8_t>(1u << port);
    for (auto& entry : selectors_.entries[port]) entry = {};
    retain([port](const MidiRecallEntry& pending) { return pending.source.port != port; });
}

void MidiRecall::reset_project() {
    for (auto& port : selectors_.entries)
        for (auto& entry : port) entry = {};
    fifo_.clear();
}

bool MidiRecall::source_current(MidiRecallEntry& entry, uint8_t active_project, uint32_t media_epoch,
                                MidiService& midi, const SynthesisRuntime& synthesis) const {
    const auto& source = entry.source;
    if (source.port >= SLATE_MIDI_PORT_COUNT || source.channel >= SLATE_MIDI_CHANNEL_COUNT || source.revoked ||
        source.project != active_project || entry.epoch != media_epoch ||
        (midi.rx_groups(static_cast<slate_midi_port>(source.port)) & program_group) == 0 ||
        source.route != synthesis.receive_channel_generation(source.channel) ||
        !midi_capture_generation_current(midi, static_cast<slate_midi_port>(source.port), source.generation))
        return false;
    uint8_t valid_mask = entry.mask;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        const auto bit = timbre_bit(timbre);
        if ((valid_mask & bit) == 0) continue;
        const bool enabled = entry.kind == preset::Kind::program ? program_receive_[timbre] :
            preset::pattern_kind(entry.kind) && pattern_receive_[timbre];
        const bool route_matches = synthesis.receive_channel(timbre) == source.channel && enabled &&
            source.target_routes[timbre] == synthesis.receive_route_generation(timbre);
        if (route_matches) continue;
        valid_mask &= static_cast<uint8_t>(~bit);
    }
    entry.mask = valid_mask;
    return entry.mask != 0;
}

bool MidiRecall::receive_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value, bool write) {
    const bool program = parameter == SLATE_PARAMETER_MIDI_PROGRAM_RECEIVE;
    auto& receive = (program ? program_receive_ : pattern_receive_)[timbre];
    if (!write) {
        value.discrete = receive;
        return true;
    }
    if (receive && value.discrete == 0) {
        const auto bit = timbre_bit(timbre);
        retain([&](MidiRecallEntry& pending) {
            if ((pending.kind == preset::Kind::program) == program) pending.mask &= static_cast<uint8_t>(~bit);
            return pending.mask != 0;
        });
    }
    receive = value.discrete != 0;
    return true;
}
}  // namespace slate
