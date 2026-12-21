/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "direct_midi_owner.h"
#include "saturating_counter.h"
#include "parameters.h"
#include "preset_bindings.h"

namespace {
constexpr uint8_t default_receive_channels[slate::direct_midi_timbre_count] = {
    SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL_DEFAULT_A - 1, SLATE_PARAMETER_MIDI_RECEIVE_CHANNEL_DEFAULT_B - 1};
constexpr uint8_t default_assigned_cc_choices[slate::modulation_assigned_cc_count] = {
    SLATE_PARAMETER_MIDI_SOURCE_CC_A_DEFAULT_STARTUP, SLATE_PARAMETER_MIDI_SOURCE_CC_B_DEFAULT_STARTUP,
    SLATE_PARAMETER_MIDI_SOURCE_CC_C_DEFAULT_STARTUP, SLATE_PARAMETER_MIDI_SOURCE_CC_D_DEFAULT_STARTUP};

constexpr uint8_t assigned_cc_source(uint8_t slot) {
    return static_cast<uint8_t>(SLATE_MODULATION_SOURCE_ASSIGNED_CC_A + slot);
}

bool controller_feeds_modulation_source(uint8_t controller) {
    return slate_parameter_cc_eligible_modulation(controller);
}

bool controller_bound(uint8_t engine_mask, uint8_t controller) {
    if (slate_parameter_cc_binding(engine_mask, controller) != SLATE_PARAMETER_COUNT) return true;
    for (const auto& pair : slate_parameter_cc_pairs)
        if ((pair.engine_mask & engine_mask) != 0 && (pair.high_cc == controller || pair.low_cc == controller))
            return true;
    return false;
}
}

bool slate::DirectMidiInputOwner::InputOrder::admit(uint64_t capture, uint64_t sequence) {
    if (valid && capture < capture_us) return false;
    if (valid && capture == capture_us && sequence <= acceptance_sequence) return false;
    capture_us = capture;
    acceptance_sequence = sequence;
    valid = true;
    return true;
}

void slate::DirectMidiInputOwner::initialize() {
    for (auto& timbre : timbres_) timbre = {};
    for (auto& generation : channel_generations_) generation = 0;
    for (auto& controllers : active_controllers_) controllers = {};
    for (uint8_t slot = 0; slot < modulation_assigned_cc_count; ++slot)
        assigned_ccs_[slot] = slate_modulation_eligible_ccs[default_assigned_cc_choices[slot]];
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        timbres_[timbre].receive_channel = default_receive_channels[timbre];
        timbres_[timbre].active_pitch_bend = centered_pitch_bend();
        timbres_[timbre].pending_pitch_bend = centered_pitch_bend();
    }
}

bool slate::DirectMidiInputOwner::set_receive_channel(
    uint8_t timbre_id, uint8_t channel, DirectInputTransition& output) {
    if (timbre_id >= direct_midi_timbre_count || channel >= SLATE_MIDI_CHANNEL_COUNT) return false;
    auto& state = timbres_[timbre_id];
    output = {};
    if (state.receive_channel == channel) return true;
    if (state.route_generation == UINT32_MAX || channel_generations_[state.receive_channel] == UINT32_MAX ||
        channel_generations_[channel] == UINT32_MAX) return false;

    const DirectInputSelection before = selection(state);
    clear_note_input(timbre_id);
    clear_expression(state);
    ++state.route_generation;
    ++channel_generations_[state.receive_channel];
    ++channel_generations_[channel];
    state.receive_channel = channel;
    output = transition(before, selection(state), false, true);
    return true;
}

uint8_t slate::DirectMidiInputOwner::receive_channel(uint8_t timbre_id) const {
    return timbre_id < direct_midi_timbre_count ? timbres_[timbre_id].receive_channel : UINT8_MAX;
}

void slate::DirectMidiInputOwner::record_admission_rejection(uint8_t timbre_id) {
    if (timbre_id < direct_midi_timbre_count)
        timbres_[timbre_id].rejection_count = slate_saturating_increment(
            timbres_[timbre_id].rejection_count);
}

