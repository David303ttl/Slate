/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "direct_midi_owner.h"
#include "preset_bindings.h"
#include <cassert>

namespace {

class TestDirectMidiInputOwner : public slate::DirectMidiInputOwner {
public:
    using slate::DirectMidiInputOwner::accept;

    slate::DirectInputEventResult accept(const slate_midi_event& input) {
        return slate::DirectMidiInputOwner::accept(input, input.capture_us);
    }
};

slate_midi_event event(uint8_t port, uint8_t channel, uint8_t kind, uint8_t key,
                       uint8_t value, uint64_t sequence, uint32_t generation = 1) {
    return {generation, 1000, sequence,
            static_cast<uint16_t>((static_cast<uint16_t>(value) << SLATE_MIDI_DATA_BITS) | key),
            port, channel, kind, 0, 0};
}

slate_midi_event note_on(uint8_t port, uint8_t channel, uint8_t key, uint64_t sequence,
                         uint8_t velocity = 100) {
    return event(port, channel, SLATE_MIDI_NOTE_ON, key, velocity, sequence);
}

slate_midi_event note_off(uint8_t port, uint8_t channel, uint8_t key, uint64_t sequence) {
    return event(port, channel, SLATE_MIDI_NOTE_OFF, key, 0, sequence);
}

slate_midi_event pedal(uint8_t port, uint8_t channel, bool down, uint64_t sequence) {
    return event(port, channel, SLATE_MIDI_CONTROL, SLATE_MIDI_CC_SUSTAIN,
                 down ? 127 : 0, sequence);
}

slate_midi_event channel_mode(uint8_t port, uint8_t channel, uint8_t controller,
                              uint64_t sequence) {
    return event(port, channel, SLATE_MIDI_CONTROL, controller, 0, sequence);
}

slate_midi_event pitch_bend(uint8_t port, uint8_t channel, uint16_t raw,
                            uint64_t sequence, uint32_t generation = 1,
                            uint32_t capture_us = 1000) {
    return {generation, capture_us, sequence, raw, port, channel,
            SLATE_MIDI_PITCH, 0, 0};
}
}

SLATE_TEST(test_pitch_bend_capture_order) {
    using namespace slate;
    constexpr uint64_t first_capture_us = 1000;
    constexpr uint64_t long_idle_us = UINT64_C(2160000000);
    constexpr uint64_t wrap_epoch_us = UINT64_C(1) << 32;
    constexpr uint64_t before_wrap_us = (wrap_epoch_us * 2) - 1;
    constexpr uint64_t after_wrap_us = wrap_epoch_us * 2;
    TestDirectMidiInputOwner owner{};
    owner.initialize();

    owner.accept(pitch_bend(SLATE_MIDI_USB, 0, midi_pitch_bend_maximum,
                            10, 1, UINT32_MAX), before_wrap_us);
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == 1.0f);

    owner.accept(pitch_bend(SLATE_MIDI_DIN, 0, midi_pitch_bend_minimum,
                            11, 1, 0), after_wrap_us);
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == -1.0f &&
           owner.pitch_bend(0).port == SLATE_MIDI_DIN);

    owner.accept(pitch_bend(SLATE_MIDI_USB, 0, midi_pitch_bend_maximum,
                            12, 1, UINT32_MAX), before_wrap_us);
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == -1.0f);

    owner.accept(pitch_bend(SLATE_MIDI_USB, 0, midi_pitch_bend_maximum,
                            14, 1, 0), after_wrap_us);
    owner.accept(pitch_bend(SLATE_MIDI_DIN, 0, midi_pitch_bend_minimum,
                            13, 1, 0), after_wrap_us);
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == 1.0f &&
           owner.pitch_bend(0).port == SLATE_MIDI_USB);

    owner.accept(pitch_bend(SLATE_MIDI_DIN, 0, midi_pitch_bend_minimum,
                            15, 1, 0), after_wrap_us);
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == -1.0f &&
           owner.pitch_bend(0).port == SLATE_MIDI_DIN);

    owner.initialize();
    owner.accept(pitch_bend(SLATE_MIDI_USB, 0, midi_pitch_bend_maximum,
                            20, 1, 200));
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == 1.0f);
    (void)owner.recover_port(SLATE_MIDI_USB);
    owner.accept(pitch_bend(SLATE_MIDI_DIN, 0, midi_pitch_bend_minimum,
                            21, 1, 199));
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == 0.0f &&
           !owner.pitch_bend(0).sourced);

    owner.accept(pitch_bend(SLATE_MIDI_DIN, 0, midi_pitch_bend_minimum,
                            22, 1, 201));
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == -1.0f &&
           owner.pitch_bend(0).port == SLATE_MIDI_DIN);

    DirectInputTransition channel_transition{};
    assert(owner.set_receive_channel(0, 2, channel_transition));
    owner.accept(pitch_bend(SLATE_MIDI_USB, 2, midi_pitch_bend_maximum,
                            23, 1, 100));
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == 1.0f &&
           owner.pitch_bend(0).port == SLATE_MIDI_USB);

    owner.initialize();
    owner.accept(pitch_bend(SLATE_MIDI_USB, 0, midi_pitch_bend_maximum,
                            32, 1, static_cast<uint32_t>(first_capture_us)),
                 first_capture_us);
    owner.adopt_expression();
    (void)owner.recover_port(SLATE_MIDI_USB);
    const uint64_t fresh_capture_us = first_capture_us + long_idle_us;
    owner.accept(pitch_bend(SLATE_MIDI_DIN, 0, midi_pitch_bend_minimum,
                            33, 2, static_cast<uint32_t>(fresh_capture_us)),
                 fresh_capture_us);
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == -1.0f &&
           owner.pitch_bend(0).generation == 2 &&
           owner.pitch_bend(0).port == SLATE_MIDI_DIN);
}

