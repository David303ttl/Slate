/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "midi_transmit.h"
#include "elapsed_time.h"
#include "din.h"
#include "preset_bindings.h"
#include "saturating_counter.h"
#include "usb_device.h"
#include <cstring>

namespace slate {
namespace {
using Group = preset::MidiGroup;
constexpr auto notes = midi_group_bit(Group::notes);
constexpr auto sustain = midi_group_bit(Group::sustain);
constexpr auto bend = midi_group_bit(Group::bend);
constexpr auto cc = midi_group_bit(Group::cc);
constexpr auto clock_transport = midi_group_bit(Group::transport) | midi_group_bit(Group::clock);
constexpr uint8_t no_source = SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_OFF;
constexpr uint8_t source_base = SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_DIN;
static_assert(source_base + SLATE_MIDI_USB == SLATE_PARAMETER_MIDI_DIN_TX_THRU_SOURCE_USB &&
              source_base == SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE_DIN &&
              source_base + SLATE_MIDI_USB == SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE_USB &&
              no_source == SLATE_PARAMETER_MIDI_USB_TX_THRU_SOURCE_OFF);
constexpr uint8_t data_msb_index = SLATE_MIDI_USB_PAYLOAD_BYTES - 1;
constexpr uint8_t status_family_shift = 4;
constexpr uint8_t protected_reserve = 8;
constexpr uint32_t protected_wait_us = 10000;
constexpr uint32_t tx_timeout_us = 500000;
constexpr uint32_t generated_late_limit_us = 2000;
constexpr uint8_t bend_center_msb = (SLATE_MIDI_DATA_MASK + 1) / 2;

bool newer(uint32_t first, uint32_t fence) { return static_cast<int32_t>(first - fence) > 0; }
void maximum(uint32_t& current, uint32_t value) { if (value > current) current = value; }
bool channel_mode(uint8_t status, uint8_t controller) {
    return (status & SLATE_MIDI_FAMILY_MASK) == SLATE_MIDI_CONTROL &&
        (controller == SLATE_MIDI_CC_ALL_SOUND_OFF || controller == SLATE_MIDI_CC_ALL_NOTES_OFF ||
         controller == SLATE_MIDI_CC_RESET_ALL_CONTROLLERS);
}
}

bool MidiTransmit::allows(slate_midi_port port, uint16_t group) const {
    const auto config = outputs_[port].config;
    return config.enabled && (config.groups & group) != 0;
}

bool MidiTransmit::connected(slate_midi_port port) {
    uint32_t epoch;
    return port == SLATE_MIDI_DIN || slate_platform_usb_midi_tx_epoch(&epoch);
}

bool MidiTransmit::recovering(const Output& out) {
    return out.cleanup_notes || out.cleanup_pedal || out.cleanup_bends || out.cleanup_stop;
}

template<uint32_t Capacity>
void MidiTransmit::retire_queue(BoundedQueue<Message, Capacity>& queue, uint16_t groups) {
    if (groups == preset::midi_group_all) return queue.clear();
    for (auto remaining = queue.size(); remaining; --remaining) {
        Message message;
        (void)queue.try_pop(message);
        if ((message.group & groups) == 0 || message.closure) (void)queue.try_push(message);
    }
}

bool MidiTransmit::owns_clock(const Output& out) {
    return out.config.generated && (out.config.groups & clock_transport) != 0;
}

void MidiTransmit::retire(Output& out, uint16_t groups) {
    retire_queue(out.queue, groups);
    retire_queue(out.generated, groups);
    if (out.cursor == 0 && out.current.completed_us && (out.current.group & groups) != 0) out.current = {};
    if (groups & notes) {
        out.cleanup_notes |= out.sustained;
        for (uint8_t channel = 0; channel < SLATE_MIDI_CHANNEL_COUNT; ++channel)
            for (auto word : out.keys[channel])
                if (word) out.cleanup_notes |= UINT16_C(1) << channel;
    }
    if (groups & sustain) out.cleanup_pedal |= out.pedal;
    if (groups & bend) out.cleanup_bends |= out.bends;
    if (groups & clock_transport) out.cleanup_stop |= out.transport;
}

void MidiTransmit::configure(slate_midi_port port, MidiOutputConfig config, uint32_t now) {
    auto& out = outputs_[port];
    if (out.config.thru_source != config.thru_source || out.config.enabled != config.enabled ||
        out.config.generated != config.generated) {
        retire(out, preset::midi_group_all);
        out.source_since = now;
        out.source_fenced = true;
        out.source_seen = false;
    }
    const uint16_t disabled = out.config.groups & ~config.groups;
    if (disabled) retire(out, disabled);
    const uint16_t enabled = config.groups & ~out.config.groups;
    out.fenced_groups |= enabled;
    for (auto bits = enabled; bits; bits &= bits - 1) out.group_since[__builtin_ctz(bits)] = now;
    if (reply_.size && reply_.port == port && reply_.group &&
        (!config.enabled || (reply_.group & disabled))) reply_.abort = true;
    out.config = config;
}

void MidiTransmit::retire_source(slate_midi_port port, uint16_t groups) {
    for (auto& out : outputs_)
        if (out.config.thru_source == port + source_base) retire(out, groups);
    if (reply_.size && reply_.port == port &&
        (groups == preset::midi_group_all || (groups & reply_.group))) reply_.abort = true;
}

bool MidiTransmit::synchronize_usb(Output& out) {
    uint32_t epoch;
    const bool ready = slate_platform_usb_midi_tx_epoch(&epoch);
    if (epoch != out.usb_epoch || (!ready && out.usb_ready)) {
        retire(out, preset::midi_group_all);
        if (recovering(out)) ++out.metrics.undeliverable;
        out.cleanup_notes = out.cleanup_pedal = out.cleanup_bends = 0;
        out.cleanup_stop = out.transport = false;
        out.pedal = out.sustained = out.bends = 0;
        std::memset(out.keys, 0, sizeof(out.keys));
        out.current = {};
        out.cursor = 0;
        if (reply_.size && reply_.port == SLATE_MIDI_USB) reply_.size = 0;
    }
    out.usb_epoch = epoch;
    return out.usb_ready = ready;
}

void MidiTransmit::accept(const slate_midi_event& event, uint8_t status, uint8_t length,
                          uint16_t group, bool allowed, uint32_t completed_us) {
    const auto data = static_cast<uint8_t>(event.payload & SLATE_MIDI_DATA_MASK);
    const auto value = static_cast<uint8_t>(event.payload >> SLATE_MIDI_DATA_BITS);
    for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
        auto& out = outputs_[port];
        if (!out.config.enabled || out.config.thru_source != event.port + source_base ||
            (port == SLATE_MIDI_USB && !synchronize_usb(out))) continue;
        if (out.source_seen && event.generation != out.source_generation) retire(out, preset::midi_group_all);
        out.source_seen = true;
        out.source_generation = event.generation;
        if (out.source_fenced && !newer(event.capture_us, out.source_since)) continue;
        if ((out.fenced_groups & group) && !newer(event.capture_us, out.group_since[__builtin_ctz(group)])) continue;
        if ((group & clock_transport) && owns_clock(out)) continue;
        const bool closure = (!allowed || (out.config.groups & group) == 0) && channel_mode(status, data);
        if (!closure && (!allowed || (out.config.groups & group) == 0)) continue;
        const bool protected_message = closure || event.priority == SLATE_MIDI_EVENT_PRIORITY_PROTECTED;
        if (recovering(out) || (!protected_message && out.queue.size() >= out.queue.capacity - protected_reserve) ||
            !out.queue.try_push({completed_us, group, {status, data, value}, length, closure})) {
            out.metrics.rejected = slate_saturating_increment(out.metrics.rejected);
            if (!recovering(out)) retire(out, preset::midi_group_all);
            continue;
        }
        maximum(out.metrics.high_water, out.queue.size());
    }
}

