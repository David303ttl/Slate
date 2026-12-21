/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MIDI_EDIT_DISPATCHER_H
#define SLATE_MIDI_EDIT_DISPATCHER_H

#include "instrument_limits.h"
#include "midi_service.h"
#include "parameters.h"
#include "acid_pattern.h"

namespace slate {
constexpr uint32_t midi_edit_target_capacity = 16;
constexpr uint8_t midi_performance_edit_capacity = 4;

struct MidiEditRoute {
    uint8_t timbre;
    uint8_t engine_mask;
    uint8_t receive_channel;
    uint32_t binding_generation;
    uint32_t route_generation;
    uint32_t phrase_identity{};
};

enum class MidiEditKind : uint8_t { cc, cc_pair, nrpn };
using MidiAcidSlotIdentityCapture = bool (*)(void*, uint8_t, uint8_t, AcidSlotIdentity&);

struct MidiEditTarget {
    slate_midi_event source;
    slate_parameter_value value;
    uint32_t parameter;
    uint32_t binding_generation;
    uint32_t route_generation;
    uint16_t address;
    uint16_t index;
    uint16_t wire;
    uint8_t wire_bits;
    uint8_t timbre;
    uint8_t engine_mask;
    uint8_t controller;
    uint8_t high_controller;
    MidiEditKind kind;
};

struct MidiEditMetrics {
    uint32_t pending;
    uint32_t high_water;
    uint32_t dropped;
};

struct MidiPerformanceEdit {
    struct Target {
        uint32_t binding_generation;
        uint32_t route_generation;
        uint32_t phrase_identity;
        AcidSlotIdentity acid_slot;
    };
    slate_midi_event source;
    Target targets[voice_allocation_timbre_count];
    slate_parameter_value value;
    uint32_t parameter;
    uint16_t index;
    uint8_t target_mask;
};

class MidiEditDispatcher {
public:
    bool accept(const slate_midi_event& event, const MidiEditRoute* routes,
                uint8_t route_count, uint32_t channel_generation,
                void* owner_context = nullptr, MidiAcidSlotIdentityCapture capture_acid_slot = nullptr);
    void synchronize_source(slate_midi_port port, uint32_t generation);
    void reset_source(slate_midi_port port, uint32_t generation);
    void retire_groups(slate_midi_port port, uint16_t disabled);
    void fence_channel(uint8_t channel);
    bool take_next(MidiEditTarget& target, const MidiEditRoute* routes,
                   uint8_t route_count);
    MidiEditMetrics metrics() const;
    MidiEditMetrics performance_metrics() const { return performance_metrics_; }
    bool has_performance_edits() const { return performance_metrics_.pending != 0; }
    // Any other channel message between the two halves of a CC pair discards the first half.
    void interrupt_pair(uint8_t port, uint8_t channel) {
        if (port < SLATE_MIDI_PORT_COUNT && channel < SLATE_MIDI_CHANNEL_COUNT) pairs_[port][channel] = {};
    }
    void retire_performance_edits(const MidiInputBoundary& boundary);
    uint8_t next_performance_edit(const MidiBlockWindow& window) const;
    const MidiPerformanceEdit& performance_edit(uint8_t index) const { return performance_[index]; }
    void remove_performance_edit(uint8_t index);

private:
    struct NrpnState {
        uint16_t address;
        uint32_t parameter;
        uint16_t index;
        uint8_t pending_msb;
        uint8_t pending_lsb;
        uint8_t data_msb;
        bool pending_msb_valid;
        bool pending_lsb_valid;
        bool selection_valid;
        bool data_msb_valid;
    };

    struct PairLatch { uint8_t controller, high; };
    BoundedQueue<MidiEditTarget, midi_edit_target_capacity> pending_{};
    MidiPerformanceEdit performance_[midi_performance_edit_capacity]{};
    MidiEditMetrics performance_metrics_{};
    NrpnState nrpn_[SLATE_MIDI_PORT_COUNT][SLATE_MIDI_CHANNEL_COUNT]{};
    PairLatch pairs_[SLATE_MIDI_PORT_COUNT][SLATE_MIDI_CHANNEL_COUNT]{};
    uint32_t source_generations_[SLATE_MIDI_PORT_COUNT]{};
    bool source_generation_valid_[SLATE_MIDI_PORT_COUNT]{};
    uint32_t channel_generations_[SLATE_MIDI_CHANNEL_COUNT]{};
    bool channel_generation_valid_[SLATE_MIDI_CHANNEL_COUNT]{};
    uint32_t high_water_{};
    uint32_t dropped_{};

    void clear_channel(slate_midi_port port, uint8_t channel);
    void clear_source_edits(slate_midi_port port, uint32_t generation, bool retain_generation,
                            uint16_t groups);
    void synchronize_channel(uint8_t channel, uint32_t generation);
    bool select_address(NrpnState& state, uint16_t address);
    bool enqueue_targets(const MidiEditTarget* targets, uint8_t count);
    bool enqueue_cc(const slate_midi_event& event, const MidiEditRoute* routes,
                    uint8_t route_count, uint8_t controller, uint8_t wire, PairLatch latch);
    bool enqueue_nrpn(const slate_midi_event& event, const MidiEditRoute* routes,
                      uint8_t route_count, uint16_t wire, uint8_t wire_bits,
                      void* owner_context, MidiAcidSlotIdentityCapture capture_acid_slot);
    void enqueue_performance(const slate_midi_event& event, const MidiEditRoute* routes,
                             uint8_t route_count, const NrpnState& state, slate_parameter_value value,
                             void* owner_context, MidiAcidSlotIdentityCapture capture_acid_slot);
    bool target_current(const MidiEditTarget& target, const MidiEditRoute* routes,
                        uint8_t route_count) const;
};
}
#endif