float controller(const TestDirectMidiInputOwner& owner, uint8_t timbre, uint8_t source) {
    return owner.adopted_controllers()[timbre].values[slate::modulation_controller_index(source)];
}

slate_midi_event pressure(uint8_t port, uint8_t channel, uint8_t value, uint64_t sequence) {
    return {1, 1000, sequence, value, port, channel, SLATE_MIDI_PRESSURE, 0, 0};
}

SLATE_TEST(test_controller_sources_follow_receive_channel_and_assignment) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    for (uint8_t source = modulation_controller_first_source; source < SLATE_MODULATION_SOURCE_COUNT; ++source)
        assert(controller(owner, 0, source) == modulation_controller_rest);
    assert(owner.assigned_cc(0) == slate_modulation_eligible_ccs[SLATE_PARAMETER_MIDI_SOURCE_CC_A_DEFAULT_STARTUP] &&
           owner.assigned_cc(3) == slate_modulation_eligible_ccs[SLATE_PARAMETER_MIDI_SOURCE_CC_D_DEFAULT_STARTUP]);

    owner.accept(event(SLATE_MIDI_DIN, 0, SLATE_MIDI_CONTROL, SLATE_MIDI_CC_MOD_WHEEL, 127, 1));
    owner.accept(event(SLATE_MIDI_DIN, 0, SLATE_MIDI_CONTROL, SLATE_MIDI_CC_BREATH, 0, 2));
    owner.accept(event(SLATE_MIDI_USB, 0, SLATE_MIDI_CONTROL, SLATE_MIDI_CC_EXPRESSION, 64, 3));
    owner.accept(pressure(SLATE_MIDI_USB, 0, 127, 4));
    owner.accept(event(SLATE_MIDI_DIN, 0, SLATE_MIDI_CONTROL, owner.assigned_cc(1), 127, 5));
    owner.accept(event(SLATE_MIDI_DIN, 1, SLATE_MIDI_CONTROL, SLATE_MIDI_CC_MOD_WHEEL, 64, 6));
    /* Pending input reaches the adopted values only at the block boundary. */
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_MOD_WHEEL) == modulation_controller_rest);
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_MOD_WHEEL) == modulation_controller_full);
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_BREATH) == modulation_controller_rest);
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_EXPRESSION) == 64.0f / midi_controller_full_scale);
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_CHANNEL_PRESSURE) == modulation_controller_full);
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_ASSIGNED_CC_B) == modulation_controller_full);
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_ASSIGNED_CC_A) == modulation_controller_rest);
    assert(controller(owner, 1, SLATE_MODULATION_SOURCE_MOD_WHEEL) == 64.0f / midi_controller_full_scale);
    assert(controller(owner, 1, SLATE_MODULATION_SOURCE_CHANNEL_PRESSURE) == modulation_controller_rest);

    /* An older capture from another port does not replace a newer value. */
    owner.accept(event(SLATE_MIDI_USB, 0, SLATE_MIDI_CONTROL, SLATE_MIDI_CC_MOD_WHEEL, 0, 0));
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_MOD_WHEEL) == modulation_controller_full);

    /* Reassignment rests the slot; two slots may share one controller. */
    assert(owner.set_assigned_cc(1, SLATE_MIDI_CC_MOD_WHEEL) && owner.assigned_cc(1) == SLATE_MIDI_CC_MOD_WHEEL);
    assert(!owner.set_assigned_cc(modulation_assigned_cc_count, 20) && !owner.set_assigned_cc(0, 128));
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_ASSIGNED_CC_B) == modulation_controller_rest);
    owner.accept(event(SLATE_MIDI_DIN, 0, SLATE_MIDI_CONTROL, SLATE_MIDI_CC_MOD_WHEEL, 32, 7));
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_MOD_WHEEL) == 32.0f / midi_controller_full_scale);
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_ASSIGNED_CC_B) == 32.0f / midi_controller_full_scale);

    /* The CC group retires only CC-fed sources from that port; Pressure has its own group. */
    owner.retire_groups(SLATE_MIDI_USB, midi_group_bit(preset::MidiGroup::cc));
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_EXPRESSION) == modulation_controller_rest);
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_CHANNEL_PRESSURE) == modulation_controller_full);
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_MOD_WHEEL) == 32.0f / midi_controller_full_scale);
    owner.retire_groups(SLATE_MIDI_USB, midi_group_bit(preset::MidiGroup::pressure));
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_CHANNEL_PRESSURE) == modulation_controller_rest);

    /* Port loss and a receive-channel change rest every controller they owned. */
    owner.recover_port(SLATE_MIDI_DIN);
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_MOD_WHEEL) == modulation_controller_rest);
    assert(owner.metrics(0).input_loss_count == 1);
    owner.accept(event(SLATE_MIDI_USB, 1, SLATE_MIDI_CONTROL, SLATE_MIDI_CC_BREATH, 127, 8));
    DirectInputTransition transition{};
    assert(owner.set_receive_channel(1, 4, transition));
    owner.adopt_expression();
    assert(controller(owner, 1, SLATE_MODULATION_SOURCE_BREATH) == modulation_controller_rest);
    owner.accept(event(SLATE_MIDI_USB, 4, SLATE_MIDI_CONTROL, SLATE_MIDI_CC_BREATH, 127, 9));
    owner.clear_performance_input();
    assert(controller(owner, 1, SLATE_MODULATION_SOURCE_BREATH) == modulation_controller_rest);
    owner.adopt_expression();
    assert(controller(owner, 1, SLATE_MODULATION_SOURCE_BREATH) == modulation_controller_rest);

    /* Bank, Sustain, protocol and every-engine controllers are rejected and never feed CC A-D slots. */
    const uint8_t reserved[] = {
        SLATE_MIDI_CC_BANK_SELECT_MSB, SLATE_MIDI_CC_BANK_SELECT_LSB, SLATE_MIDI_CC_SUSTAIN,
        SLATE_MIDI_CC_DATA_ENTRY_MSB, SLATE_MIDI_CC_DATA_ENTRY_LSB,
        SLATE_MIDI_CC_DATA_INCREMENT, SLATE_MIDI_CC_DATA_DECREMENT,
        SLATE_MIDI_CC_NRPN_LSB, SLATE_MIDI_CC_NRPN_MSB,
        SLATE_MIDI_CC_RPN_LSB, SLATE_MIDI_CC_RPN_MSB,
        slate_parameters[SLATE_PARAMETER_MOD_LFO_1_RATE].cc[0],
        slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].cc[0]
    };
    uint64_t reserved_sequence = 20;
    const uint8_t prior_cc_a = owner.assigned_cc(0);
    for (const uint8_t cc : reserved) {
        assert(!owner.set_assigned_cc(0, cc) && owner.assigned_cc(0) == prior_cc_a);
        owner.accept(event(SLATE_MIDI_USB, 0, SLATE_MIDI_CONTROL, cc, 127, reserved_sequence++));
        owner.adopt_expression();
        assert(controller(owner, 0, SLATE_MODULATION_SOURCE_ASSIGNED_CC_A) == modulation_controller_rest);
    }

    /* A controller bound by some engines feeds CC A only on a timbre whose engine leaves it unbound. */
    const uint8_t portamento = slate_parameters[SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].cc[0];
    assert(slate_parameter_cc_binding(SLATE_PARAMETER_ENGINE_ACID, portamento) == SLATE_PARAMETER_COUNT);
    assert(owner.set_assigned_cc(0, portamento));
    owner.set_engine_mask(0, SLATE_PARAMETER_ENGINE_SUB);
    owner.accept(event(SLATE_MIDI_USB, 0, SLATE_MIDI_CONTROL, portamento, 127, reserved_sequence++));
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_ASSIGNED_CC_A) == modulation_controller_rest);
    owner.set_engine_mask(0, SLATE_PARAMETER_ENGINE_ACID);
    owner.accept(event(SLATE_MIDI_USB, 0, SLATE_MIDI_CONTROL, portamento, 127, reserved_sequence++));
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_ASSIGNED_CC_A) == 1.0f);
    /* WT bank pair controllers count as bound on a WT timbre. */
    const uint8_t pair_high = slate_parameter_cc_pairs[0].high_cc;
    assert(owner.set_assigned_cc(1, pair_high));
    owner.set_engine_mask(0, SLATE_PARAMETER_ENGINE_WAVETABLE);
    owner.accept(event(SLATE_MIDI_USB, 0, SLATE_MIDI_CONTROL, pair_high, 127, reserved_sequence++));
    owner.adopt_expression();
    assert(controller(owner, 0, SLATE_MODULATION_SOURCE_ASSIGNED_CC_B) == modulation_controller_rest);
}