void MidiTransmit::accept_generated(const GeneratedMessage& message) {
    for (uint8_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
        auto& out = outputs_[port];
        if (!out.config.enabled || !out.config.generated || (out.config.groups & message.group) == 0 ||
            (port == SLATE_MIDI_USB && !synchronize_usb(out))) continue;
        Message queued{message.due_us, message.group, {}, message.length, false};
        std::memcpy(queued.bytes, message.bytes, sizeof(queued.bytes));
        if (out.generated.try_push(queued)) continue;
        out.metrics.generated_rejected = slate_saturating_increment(out.metrics.generated_rejected);
        retire(out, preset::midi_group_all);
    }
}

void MidiTransmit::retire_generated() {
    for (auto& out : outputs_)
        if (out.config.generated) retire(out, preset::midi_group_all);
}

bool MidiTransmit::take_generated(Output& out, uint32_t now, bool realtime_only) {
    const auto* head = out.generated.front();
    if (!head || newer(head->completed_us, now) || (realtime_only && head->bytes[0] < SLATE_MIDI_CLOCK)) return false;
    (void)out.generated.try_pop(out.current);
    const uint32_t late_us = now - out.current.completed_us;
    maximum(out.metrics.max_generated_late_us, late_us);
    if (late_us > generated_late_limit_us)
        out.metrics.generated_late = slate_saturating_increment(out.metrics.generated_late);
    out.current.completed_us = 0;
    return true;
}

