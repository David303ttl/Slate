/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DIRECT_MIDI_OWNER_H
#define SLATE_DIRECT_MIDI_OWNER_H

#include <array>
#include <cstdint>
#include "midi_service.h"
#include "shared_pitch.h"
#include "modulation_controllers.h"

namespace slate {
constexpr uint8_t direct_held_note_capacity = 16;
constexpr uint8_t direct_midi_timbre_count = shared_pitch_timbre_count;
constexpr uint8_t no_direct_note_index = UINT8_MAX;
constexpr uint16_t midi_pitch_bend_minimum = 0;
constexpr uint16_t midi_pitch_bend_center = UINT16_C(8192);
constexpr uint16_t midi_pitch_bend_maximum = UINT16_C(16383);
constexpr float midi_controller_full_scale = static_cast<float>(SLATE_MIDI_DATA_MASK);
static_assert(SLATE_MIDI_PORT_COUNT == SLATE_MIDI_USB - SLATE_MIDI_DIN + 1,
              "direct sustain is owned by DIN and USB");

struct PitchBendValue {
    float normalized;
    uint32_t generation;
    uint16_t raw;
    uint8_t port;
    bool sourced;
};

struct DirectInputSelection {
    bool valid;
    uint8_t note_index;
    uint8_t port;
    uint8_t raw_key;
    uint8_t velocity;
};

struct DirectInputTransition {
    bool selection_changed;
    bool retrigger;
    bool receive_channel_changed;
    DirectInputSelection selection;
};

struct DirectInputEventResult {
    DirectInputTransition timbres[direct_midi_timbre_count];
};

struct DirectInputMetrics {
    uint8_t held_count;
    bool has_selection;
    uint8_t selected_note_index;
    uint8_t selected_raw_key;
    uint32_t rejection_count;
    uint32_t input_loss_count;
};

class DirectMidiInputOwner {
public:
    void initialize();
    bool set_receive_channel(uint8_t timbre_id, uint8_t channel,
                             DirectInputTransition& transition);
    uint8_t receive_channel(uint8_t timbre_id) const;
    uint32_t receive_route_generation(uint8_t timbre_id) const {
        return timbre_id < direct_midi_timbre_count ? timbres_[timbre_id].route_generation : 0;
    }
    uint32_t receive_channel_generation(uint8_t channel) const {
        return channel < SLATE_MIDI_CHANNEL_COUNT ? channel_generations_[channel] : 0;
    }
    void record_admission_rejection(uint8_t timbre_id);
    std::array<float, direct_midi_timbre_count> adopt_expression();
    const std::array<ModulationControllers, direct_midi_timbre_count>& adopted_controllers() const {
        return active_controllers_;
    }
    PitchBendValue pitch_bend(uint8_t timbre_id) const;
    bool set_assigned_cc(uint8_t slot, uint8_t controller);
    uint8_t assigned_cc(uint8_t slot) const {
        return slot < modulation_assigned_cc_count ? assigned_ccs_[slot] : UINT8_MAX;
    }
    void set_engine_mask(uint8_t timbre_id, uint8_t engine_mask) {
        if (timbre_id < direct_midi_timbre_count) timbres_[timbre_id].engine_mask = engine_mask;
    }
    DirectInputEventResult accept(const slate_midi_event& event,
                                  uint64_t extended_capture_us,
                                  uint8_t blocked_note_on_timbre = direct_midi_timbre_count,
                                  uint8_t fenced_timbres = 0);
    bool accepts_capture(uint8_t timbre, uint64_t capture_us) const {
        return capture_us >= timbres_[timbre].input_from_us;
    }
    DirectInputEventResult recover_port(uint8_t port);
    DirectInputEventResult retire_groups(uint8_t port, uint16_t disabled);
    void clear_performance_input();
    void clear_note_input(uint8_t timbre_id);
    void fence_input(uint8_t timbre, uint64_t capture_boundary_us);
    DirectInputSelection selected_note(uint8_t timbre_id) const;
    DirectInputSelection selected_physical_note(uint8_t timbre_id) const;
    DirectInputMetrics metrics(uint8_t timbre_id) const;
    bool selected_source_matches(uint8_t timbre_id, uint8_t port, uint8_t raw_key) const;

private:
    struct HeldNote {
        uint8_t port;
        uint8_t raw_key;
        uint8_t velocity;
        bool physically_down;
    };
    /* Latest capture wins across ports; equal captures resolve by acceptance order. */
    struct InputOrder {
        uint64_t capture_us;
        uint64_t acceptance_sequence;
        bool valid;
        bool admit(uint64_t capture, uint64_t sequence);
    };
    struct ControllerInput {
        float value;
        uint8_t port;
        bool sourced;
        InputOrder order;
    };
    struct TimbreState {
        HeldNote notes[direct_held_note_capacity];
        bool sustain_down[SLATE_MIDI_PORT_COUNT];
        uint32_t rejection_count;
        uint32_t input_loss_count;
        uint32_t route_generation;
        uint8_t held_count;
        uint8_t receive_channel;
        uint8_t engine_mask;
        PitchBendValue active_pitch_bend;
        PitchBendValue pending_pitch_bend;
        InputOrder pitch_bend_order;
        ControllerInput pending_controllers[modulation_controller_count];
        uint64_t input_from_us;
    };

    static int find_note(const TimbreState& state, uint8_t port, uint8_t raw_key);
    static bool effective_sustain(const TimbreState& state);
    static void remove_note(TimbreState& state, uint8_t note_index);
    static void compact_notes(TimbreState& state, uint8_t excluded_port);
    DirectInputEventResult retire_port(uint8_t port, uint16_t groups, bool input_lost);
    static PitchBendValue centered_pitch_bend();
    static float normalize_pitch_bend(uint16_t raw);
    static void clear_expression(TimbreState& state);
    static void accept_controller(TimbreState& state, uint8_t source, uint8_t value,
                                  const slate_midi_event& event, uint64_t extended_capture_us);
    static DirectInputSelection selection(const TimbreState& state);
    static DirectInputSelection physical_selection(const TimbreState& state);
    static DirectInputTransition transition(const DirectInputSelection& before,
                                            const DirectInputSelection& after,
                                            bool retrigger = false,
                                            bool receive_channel_changed = false);
    void accept_for_timbre(TimbreState& state, const slate_midi_event& event,
                           uint64_t extended_capture_us, DirectInputTransition& result);

    TimbreState timbres_[direct_midi_timbre_count];
    std::array<ModulationControllers, direct_midi_timbre_count> active_controllers_;
    uint8_t assigned_ccs_[modulation_assigned_cc_count];
    uint32_t channel_generations_[SLATE_MIDI_CHANNEL_COUNT];
};
}
#endif