SLATE_TEST(test_compaction_preserves_surviving_key_order) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    owner.accept(note_on(SLATE_MIDI_DIN, 1, 90, 1));
    owner.accept(pedal(SLATE_MIDI_USB, 0, true, 2));
    owner.accept(pedal(SLATE_MIDI_DIN, 0, true, 3));
    for (uint8_t index = 0; index < direct_held_note_capacity; ++index) {
        const uint8_t port = index % 2 == 0 ? SLATE_MIDI_DIN : SLATE_MIDI_USB;
        const uint8_t key = static_cast<uint8_t>(40 + index);
        owner.accept(note_on(port, 0, key, 10 + index * 2));
        if (index % 3 == 0) owner.accept(note_off(port, 0, key, 11 + index * 2));
    }
    assert(owner.metrics(0).held_count == direct_held_note_capacity);
    owner.recover_port(SLATE_MIDI_USB);
    assert(owner.metrics(0).held_count == 8 && owner.metrics(0).selected_raw_key == 54);
    owner.accept(pedal(SLATE_MIDI_DIN, 0, false, 100));
    assert(owner.metrics(0).held_count == 5 && owner.metrics(0).selected_raw_key == 54);
    const uint8_t surviving_keys[] = {54, 50, 48, 44, 42};
    for (const uint8_t key : surviving_keys) {
        assert(owner.metrics(0).selected_raw_key == key);
        owner.accept(note_off(SLATE_MIDI_DIN, 0, key, 101 + key));
    }
    assert(owner.metrics(0).held_count == 0 && !owner.metrics(0).has_selection);
    assert(owner.metrics(1).held_count == 1 && owner.metrics(1).selected_raw_key == 90);
}