slate::PitchBendValue slate::DirectMidiInputOwner::centered_pitch_bend() {
    return {normalized_pitch_bend_center, 0, midi_pitch_bend_center, 0, false};
}

float slate::DirectMidiInputOwner::normalize_pitch_bend(uint16_t raw) {
    if (raw == midi_pitch_bend_center) return normalized_pitch_bend_center;
    if (raw < midi_pitch_bend_center)
        return -static_cast<float>(midi_pitch_bend_center - raw) /
               static_cast<float>(midi_pitch_bend_center);
    return static_cast<float>(raw - midi_pitch_bend_center) /
           static_cast<float>(midi_pitch_bend_maximum - midi_pitch_bend_center);
}

std::array<float, slate::direct_midi_timbre_count> slate::DirectMidiInputOwner::adopt_expression() {
    std::array<float, direct_midi_timbre_count> bends;
    for (uint8_t index = 0; index < direct_midi_timbre_count; ++index) {
        auto& timbre = timbres_[index];
        timbre.active_pitch_bend = timbre.pending_pitch_bend;
        bends[index] = timbre.active_pitch_bend.normalized;
        for (uint8_t controller = 0; controller < modulation_controller_count; ++controller)
            active_controllers_[index].values[controller] = timbre.pending_controllers[controller].value;
    }
    return bends;
}

bool slate::DirectMidiInputOwner::set_assigned_cc(uint8_t slot, uint8_t controller) {
    if (slot >= modulation_assigned_cc_count || !slate_parameter_cc_eligible_modulation(controller)) return false;
    if (assigned_ccs_[slot] == controller) return true;
    assigned_ccs_[slot] = controller;
    const uint8_t index = modulation_controller_index(assigned_cc_source(slot));
    for (auto& timbre : timbres_) timbre.pending_controllers[index] = {};
    return true;
}

void slate::DirectMidiInputOwner::clear_expression(TimbreState& state) {
    state.pending_pitch_bend = centered_pitch_bend();
    state.pitch_bend_order = {};
    for (auto& controller : state.pending_controllers) controller = {};
}

void slate::DirectMidiInputOwner::accept_controller(TimbreState& state, uint8_t source, uint8_t value,
                                                     const slate_midi_event& event,
                                                     uint64_t extended_capture_us) {
    auto& input = state.pending_controllers[modulation_controller_index(source)];
    if (!input.order.admit(extended_capture_us, event.acceptance_sequence)) return;
    input.value = static_cast<float>(value) / midi_controller_full_scale;
    input.port = event.port;
    input.sourced = true;
}

slate::PitchBendValue slate::DirectMidiInputOwner::pitch_bend(uint8_t timbre_id) const {
    return timbre_id < direct_midi_timbre_count
        ? timbres_[timbre_id].active_pitch_bend : centered_pitch_bend();
}

int slate::DirectMidiInputOwner::find_note(const TimbreState& state, uint8_t port,
                                           uint8_t raw_key) {
    for (uint8_t index = 0; index < state.held_count; ++index) {
        const auto& note = state.notes[index];
        if (note.port == port && note.raw_key == raw_key) return index;
    }
    return -1;
}

bool slate::DirectMidiInputOwner::effective_sustain(const TimbreState& state) {
    for (const bool pedal : state.sustain_down)
        if (pedal) return true;
    return false;
}

void slate::DirectMidiInputOwner::remove_note(TimbreState& state, uint8_t note_index) {
    if (note_index >= state.held_count) return;
    for (uint8_t index = note_index; index + 1 < state.held_count; ++index)
        state.notes[index] = state.notes[index + 1];
    --state.held_count;
    state.notes[state.held_count] = {};
}

