/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MIDI_TRANSMIT_H
#define SLATE_MIDI_TRANSMIT_H

#include "generated_midi.h"
#include "midi_service.h"

namespace slate {
struct MidiOutputConfig {
    uint16_t groups;
    uint8_t thru_source;
    bool enabled;
    bool generated;
};

class MidiTransmit {
public:
    struct Metrics {
        uint32_t high_water{}, rejected{}, aborted{}, undeliverable{}, max_gap_us{}, max_arm_us{};
        uint32_t generated_rejected{}, max_generated_late_us{}, generated_late{};
    };

    MidiOutputConfig config(slate_midi_port port) const { return outputs_[port].config; }
    void configure(slate_midi_port port, MidiOutputConfig config, uint32_t now);
    void retire_source(slate_midi_port port, uint16_t groups);
    void accept_generated(const GeneratedMessage& message);
    void retire_generated();
    void accept(const slate_midi_event& event, uint8_t status, uint8_t length,
                uint16_t group, bool allowed, uint32_t completed_us);
    bool submit(slate_midi_port port, uint8_t cable, uint32_t generation, uint16_t group, uint32_t now,
                const uint8_t* wire, uint16_t size);
    bool replying() const { return reply_.size != 0; }
    bool allows(slate_midi_port port, uint16_t group) const;
    static bool connected(slate_midi_port port);
    void service(MidiService& midi, uint32_t now);
    const Metrics& metrics(slate_midi_port port) const { return outputs_[port].metrics; }

private:
    struct Message {
        uint32_t completed_us;
        uint16_t group;
        uint8_t bytes[SLATE_MIDI_USB_PAYLOAD_BYTES];
        uint8_t length;
        bool closure;
    };
    static constexpr unsigned note_word_bits = 32;
    static constexpr unsigned queue_capacity = 32;
    static constexpr unsigned generated_capacity = GeneratedMidi::queue_capacity;
    static constexpr unsigned notes_per_channel = SLATE_MIDI_DATA_MASK + 1;
    struct Output {
        BoundedQueue<Message, queue_capacity> queue;
        BoundedQueue<Message, generated_capacity> generated;
        MidiOutputConfig config{};
        Metrics metrics{};
        uint32_t source_generation{}, source_since{}, last_service{}, usb_epoch{};
        uint32_t group_since[sizeof(uint16_t) * CHAR_BIT]{};
        uint32_t keys[SLATE_MIDI_CHANNEL_COUNT][notes_per_channel / note_word_bits]{};
        uint16_t pedal{}, sustained{}, bends{}, cleanup_notes{}, cleanup_pedal{}, cleanup_bends{};
        Message current{};
        uint8_t cursor{};
        bool transport{}, cleanup_stop{}, source_fenced{}, source_seen{}, usb_ready{};
        uint16_t fenced_groups{};
    } outputs_[SLATE_MIDI_PORT_COUNT]{};
    struct {
        uint8_t wire[midi_sysex_wire_limit_bytes];
        uint32_t generation, started;
        uint16_t group, size, cursor;
        slate_midi_port port;
        uint8_t cable;
        bool abort;
    } reply_{};

    static void retire(Output& out, uint16_t groups);
    static void observe(Output& out, const Message& message);
    template<uint32_t Capacity>
    static void retire_queue(BoundedQueue<Message, Capacity>& queue, uint16_t groups);
    static bool owns_clock(const Output& out);
    static bool take_generated(Output& out, uint32_t now, bool realtime_only);
    static void select(Output& out, uint32_t now);
    static bool recovering(const Output& out);
    bool synchronize_usb(Output& out);
    int send(Output& out, slate_midi_port port, Message& message, uint32_t now);
    void service_output(slate_midi_port port, MidiService& midi, uint32_t now);
    void service_reply(Output& out, slate_midi_port port, uint32_t now);
};
}
#endif