SLATE_TEST(test_physical_selection_ignores_sustain) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();

    owner.accept(note_on(SLATE_MIDI_DIN, 0, 48, 1));
    owner.accept(note_on(SLATE_MIDI_USB, 0, 52, 2));
    assert(owner.selected_physical_note(0).raw_key == 52);

    owner.accept(pedal(SLATE_MIDI_USB, 0, true, 3));
    owner.accept(note_off(SLATE_MIDI_USB, 0, 52, 4));
    assert(owner.selected_note(0).raw_key == 52);
    assert(owner.selected_physical_note(0).raw_key == 48);

    owner.accept(note_off(SLATE_MIDI_DIN, 0, 48, 5));
    const auto none = owner.selected_physical_note(0);
    assert(!none.valid && none.note_index == no_direct_note_index);
    owner.accept(note_on(SLATE_MIDI_DIN, 0, 55, 6));
    assert(owner.selected_physical_note(0).raw_key == 55);
    (void)owner.recover_port(SLATE_MIDI_DIN);
    assert(!owner.selected_physical_note(0).valid);

    const auto invalid = owner.selected_physical_note(direct_midi_timbre_count);
    assert(!invalid.valid && invalid.note_index == no_direct_note_index);
}

SLATE_TEST(receive_channel_bounds_and_rest_state) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputTransition receive_channel_transition{};
    assert(!owner.set_receive_channel(direct_midi_timbre_count, 0,
                                      receive_channel_transition));
    assert(!owner.set_receive_channel(0, SLATE_MIDI_CHANNEL_COUNT,
                                      receive_channel_transition));
    assert(owner.metrics(0).held_count == 0);
    assert(owner.pitch_bend(0).raw == midi_pitch_bend_center &&
           owner.pitch_bend(0).normalized == 0.0f && !owner.pitch_bend(0).sourced);
}