void MidiTransmit::observe(Output& out, const Message& message) {
    const auto status = message.bytes[0];
    const auto data = message.bytes[1], value = message.bytes[data_msb_index];
    const auto channel = status & SLATE_MIDI_CHANNEL_MASK;
    const auto bit = static_cast<uint16_t>(UINT16_C(1) << channel);
    if (status == SLATE_MIDI_SYSTEM_RESET) {
        out.pedal = out.sustained = out.bends = 0;
        out.transport = false;
        std::memset(out.keys, 0, sizeof(out.keys));
    } else if (status == SLATE_MIDI_START || status == SLATE_MIDI_CONTINUE) out.transport = true;
    else if (status == SLATE_MIDI_STOP) out.transport = false;
    else if (message.group == notes) {
        auto& word = out.keys[channel][data / note_word_bits];
        const auto key = UINT32_C(1) << (data % note_word_bits);
        if ((status & SLATE_MIDI_FAMILY_MASK) == SLATE_MIDI_NOTE_ON && value != 0) word |= key;
        else {
            if ((word & key) && (out.pedal & bit)) out.sustained |= bit;
            word &= ~key;
        }
    } else if (message.group == bend) {
        if (data == 0 && value == bend_center_msb) out.bends &= ~bit;
        else out.bends |= bit;
    } else if (message.group == sustain || message.group == cc) {
        if (data == SLATE_MIDI_CC_SUSTAIN && value >= SLATE_MIDI_CC64_PRESSED_VALUE) out.pedal |= bit;
        if (data == SLATE_MIDI_CC_SUSTAIN || data == SLATE_MIDI_CC_RESET_ALL_CONTROLLERS) {
            if (data == SLATE_MIDI_CC_RESET_ALL_CONTROLLERS) out.bends &= ~bit;
            if (data != SLATE_MIDI_CC_SUSTAIN || value < SLATE_MIDI_CC64_PRESSED_VALUE) {
                out.pedal &= ~bit;
                out.sustained &= ~bit;
            }
        }
        if (data == SLATE_MIDI_CC_ALL_SOUND_OFF || data == SLATE_MIDI_CC_ALL_NOTES_OFF) {
            if (data == SLATE_MIDI_CC_ALL_SOUND_OFF) out.sustained &= ~bit;
            else if (out.pedal & bit)
                for (auto word : out.keys[channel]) if (word) out.sustained |= bit;
            std::memset(out.keys[channel], 0, sizeof(out.keys[channel]));
        }
    }
}