void slate::DirectMidiInputOwner::compact_notes(TimbreState& state, uint8_t excluded_port) {
    const bool retain_released = effective_sustain(state);
    if (retain_released && excluded_port == SLATE_MIDI_PORT_COUNT) return;
    uint8_t retained = 0;
    for (uint8_t index = 0; index < state.held_count; ++index) {
        const auto& note = state.notes[index];
        if (note.port == excluded_port || (!note.physically_down && !retain_released)) continue;
        if (retained != index) state.notes[retained] = note;
        ++retained;
    }
    for (uint8_t index = retained; index < state.held_count; ++index) state.notes[index] = {};
    state.held_count = retained;
}

slate::DirectInputEventResult slate::DirectMidiInputOwner::recover_port(uint8_t port) {
    return retire_port(port, preset::midi_group_all, true);
}

slate::DirectInputEventResult slate::DirectMidiInputOwner::retire_groups(uint8_t port, uint16_t disabled) {
    return retire_port(port, disabled, false);
}

slate::DirectInputEventResult slate::DirectMidiInputOwner::retire_port(uint8_t port, uint16_t groups,
                                                                     bool input_lost) {
    using Group = preset::MidiGroup;
    DirectInputEventResult result{};
    if (port >= SLATE_MIDI_PORT_COUNT) return result;
    const bool notes = (groups & midi_group_bit(Group::notes)) != 0;
    const bool sustain = (groups & midi_group_bit(Group::sustain)) != 0;
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        auto& state = timbres_[timbre];
        const auto before = selection(state);
        const bool pending_bend = state.pending_pitch_bend.sourced && state.pending_pitch_bend.port == port;
        if (input_lost) {
            bool had_input = pending_bend || state.sustain_down[port] ||
                (state.active_pitch_bend.sourced && state.active_pitch_bend.port == port);
            for (const auto& controller : state.pending_controllers)
                had_input = had_input || (controller.sourced && controller.port == port);
            for (uint8_t index = 0; index < state.held_count; ++index)
                had_input = had_input || state.notes[index].port == port;
            if (had_input) state.input_loss_count = slate_saturating_increment(state.input_loss_count);
        }
        if (sustain) state.sustain_down[port] = false;
        if (notes || sustain) compact_notes(state, notes ? port : SLATE_MIDI_PORT_COUNT);
        if ((groups & midi_group_bit(Group::bend)) != 0 && pending_bend)
            state.pending_pitch_bend = centered_pitch_bend();
        for (uint8_t index = 0; index < modulation_controller_count; ++index) {
            auto& controller = state.pending_controllers[index];
            const auto group = index == modulation_controller_index(SLATE_MODULATION_SOURCE_CHANNEL_PRESSURE)
                ? Group::pressure : Group::cc;
            if ((groups & midi_group_bit(group)) != 0 && controller.sourced && controller.port == port) {
                controller.value = modulation_controller_rest;
                controller.sourced = false;
            }
        }
        result.timbres[timbre] = transition(before, selection(state));
    }
    return result;
}

slate::DirectInputSelection slate::DirectMidiInputOwner::selection(
    const TimbreState& state) {
    if (state.held_count == 0) {
        DirectInputSelection selected{};
        selected.note_index = no_direct_note_index;
        return selected;
    }
    const uint8_t selected_index = static_cast<uint8_t>(state.held_count - 1);
    const auto& note = state.notes[selected_index];
    return {true, selected_index, note.port, note.raw_key, note.velocity};
}

slate::DirectInputSelection slate::DirectMidiInputOwner::physical_selection(
    const TimbreState& state) {
    for (uint8_t remaining = state.held_count; remaining != 0; --remaining) {
        const uint8_t index = static_cast<uint8_t>(remaining - 1);
        const auto& note = state.notes[index];
        if (note.physically_down)
            return {true, index, note.port, note.raw_key, note.velocity};
    }
    DirectInputSelection selected{};
    selected.note_index = no_direct_note_index;
    return selected;
}

slate::DirectInputTransition slate::DirectMidiInputOwner::transition(
    const DirectInputSelection& before, const DirectInputSelection& after,
    bool retrigger, bool receive_channel_changed) {
    const bool selection_changed = before.valid != after.valid ||
        (before.valid && after.valid &&
         (before.port != after.port || before.raw_key != after.raw_key));
    return {selection_changed, retrigger, receive_channel_changed, after};
}