// Bend events remain pending until the next block adoption. Last applied
// dual-port input wins and retains only the provenance needed for cleanup.
SLATE_TEST(pitch_bend_adoption_and_provenance) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputTransition receive_channel_transition{};
    owner.accept(pitch_bend(SLATE_MIDI_USB, 0, midi_pitch_bend_maximum, 1, 7));
    assert(owner.pitch_bend(0).normalized == 0.0f);
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == 1.0f &&
           owner.pitch_bend(0).port == SLATE_MIDI_USB &&
           owner.pitch_bend(0).generation == 7);
    owner.accept(pitch_bend(SLATE_MIDI_DIN, 0, midi_pitch_bend_minimum, 2, 8));
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == -1.0f &&
           owner.pitch_bend(0).port == SLATE_MIDI_DIN);
    owner.recover_port(SLATE_MIDI_DIN);
    assert(owner.pitch_bend(0).normalized == -1.0f);
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == 0.0f && !owner.pitch_bend(0).sourced);
    owner.accept(pitch_bend(SLATE_MIDI_USB, 0, midi_pitch_bend_maximum, 3));
    assert(owner.set_receive_channel(0, 2, receive_channel_transition));
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == 0.0f && !owner.pitch_bend(0).sourced);
    owner.initialize();
    assert(owner.set_receive_channel(1, 0, receive_channel_transition));
    owner.accept(pitch_bend(SLATE_MIDI_USB, 0, midi_pitch_bend_maximum, 4));
    owner.adopt_expression();
    assert(owner.pitch_bend(0).normalized == 1.0f);
    assert(owner.pitch_bend(1).normalized == 1.0f);
}

// The common acceptance path updates only matching receive channels.
SLATE_TEST(acceptance_matches_receive_channels) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    auto transition = owner.accept(note_on(SLATE_MIDI_USB, 0, 60, 1)).timbres[0];
    assert(transition.selection_changed && transition.retrigger && transition.selection.valid);
    assert(transition.selection.port == SLATE_MIDI_USB && transition.selection.raw_key == 60);
    assert(owner.metrics(0).held_count == 1 && owner.metrics(1).held_count == 0);
    transition = owner.accept(note_on(SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_COUNT, 61, 2)).timbres[0];
    assert(!transition.selection_changed && !transition.retrigger);
    transition = owner.accept(note_on(SLATE_MIDI_PORT_COUNT, 0, 61, 3)).timbres[0];
    assert(!transition.selection_changed && !transition.retrigger);
    assert(owner.metrics(0).held_count == 1 && owner.metrics(1).held_count == 0);
    transition = owner.accept(note_on(SLATE_MIDI_USB, 0, 60, 4, 0)).timbres[0];
    assert(transition.selection_changed && !transition.retrigger && !transition.selection.valid);
    assert(owner.metrics(0).held_count == 0);
}

// Equal receive channels give each timbre independent input and pedal ownership.
SLATE_TEST(equal_receive_channels_own_input_independently) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputTransition receive_channel_transition{};
    assert(owner.set_receive_channel(1, 0, receive_channel_transition));
    auto result = owner.accept(note_on(SLATE_MIDI_USB, 0, 60, 10));
    assert(result.timbres[0].selection_changed && result.timbres[1].selection_changed);
    result = owner.accept(note_on(SLATE_MIDI_DIN, 0, 62, 11));
    assert(owner.metrics(0).held_count == 2 && owner.metrics(1).held_count == 2);
    assert(result.timbres[0].selection.port == SLATE_MIDI_DIN &&
           result.timbres[1].selection.raw_key == 62);
    result = owner.accept(note_off(SLATE_MIDI_USB, 0, 60, 12));
    assert(!result.timbres[0].selection_changed && owner.metrics(0).held_count == 1);
    result = owner.accept(note_off(SLATE_MIDI_DIN, 0, 62, 13));
    assert(result.timbres[0].selection_changed && !result.timbres[0].selection.valid);
    assert(owner.metrics(0).held_count == 0 && owner.metrics(1).held_count == 0);
}