void MidiTransmit::select(Output& out, uint32_t now) {
    if (out.current.length) return;
    if (recovering(out)) {
        auto* mask = out.cleanup_pedal ? &out.cleanup_pedal : out.cleanup_notes ? &out.cleanup_notes : &out.cleanup_bends;
        if (!*mask) {
            out.cleanup_stop = false;
            out.current = {0, midi_group_bit(Group::transport), {SLATE_MIDI_STOP}, 1, false};
            return;
        }
        const auto channel = __builtin_ctz(*mask);
        *mask &= ~(UINT16_C(1) << channel);
        if (mask == &out.cleanup_bends)
            out.current = {0, bend, {static_cast<uint8_t>(SLATE_MIDI_PITCH | channel), 0, bend_center_msb}, SLATE_MIDI_USB_PAYLOAD_BYTES, false};
        else {
            const bool pedal = mask == &out.cleanup_pedal;
            out.current = {0, pedal ? sustain : cc, {static_cast<uint8_t>(SLATE_MIDI_CONTROL | channel),
                static_cast<uint8_t>(pedal ? SLATE_MIDI_CC_SUSTAIN : SLATE_MIDI_CC_ALL_SOUND_OFF), 0}, SLATE_MIDI_USB_PAYLOAD_BYTES, false};
        }
        return;
    }
    if (take_generated(out, now, false)) return;
    // A filtered channel-mode closure resolves against the state produced by earlier FIFO entries.
    while (out.queue.try_pop(out.current)) {
        if (!out.current.closure) return;
        const auto channel = out.current.bytes[0] & SLATE_MIDI_CHANNEL_MASK;
        const auto bit = UINT16_C(1) << channel;
        const auto controller = out.current.bytes[1];
        if (controller == SLATE_MIDI_CC_RESET_ALL_CONTROLLERS) {
            if (out.bends & bit) out.cleanup_bends |= bit;
            if (out.pedal & bit) {
                out.current.bytes[1] = SLATE_MIDI_CC_SUSTAIN;
                out.current.bytes[data_msb_index] = 0;
                out.current.group = sustain;
                return;
            }
            if (out.cleanup_bends & bit) {
                out.cleanup_bends &= ~bit;
                out.current = {out.current.completed_us, bend,
                    {static_cast<uint8_t>(SLATE_MIDI_PITCH | channel), 0, bend_center_msb},
                    SLATE_MIDI_USB_PAYLOAD_BYTES, true};
                return;
            }
            out.current = {};
            continue;
        }
        if (controller == SLATE_MIDI_CC_ALL_SOUND_OFF && (out.sustained & bit)) return;
        for (auto word : out.keys[channel]) if (word) return;
        out.current = {};
    }
}

int MidiTransmit::send(Output& out, slate_midi_port port, Message& message, uint32_t now) {
    const auto status = message.bytes[0];
    if (port == SLATE_MIDI_USB) {
        uint8_t cin = message.length;
        if (status < SLATE_MIDI_SYSEX_START) cin = status >> status_family_shift;
        else if (status >= SLATE_MIDI_CLOCK) cin = SLATE_MIDI_USB_SINGLE_BYTE;
        else if (message.length == 1) cin = SLATE_MIDI_USB_SYSEX_END_ONE;
        const uint8_t packet[SLATE_MIDI_USB_PACKET_BYTES]{cin, status, message.bytes[1], message.bytes[data_msb_index]};
        const int result = slate_platform_usb_midi_write(packet, sizeof(packet), out.usb_epoch);
        if (result <= 0) return result;
    } else if (!slate_platform_din_tx_byte(message.bytes[out.cursor])) return 0;
    if (out.cursor == 0) {
        observe(out, message);
        if (message.completed_us) maximum(out.metrics.max_arm_us, now - message.completed_us);
    }
    return port == SLATE_MIDI_USB || ++out.cursor == message.length ? 1 : 0;
}

bool MidiTransmit::submit(slate_midi_port port, uint8_t cable, uint32_t generation, uint16_t group, uint32_t now,
                          const uint8_t* wire, uint16_t size) {
    if (reply_.size || size == 0 || size > sizeof(reply_.wire) || cable > SLATE_MIDI_USB_CABLE_EDITOR ||
        (port == SLATE_MIDI_DIN && cable != SLATE_MIDI_USB_CABLE_MUSICAL) ||
        (port == SLATE_MIDI_USB && !synchronize_usb(outputs_[port]))) return false;
    std::memcpy(reply_.wire, wire, size);
    reply_.generation = generation;
    reply_.started = now;
    reply_.group = group;
    reply_.size = size;
    reply_.cursor = 0;
    reply_.port = port;
    reply_.cable = cable;
    reply_.abort = false;
    return true;
}