void slate::DirectMidiInputOwner::accept_for_timbre(
    TimbreState& state, const slate_midi_event& event,
    uint64_t extended_capture_us,
    DirectInputTransition& output) {
    if (event.channel != state.receive_channel) return;
    if (event.kind == SLATE_MIDI_PITCH) {
        if (event.payload > midi_pitch_bend_maximum) return;
        if (!state.pitch_bend_order.admit(extended_capture_us, event.acceptance_sequence)) return;
        const uint16_t raw = event.payload;
        state.pending_pitch_bend = {
            normalize_pitch_bend(raw), event.generation, raw, event.port, true};
        return;
    }
    if (event.kind == SLATE_MIDI_PRESSURE) {
        if (event.payload > SLATE_MIDI_DATA_MASK) return;
        accept_controller(state, SLATE_MODULATION_SOURCE_CHANNEL_PRESSURE,
                          static_cast<uint8_t>(event.payload), event, extended_capture_us);
        return;
    }
    const uint8_t raw_key = static_cast<uint8_t>(event.payload & SLATE_MIDI_DATA_MASK);
    const uint8_t value = static_cast<uint8_t>(event.payload >> SLATE_MIDI_DATA_BITS);
    const bool note_on = event.kind == SLATE_MIDI_NOTE_ON && value != 0;
    const bool note_off = event.kind == SLATE_MIDI_NOTE_OFF ||
                          (event.kind == SLATE_MIDI_NOTE_ON && value == 0);

    if (note_on) {
        if (raw_key > midi_key_max) return;
        const DirectInputSelection before = selection(state);
        const int existing_index = find_note(state, event.port, raw_key);
        if (existing_index >= 0) {
            remove_note(state, static_cast<uint8_t>(existing_index));
        } else if (state.held_count == direct_held_note_capacity) {
            remove_note(state, 0);
        }
        const uint8_t new_index = state.held_count;
        state.notes[new_index] = {event.port, raw_key, value, true};
        ++state.held_count;
        output = transition(before, selection(state), true);
        return;
    }

    if (note_off) {
        if (raw_key > midi_key_max) return;
        const int found = find_note(state, event.port, raw_key);
        if (found < 0) return;
        if (!state.notes[found].physically_down) return;
        const DirectInputSelection before = selection(state);
        const uint8_t note_index = static_cast<uint8_t>(found);
        if (effective_sustain(state)) {
            state.notes[note_index].physically_down = false;
        } else {
            remove_note(state, note_index);
        }
        output = transition(before, selection(state));
        return;
    }

    if (event.kind != SLATE_MIDI_CONTROL) return;
    if (raw_key == SLATE_MIDI_CC_ALL_NOTES_OFF) {
        const DirectInputSelection before = selection(state);
        for (uint8_t index = 0; index < state.held_count; ++index)
            if (state.notes[index].port == event.port) state.notes[index].physically_down = false;
        compact_notes(state, SLATE_MIDI_PORT_COUNT);
        output = transition(before, selection(state));
        return;
    }
    if (raw_key == SLATE_MIDI_CC_ALL_SOUND_OFF) {
        const DirectInputSelection before = selection(state);
        compact_notes(state, event.port);
        output = transition(before, selection(state));
        return;
    }
    if (raw_key != SLATE_MIDI_CC_SUSTAIN) {
        if (!controller_feeds_modulation_source(raw_key)) return;
        if (raw_key == SLATE_MIDI_CC_MOD_WHEEL)
            accept_controller(state, SLATE_MODULATION_SOURCE_MOD_WHEEL, value, event, extended_capture_us);
        if (raw_key == SLATE_MIDI_CC_BREATH)
            accept_controller(state, SLATE_MODULATION_SOURCE_BREATH, value, event, extended_capture_us);
        if (raw_key == SLATE_MIDI_CC_EXPRESSION)
            accept_controller(state, SLATE_MODULATION_SOURCE_EXPRESSION, value, event, extended_capture_us);
        const bool engine_bound = controller_bound(state.engine_mask, raw_key);
        for (uint8_t slot = 0; slot < modulation_assigned_cc_count; ++slot)
            if (raw_key == assigned_ccs_[slot] && !engine_bound)
                accept_controller(state, assigned_cc_source(slot), value, event, extended_capture_us);
        return;
    }
    const bool down = value >= SLATE_MIDI_CC64_PRESSED_VALUE;
    if (state.sustain_down[event.port] == down) return;
    const DirectInputSelection before = selection(state);
    state.sustain_down[event.port] = down;
    compact_notes(state, SLATE_MIDI_PORT_COUNT);
    output = transition(before, selection(state));
}