// Repeating a source/key refreshes one entry, updates velocity and retriggers.
SLATE_TEST(repeated_note_on_refreshes_entry_and_note_off_matches_tuple) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputEventResult result{};
    result = owner.accept(note_on(SLATE_MIDI_USB, 0, 61, 20, 70));
    assert(result.timbres[0].selection.raw_key == 61);
    result = owner.accept(note_on(SLATE_MIDI_USB, 0, 61, 21, 110));
    assert(!result.timbres[0].selection_changed && result.timbres[0].retrigger);
    assert(result.timbres[0].selection.velocity == 110 &&
           result.timbres[0].selection.raw_key == 61);
    assert(owner.metrics(0).held_count == 1);
    result = owner.accept(note_on(SLATE_MIDI_USB, 0, 62, 22));
    assert(result.timbres[0].selection_changed && result.timbres[0].selection.raw_key == 62);
    result = owner.accept(note_on(SLATE_MIDI_DIN, 0, 61, 23));
    assert(result.timbres[0].selection_changed && result.timbres[0].selection.port == SLATE_MIDI_DIN);
    assert(owner.metrics(0).held_count == 3);

    // Note Off matches the port/raw-key tuple.
    result = owner.accept(note_off(SLATE_MIDI_USB, 0, 61, 24));
    assert(!result.timbres[0].selection_changed && owner.metrics(0).held_count == 2);
    result = owner.accept(note_off(SLATE_MIDI_DIN, 0, 61, 25));
    assert(result.timbres[0].selection_changed && result.timbres[0].selection.port == SLATE_MIDI_USB &&
           result.timbres[0].selection.raw_key == 62);
    result = owner.accept(note_off(SLATE_MIDI_USB, 0, 62, 26));
    assert(result.timbres[0].selection_changed && !result.timbres[0].selection.valid);
}

// A repeated Note On refreshes its entry to newest order for direct selection.
SLATE_TEST(repeated_note_on_moves_to_newest) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputEventResult result{};
    owner.accept(note_on(SLATE_MIDI_USB, 0, 59, 30));
    owner.accept(note_on(SLATE_MIDI_DIN, 0, 60, 31));
    result = owner.accept(note_on(SLATE_MIDI_USB, 0, 59, 32));
    assert(result.timbres[0].selection_changed && result.timbres[0].retrigger);
    assert(result.timbres[0].selection.port == SLATE_MIDI_USB &&
           result.timbres[0].selection.raw_key == 59);
    result = owner.accept(note_off(SLATE_MIDI_USB, 0, 59, 33));
    assert(result.timbres[0].selection_changed && result.timbres[0].selection.raw_key == 60);
    result = owner.accept(note_off(SLATE_MIDI_DIN, 0, 60, 34));
    assert(result.timbres[0].selection_changed && !result.timbres[0].selection.valid);
}

// The same raw key on DIN and USB occupies two independently released entries.
SLATE_TEST(same_key_on_both_ports_releases_independently) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputEventResult result{};
    owner.accept(note_on(SLATE_MIDI_USB, 0, 60, 35));
    result = owner.accept(note_on(SLATE_MIDI_DIN, 0, 60, 36));
    assert(result.timbres[0].selection_changed && owner.metrics(0).held_count == 2);
    assert(result.timbres[0].selection.port == SLATE_MIDI_DIN);
    result = owner.accept(note_off(SLATE_MIDI_USB, 0, 60, 37));
    assert(!result.timbres[0].selection_changed && owner.metrics(0).held_count == 1);
    assert(result.timbres[0].selection.port == SLATE_MIDI_DIN);
    result = owner.accept(note_off(SLATE_MIDI_DIN, 0, 60, 38));
    assert(result.timbres[0].selection_changed && !result.timbres[0].selection.valid);
}