void MidiTransmit::service_reply(Output& out, slate_midi_port port, uint32_t now) {
    if (reply_.abort && reply_.cursor == 0) {
        reply_.size = 0;
        ++out.metrics.aborted;
        return;
    }
    if (port == SLATE_MIDI_DIN) {
        const uint8_t byte = reply_.abort ? static_cast<uint8_t>(SLATE_MIDI_SYSEX_END) : reply_.wire[reply_.cursor];
        if (!slate_platform_din_tx_byte(byte)) return;
        ++reply_.cursor;
    } else {
        uint8_t packet[SLATE_USB_BULK_MAX_PACKET_BYTES]{};
        uint32_t bytes = 0;
        auto cursor = reply_.cursor;
        while (bytes < sizeof(packet) && cursor < reply_.size) {
            const auto remaining = reply_.size - cursor;
            const uint8_t count = reply_.abort ? 1 : remaining < static_cast<int>(SLATE_MIDI_USB_PAYLOAD_BYTES) ?
                remaining : SLATE_MIDI_USB_PAYLOAD_BYTES;
            const uint8_t cin = reply_.abort || cursor + count == reply_.size ?
                SLATE_MIDI_USB_SYSEX_CONTINUE + count : static_cast<uint8_t>(SLATE_MIDI_USB_SYSEX_CONTINUE);
            packet[bytes] = static_cast<uint8_t>((reply_.cable << SLATE_MIDI_USB_CABLE_SHIFT) | cin);
            for (uint8_t index = 0; index < count; ++index)
                packet[bytes + 1 + index] = reply_.abort ? static_cast<uint8_t>(SLATE_MIDI_SYSEX_END) : reply_.wire[cursor++];
            bytes += SLATE_MIDI_USB_PACKET_BYTES;
            if (reply_.abort) break;
        }
        const auto result = slate_platform_usb_midi_write(packet, bytes, out.usb_epoch);
        if (result < 0 || (result == 0 && elapsed(now, reply_.started, tx_timeout_us))) {
            reply_.size = 0;
            ++out.metrics.aborted;
            return;
        }
        if (result == 0) return;
        reply_.cursor = cursor;
    }
    if (reply_.abort) ++out.metrics.aborted;
    if (reply_.abort || reply_.cursor == reply_.size) reply_.size = 0;
}

void MidiTransmit::service_output(slate_midi_port port, MidiService& midi, uint32_t now) {
    auto& out = outputs_[port];
    if (port == SLATE_MIDI_USB && !synchronize_usb(out)) return;
    if (out.config.thru_source != no_source && out.source_seen) {
        const auto source = static_cast<slate_midi_port>(out.config.thru_source - source_base);
        if (!midi_capture_generation_current(midi, source, out.source_generation) ||
            !slate_midi_capture_rx_enabled(source)) {
            retire(out, preset::midi_group_all);
            out.source_seen = false;
        }
    }
    if (out.last_service) maximum(out.metrics.max_gap_us, now - out.last_service);
    out.last_service = now;
    if (out.source_fenced && elapsed(now, out.source_since, tx_timeout_us)) out.source_fenced = false;
    for (auto bits = out.fenced_groups; bits; bits &= bits - 1)
        if (elapsed(now, out.group_since[__builtin_ctz(bits)], tx_timeout_us)) out.fenced_groups &= ~(bits & -bits);
    if (reply_.size && reply_.port == port) {
        const auto* queued = out.queue.front();
        if (!midi_capture_generation_current(midi, port, reply_.generation) ||
            (reply_.group && (!slate_midi_capture_rx_enabled(port) || !allows(port, reply_.group) ||
             (midi.rx_groups(port) & reply_.group) == 0)) || elapsed(now, reply_.started, tx_timeout_us))
            reply_.abort = true;
        // A cable 0 SysEx frame is contiguous on its cable; cable 1 packets interleave with cable 0 traffic.
        const bool exclusive = reply_.cursor && reply_.cable == SLATE_MIDI_USB_CABLE_MUSICAL;
        if (exclusive && (recovering(out) || (queued && elapsed(now, queued->completed_us, protected_wait_us))))
            reply_.abort = true;
        if (exclusive) {
            if (port == SLATE_MIDI_DIN && !out.current.length && !reply_.abort && !take_generated(out, now, true) &&
                queued && queued->bytes[0] >= SLATE_MIDI_CLOCK)
                (void)out.queue.try_pop(out.current);
            if (!out.current.length) return service_reply(out, port, now);
        }
    }
    select(out, now);
    if (out.current.length) {
        if (out.cursor == 0 && out.current.completed_us && elapsed(now, out.current.completed_us, tx_timeout_us)) {
            retire(out, preset::midi_group_all);
            out.metrics.rejected = slate_saturating_increment(out.metrics.rejected);
            return;
        }
        if (send(out, port, out.current, now) != 0) { out.current = {}; out.cursor = 0; }
    } else if (reply_.size && reply_.port == port) service_reply(out, port, now);
}

void MidiTransmit::service(MidiService& midi, uint32_t now) {
    service_output(SLATE_MIDI_DIN, midi, now);
    service_output(SLATE_MIDI_USB, midi, now);
}
}