slate::DirectInputEventResult slate::DirectMidiInputOwner::accept(
    const slate_midi_event& event, uint64_t extended_capture_us, uint8_t blocked_note_on_timbre,
    uint8_t fenced_timbres) {
    DirectInputEventResult result{};
    if (event.port >= SLATE_MIDI_PORT_COUNT || event.channel >= SLATE_MIDI_CHANNEL_COUNT) return result;
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        if ((fenced_timbres & (UINT8_C(1) << timbre)) != 0 ||
            !accepts_capture(timbre, extended_capture_us)) continue;
        if (timbre == blocked_note_on_timbre && event.kind == SLATE_MIDI_NOTE_ON &&
            (event.payload >> SLATE_MIDI_DATA_BITS) != 0) continue;
        accept_for_timbre(timbres_[timbre], event, extended_capture_us,
                          result.timbres[timbre]);
    }
    return result;
}

void slate::DirectMidiInputOwner::clear_performance_input() {
    for (uint8_t timbre = 0; timbre < direct_midi_timbre_count; ++timbre) {
        clear_note_input(timbre);
        auto& state = timbres_[timbre];
        clear_expression(state);
        state.active_pitch_bend = centered_pitch_bend();
        active_controllers_[timbre] = {};
    }
}

void slate::DirectMidiInputOwner::clear_note_input(uint8_t timbre_id) {
    auto& state = timbres_[timbre_id];
    state.held_count = 0;
    for (auto& pedal : state.sustain_down) pedal = false;
}

void slate::DirectMidiInputOwner::fence_input(uint8_t timbre, uint64_t capture_boundary_us) {
    clear_note_input(timbre);
    timbres_[timbre].input_from_us = capture_boundary_us;
}

slate::DirectInputSelection slate::DirectMidiInputOwner::selected_note(uint8_t timbre_id) const {
    return selection(timbres_[timbre_id]);
}

slate::DirectInputSelection slate::DirectMidiInputOwner::selected_physical_note(uint8_t timbre_id) const {
    if (timbre_id >= direct_midi_timbre_count) {
        DirectInputSelection selected{};
        selected.note_index = no_direct_note_index;
        return selected;
    }
    return physical_selection(timbres_[timbre_id]);
}

slate::DirectInputMetrics slate::DirectMidiInputOwner::metrics(uint8_t timbre_id) const {
    DirectInputMetrics result{};
    result.selected_note_index = no_direct_note_index;
    if (timbre_id >= direct_midi_timbre_count) return result;
    const auto& state = timbres_[timbre_id];
    result.held_count = state.held_count;
    const DirectInputSelection selected = selection(state);
    if (selected.valid) {
        result.has_selection = true;
        result.selected_note_index = selected.note_index;
        result.selected_raw_key = selected.raw_key;
    }
    result.rejection_count = state.rejection_count;
    result.input_loss_count = state.input_loss_count;
    return result;
}

bool slate::DirectMidiInputOwner::selected_source_matches(
    uint8_t timbre_id, uint8_t port, uint8_t raw_key) const {
    if (timbre_id >= direct_midi_timbre_count || port >= SLATE_MIDI_PORT_COUNT) return false;
    const DirectInputSelection selected = selection(timbres_[timbre_id]);
    return selected.valid && selected.port == port && selected.raw_key == raw_key;
}