// DIN and USB sustain bits are ORed, including across the input ports.
SLATE_TEST(sustain_pedals_combine_across_ports) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputEventResult result{};
    owner.accept(pedal(SLATE_MIDI_USB, 0, true, 40));
    owner.accept(note_on(SLATE_MIDI_DIN, 0, 50, 41));
    result = owner.accept(note_off(SLATE_MIDI_DIN, 0, 50, 42));
    assert(!result.timbres[0].selection_changed && !result.timbres[0].retrigger &&
           result.timbres[0].selection.valid && owner.metrics(0).held_count == 1);
    owner.accept(pedal(SLATE_MIDI_DIN, 0, true, 43));
    result = owner.accept(pedal(SLATE_MIDI_USB, 0, false, 44));
    assert(owner.metrics(0).held_count == 1 && result.timbres[0].selection.valid);
    result = owner.accept(pedal(SLATE_MIDI_DIN, 0, false, 45));
    assert(result.timbres[0].selection_changed && !result.timbres[0].selection.valid);
    assert(owner.metrics(0).held_count == 0);
}

// Channel-mode cleanup is scoped to the sending port and receive channel.
SLATE_TEST(channel_mode_cleanup_is_port_and_channel_scoped) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputTransition receive_channel_transition{};
    DirectInputEventResult result{};
    assert(owner.set_receive_channel(1, 0, receive_channel_transition));
    owner.accept(pedal(SLATE_MIDI_USB, 0, true, 46));
    owner.accept(note_on(SLATE_MIDI_USB, 0, 60, 47));
    owner.accept(note_on(SLATE_MIDI_DIN, 0, 62, 48));
    result = owner.accept(channel_mode(SLATE_MIDI_USB, 0,
        SLATE_MIDI_CC_ALL_NOTES_OFF, 49));
    assert(!result.timbres[0].selection_changed && result.timbres[0].selection.raw_key == 62);
    assert(owner.metrics(0).held_count == 2 && owner.metrics(1).held_count == 2);
    result = owner.accept(pedal(SLATE_MIDI_USB, 0, false, 50));
    assert(!result.timbres[0].selection_changed && owner.metrics(0).held_count == 1);
    owner.accept(pedal(SLATE_MIDI_DIN, 0, true, 51));
    owner.accept(note_on(SLATE_MIDI_USB, 0, 64, 52));
    owner.accept(note_on(SLATE_MIDI_DIN, 0, 65, 53));
    result = owner.accept(channel_mode(SLATE_MIDI_DIN, 0,
        SLATE_MIDI_CC_ALL_SOUND_OFF, 54));
    assert(result.timbres[0].selection_changed && result.timbres[0].selection.valid &&
           result.timbres[0].selection.port == SLATE_MIDI_USB &&
           result.timbres[0].selection.raw_key == 64);
    assert(owner.metrics(0).held_count == 1 && owner.metrics(1).held_count == 1);
    result = owner.accept(note_on(SLATE_MIDI_DIN, 1, 70, 55));
    assert(!result.timbres[0].selection_changed && !result.timbres[1].selection_changed);
}

// Velocity-zero Note On releases the current matching tuple; an already released key is ignored.
SLATE_TEST(velocity_zero_note_on_releases_matching_tuple) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputEventResult result{};
    owner.accept(pedal(SLATE_MIDI_USB, 0, true, 50));
    owner.accept(note_on(SLATE_MIDI_USB, 0, 60, 51));
    result = owner.accept(note_on(SLATE_MIDI_USB, 0, 60, 52, 0));
    assert(!result.timbres[0].selection_changed && !result.timbres[0].retrigger &&
           result.timbres[0].selection.valid && owner.metrics(0).held_count == 1);
    result = owner.accept(note_off(SLATE_MIDI_USB, 0, 60, 53));
    assert(!result.timbres[0].selection_changed && !result.timbres[0].retrigger);
    result = owner.accept(pedal(SLATE_MIDI_USB, 0, false, 54));
    assert(result.timbres[0].selection_changed && !result.timbres[0].selection.valid);
}

