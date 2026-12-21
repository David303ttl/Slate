/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MIDI_RECALL_H
#define SLATE_MIDI_RECALL_H

#include "synthesis_runtime.h"
#include "bounded_queue.h"
#include "midi_service.h"
#include "preset_codec.h"
#include "storage_status.h"

namespace slate {
constexpr uint16_t program_group = midi_group_bit(preset::MidiGroup::program);

struct MidiProgramSource {
    uint32_t generation{}, route{};
    uint32_t target_routes[timbre_count]{};
    uint8_t port{SLATE_MIDI_PORT_COUNT}, channel{}, project{};
    bool revoked{};
};
struct MidiRecallEntry {
    MidiProgramSource source{};
    uint32_t epoch{};
    preset::Kind kind{preset::Kind::program};
    uint8_t mask{}, bank{}, slot{};
};
struct MidiBankSelection {
    uint8_t msb{}, lsb{};
    bool msb_valid{}, lsb_valid{};
};

class MidiRecall {
public:
    static constexpr uint32_t capacity = 8;
    static constexpr uint32_t source_bytes = 20;
    static constexpr uint32_t entry_bytes = 28;
    static constexpr uint32_t fifo_bytes = 232;
    using Fifo = BoundedQueue<MidiRecallEntry, capacity>;
    static_assert(sizeof(MidiProgramSource) == source_bytes, "MIDI recall source size");
    static_assert(sizeof(MidiRecallEntry) == entry_bytes, "MIDI recall entry size");
    static_assert(sizeof(Fifo) == fifo_bytes, "MIDI recall FIFO size");

    enum class Decoded : uint8_t { consumed, recall };

    static bool selects(const slate_midi_event& event);

    // False when the port's selectors and queued recalls predate generation: reset_source must run first.
    bool port_current(uint8_t port, uint32_t generation) const;
    Decoded decode(const slate_midi_event& event, const SynthesisRuntime& synthesis, uint8_t active_project,
                   uint32_t media_epoch, MidiRecallEntry& entry);
    MidiBankSelection bank_selection(const SynthesisRuntime& synthesis, slate_midi_port port, uint8_t channel) const;
    void reset_source(uint8_t port, uint32_t generation);
    void reset_project();
    uint32_t generation(uint8_t port) const { return generation_[port]; }
    bool source_current(MidiRecallEntry& entry, uint8_t active_project, uint32_t media_epoch, MidiService& midi,
                        const SynthesisRuntime& synthesis) const;

    bool receives(bool program, uint8_t timbre) const {
        return (program ? program_receive_ : pattern_receive_)[timbre];
    }
    bool receive_setting(uint8_t timbre, uint32_t parameter, slate_parameter_value& value, bool write);

    bool queue(const MidiRecallEntry& entry) { return fifo_.try_push(entry); }
    bool take(MidiRecallEntry& entry) { return fifo_.try_pop(entry); }
    bool empty() const { return fifo_.empty(); }
    uint32_t size() const { return fifo_.size(); }

private:
    struct Selectors {
        static constexpr uint8_t value_mask = SLATE_MIDI_DATA_MASK;
        static constexpr uint8_t valid_bit = 0x80u;
        struct Entry {
            uint8_t msb{}, lsb{};
        };
        uint32_t channel_generations[SLATE_MIDI_CHANNEL_COUNT]{};
        Entry entries[SLATE_MIDI_PORT_COUNT][SLATE_MIDI_CHANNEL_COUNT]{};
        uint16_t channel_valid_mask{};
        uint8_t port_valid_mask{};
    };

    void synchronize_channel(const SynthesisRuntime& synthesis, uint8_t channel);
    template <typename Keep> void retain(Keep keep) {
        for (auto queued = fifo_.size(); queued != 0; --queued) {
            MidiRecallEntry pending{};
            if (!fifo_.try_pop(pending)) break;
            if (keep(pending)) (void)fifo_.try_push(pending);
        }
    }

    bool program_receive_[timbre_count]{};
    bool pattern_receive_[timbre_count]{};
    Fifo fifo_{};
    uint32_t generation_[SLATE_MIDI_PORT_COUNT]{};
    Selectors selectors_{};
};
}  // namespace slate

#endif