// The seventeenth distinct key evicts the oldest, accepts the new key and records no loss.
SLATE_TEST(held_capacity_evicts_oldest_without_loss) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputEventResult result{};
    for (uint8_t key = 40; key < 40 + direct_held_note_capacity; ++key)
        owner.accept(note_on(SLATE_MIDI_USB, 0, key, key));
    assert(owner.metrics(0).held_count == direct_held_note_capacity);
    result = owner.accept(note_on(SLATE_MIDI_USB, 0,
                                  static_cast<uint8_t>(40 + direct_held_note_capacity), 100));
    assert(result.timbres[0].selection_changed && result.timbres[0].selection.raw_key == 56);
    assert(owner.metrics(0).held_count == direct_held_note_capacity);
    assert(owner.metrics(0).rejection_count == 0 && owner.metrics(0).input_loss_count == 0);
    result = owner.accept(note_off(SLATE_MIDI_USB, 0, 40, 101));
    assert(!result.timbres[0].selection_changed && owner.metrics(0).held_count == 16);
    result = owner.accept(note_off(SLATE_MIDI_USB, 0, 56, 102));
    assert(result.timbres[0].selection_changed && result.timbres[0].selection.raw_key == 55);
    assert(owner.metrics(0).held_count == 15);
}

// Receive-channel changes clear the affected keys and both pedals, returning release information.
SLATE_TEST(receive_channel_change_clears_affected_keys) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputEventResult result{};
    owner.accept(pedal(SLATE_MIDI_USB, 0, true, 110));
    owner.accept(note_on(SLATE_MIDI_USB, 0, 60, 111));
    owner.accept(note_on(SLATE_MIDI_DIN, 1, 70, 112));
    DirectInputTransition channel_transition{};
    assert(owner.set_receive_channel(0, 2, channel_transition));
    assert(channel_transition.receive_channel_changed && channel_transition.selection_changed &&
           !channel_transition.selection.valid);
    assert(owner.metrics(0).held_count == 0);
    assert(owner.metrics(1).held_count == 1);
    result = owner.accept(pedal(SLATE_MIDI_USB, 0, false, 113));
    assert(!result.timbres[0].selection_changed && owner.metrics(0).held_count == 0);
    result = owner.accept(note_on(SLATE_MIDI_DIN, 1, 61, 114));
    assert(owner.metrics(0).held_count == 0 && owner.metrics(1).held_count == 2);
    assert(owner.set_receive_channel(0, 2, channel_transition));
    assert(!channel_transition.receive_channel_changed);
}

// Source recovery clears one port, including its pedal, while preserving the other timbre.
SLATE_TEST(source_recovery_clears_one_port) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputTransition receive_channel_transition{};
    DirectInputEventResult result{};
    assert(owner.set_receive_channel(1, 0, receive_channel_transition));
    owner.accept(pedal(SLATE_MIDI_USB, 0, true, 120));
    owner.accept(note_on(SLATE_MIDI_USB, 0, 50, 121));
    owner.accept(note_on(SLATE_MIDI_DIN, 0, 52, 122));
    owner.accept(note_off(SLATE_MIDI_DIN, 0, 52, 123));
    assert(owner.metrics(0).held_count == 2);
    result = owner.recover_port(SLATE_MIDI_USB);
    assert(owner.metrics(0).held_count == 0 && owner.metrics(0).input_loss_count == 1);
    assert(owner.metrics(1).held_count == 0 && owner.metrics(1).input_loss_count == 1);
    assert(!result.timbres[0].selection.valid && !result.timbres[1].selection.valid);
}

// A surviving other-port pedal retains its released note during source recovery.
SLATE_TEST(other_port_pedal_survives_source_recovery) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    DirectInputEventResult result{};
    owner.accept(pedal(SLATE_MIDI_USB, 0, true, 130));
    owner.accept(pedal(SLATE_MIDI_DIN, 0, true, 131));
    owner.accept(note_on(SLATE_MIDI_DIN, 0, 53, 132));
    owner.accept(note_off(SLATE_MIDI_DIN, 0, 53, 133));
    result = owner.recover_port(SLATE_MIDI_USB);
    assert(owner.metrics(0).held_count == 1 && owner.metrics(0).has_selection);
    assert(result.timbres[0].selection.valid && !result.timbres[0].selection_changed);
    result = owner.recover_port(SLATE_MIDI_DIN);
    assert(owner.metrics(0).held_count == 0 && owner.metrics(0).input_loss_count == 2);
    assert(!result.timbres[0].selection.valid);
}

SLATE_TEST(admission_rejections_are_counted) {
    using namespace slate;
    TestDirectMidiInputOwner owner{};
    owner.initialize();
    owner.record_admission_rejection(0);
    assert(owner.metrics(0).rejection_count == 1);
}
