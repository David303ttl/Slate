/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "block_handoff/support.h"

namespace {
EuclideanSettings euclidean_controls(uint8_t steps, uint8_t pulses, uint8_t rotation) {
    return {steps, pulses, rotation, 3, false, 16, 4, 0, {}, {}};
}

uint8_t euclidean_bit_count(uint64_t value) {
    uint8_t count = 0;
    while (value != 0) {
        count = static_cast<uint8_t>(count + static_cast<uint8_t>(value & 1u));
        value >>= 1;
    }
    return count;
}

SLATE_TEST(test_euclidean_reference_masks_and_domains) {
    const auto check_mask = [](uint8_t steps, uint8_t pulses, uint8_t rotation, uint64_t expected) {
        EuclideanPrepared prepared{};
        assert(prepare_euclidean(euclidean_controls(steps, pulses, rotation), 7, prepared));
        assert(prepared.mask == expected && prepared.working_revision == 7);
        assert(prepared.controls.source_division == 3);
    };
    check_mask(1, 0, 0, 0);
    check_mask(1, 1, 0, 1);
    check_mask(8, 3, 0, UINT64_C(0x49));
    check_mask(8, 3, 1, UINT64_C(0x92));
    check_mask(8, 5, 0, UINT64_C(0xB5));
    check_mask(13, 5, 0, UINT64_C(0x949));
    check_mask(16, 4, 0, UINT64_C(0x1111));
    check_mask(64, 1, 63, UINT64_C(1) << 63);
    check_mask(64, 64, 0, UINT64_MAX);

    for (uint8_t steps = euclidean_step_minimum; steps <= euclidean_step_capacity; ++steps) {
        for (uint8_t pulses = 0; pulses <= steps; ++pulses) {
            EuclideanPrepared base{};
            assert(prepare_euclidean(euclidean_controls(steps, pulses, 0), 1, base));
            assert(euclidean_bit_count(base.mask) == pulses);
            for (uint8_t rotation = 0; rotation < steps; ++rotation) {
                EuclideanPrepared rotated{};
                assert(prepare_euclidean(euclidean_controls(steps, pulses, rotation), 1, rotated));
                uint64_t expected = 0;
                for (uint8_t position = 0; position < steps; ++position) {
                    if (((base.mask >> position) & 1u) != 0)
                        expected |= UINT64_C(1) << ((position + rotation) % steps);
                }
                assert(rotated.mask == expected && euclidean_bit_count(rotated.mask) == pulses);
            }
        }
    }
}

SLATE_TEST(test_euclidean_density_and_preparation_retention) {
    auto state = euclidean_controls(8, 3, 7);
    assert(set_euclidean_density_lock(state, true));
    assert(state.reference_steps == 8 && state.reference_pulses == 3);
    assert(set_euclidean_steps(state, 16));
    assert(state.steps == 16 && state.pulses == 6 && state.rotation == 7);
    assert(state.reference_steps == 8 && state.reference_pulses == 3 && state.source_division == 3);
    assert(set_euclidean_steps(state, 1));
    assert(state.steps == 1 && state.pulses == 1 && state.rotation == 0);
    assert(set_euclidean_steps(state, 64) && state.pulses == 24);

    auto half_up = euclidean_controls(2, 1, 1);
    assert(set_euclidean_density_lock(half_up, true));
    assert(set_euclidean_steps(half_up, 3) && half_up.pulses == 2);
    assert(set_euclidean_pulses(half_up, 0));
    assert(half_up.reference_steps == 3 && half_up.reference_pulses == 0);
    assert(set_euclidean_steps(half_up, 64) && half_up.pulses == 0);
    assert(set_euclidean_density_lock(half_up, false));
    assert(set_euclidean_pulses(half_up, 5));
    assert(set_euclidean_steps(half_up, 4) && half_up.pulses == 4);
    assert(set_euclidean_rotation(half_up, 3));
    const auto unchanged = half_up;
    assert(!set_euclidean_steps(half_up, 0) && half_up.steps == unchanged.steps);
    assert(!set_euclidean_pulses(half_up, 5) && half_up.pulses == unchanged.pulses);
    assert(!set_euclidean_rotation(half_up, 4) && half_up.rotation == unchanged.rotation);

    EuclideanPrepared accepted{};
    assert(prepare_euclidean(half_up, 42, accepted));
    const auto accepted_mask = accepted.mask;
    auto invalid = half_up;
    invalid.steps = 0;
    assert(!prepare_euclidean(invalid, 43, accepted));
    assert(accepted.working_revision == 42 && accepted.mask == accepted_mask);
    assert(prepare_euclidean(half_up, 43, accepted) && accepted.working_revision == 43);
}

SLATE_TEST(test_euclidean_linear_driver_publication_and_source_phase) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    live.enable(0);
    live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                 SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_96);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 8);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 3);
    assert(handoff.replace_linear_phrase(0, {{note, higher_note, rest}, 3}));

    live.start();
    live.through(0);
    assert(handoff.sequencer().position(0) == 1 && handoff.sequencer().euclidean_position(0) == 1 &&
           live.admissions() == 1);
    live.through(16);
    assert(handoff.sequencer().position(0) == 1 && handoff.sequencer().euclidean_position(0) == 3 &&
           live.admissions() == 1);
    live.through(24);
    assert(handoff.sequencer().position(0) == 2 && handoff.sequencer().euclidean_position(0) == 4 &&
           live.admissions() == 2 && live.key() == 67);

    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 8);
    live.through(32);
    assert(handoff.sequencer().position(0) == 3 && handoff.sequencer().euclidean_position(0) == 5 &&
           live.admissions() == 2 && !handoff.gate_open(0));

    // Phase follows the transport: source step 5 of a 4-step cycle is position 1.
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 4);
    live.through(40);
    assert(handoff.sequencer().position(0) == 1 && handoff.sequencer().euclidean_position(0) == 2 &&
           live.admissions() == 3);

    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                 SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
    live.through(48);
    assert(handoff.sequencer().position(0) == 2 && handoff.sequencer().euclidean_position(0) == 2 &&
           live.admissions() == 4);
    live.through(88);
    assert(handoff.sequencer().position(0) == 2 && live.admissions() == 4);

    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 0);
    live.through(96);
    assert(handoff.sequencer().position(0) == 2 && handoff.sequencer().euclidean_position(0) == 3 &&
           live.admissions() == 4);
}

SLATE_TEST(test_euclidean_direct_root_latch_and_source_loss) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT);
    live.setting(0, SLATE_PARAMETER_LINEAR_LATCH, 1);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                 SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_64);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 8);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 3);
    live.start();

    live.through(0);
    assert(handoff.sequencer().length(0) == 0 && handoff.sequencer().euclidean_position(0) == 1 &&
           live.admissions() == 1 && live.key() == 60 &&
           BlockHandoffTestAccess::last_admission_velocity(handoff) == 100);

    usb_note(live.midi, 72, live.now());
    live.block();
    uint8_t root = 0;
    assert(live.admissions() == 1 && handoff.root_override(0, root) && root == 72);
    usb_note_off(live.midi, 72, live.now());
    live.block();
    assert(live.admissions() == 1 && handoff.root_override(0, root) && root == 72);

    live.through(36);
    assert(handoff.sequencer().euclidean_position(0) == 4 && live.admissions() == 2 && live.key() == 72);
    handoff.retire_midi_groups(SLATE_MIDI_USB, midi_group_bit(preset::MidiGroup::notes));
    assert(!handoff.root_override(0, root));
    live.through(72);
    assert(handoff.sequencer().euclidean_position(0) == 7 && live.admissions() == 3 && live.key() == 60);
}

SLATE_TEST(test_pitch_shape_applies_once_to_sequencer_roots) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT);
    live.setting(0, SLATE_PARAMETER_LINEAR_LATCH, 1);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                 SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_64);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 8);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 3);
    live.setting(0, SLATE_PARAMETER_PITCH_TRANSPOSE_OCTAVE, 1);
    live.setting(0, SLATE_PARAMETER_PITCH_TRANSPOSE_SEMITONE, 1);
    live.setting(0, SLATE_PARAMETER_PITCH_SCALE, SLATE_PARAMETER_PITCH_SCALE_MAJOR);
    live.start();

    live.through(0);
    assert(live.admissions() == 1 && live.key() == 72); // 60 + 13 = C#5, nearest lower C major key.
    usb_note(live.midi, 64, live.now());
    live.block();
    uint8_t root = 0;
    assert(handoff.root_override(0, root) && root == 64); // Roots stay unshaped.
    live.through(36);
    assert(live.admissions() == 2 && live.key() == 77);
    live.setting(0, SLATE_PARAMETER_PITCH_TRANSPOSE_OCTAVE, 0);
    live.setting(0, SLATE_PARAMETER_PITCH_TRANSPOSE_SEMITONE, 0);
    live.setting(0, SLATE_PARAMETER_PITCH_SCALE, SLATE_PARAMETER_PITCH_SCALE_CHROMATIC);
    live.through(72);
    assert(live.admissions() == 3 && live.key() == 64);
}

SLATE_TEST(test_euclidean_direct_mute_advances_without_notes) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                 SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_64);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 4);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 4);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_MUTE, 1);
    live.start();

    live.through(24);
    assert(live.admissions() == 0 && !handoff.gate_open(0) && handoff.sequencer().euclidean_position(0) == 3);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_MUTE, 0);
    live.through(36);
    assert(live.admissions() == 1 && handoff.sequencer().euclidean_position(0) == 0);
}

SLATE_TEST(test_euclidean_direct_a_b_phase_density_and_exact_gate_release) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT);
    live.setting(0, SLATE_PARAMETER_LINEAR_DIVISION, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_2);
    live.setting(0, SLATE_PARAMETER_LINEAR_GATE_PERCENT, 100);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                 SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_16);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 8);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 1);

    live.setting(1, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT);
    live.setting(1, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, 72);
    live.setting(1, SLATE_PARAMETER_LINEAR_DIVISION, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_2);
    live.setting(1, SLATE_PARAMETER_LINEAR_GATE_PERCENT, 100);
    live.setting(1, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                 SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_96);
    live.setting(1, SLATE_PARAMETER_EUCLIDEAN_STEPS, 2);
    live.setting(1, SLATE_PARAMETER_EUCLIDEAN_PULSES, 2);
    live.start();

    live.through(0);
    assert(handoff.gate_open(0) && handoff.gate_open(1) && live.admissions() == 2 && live.key() == 72);
    assert(handoff.sequencer().euclidean_position(0) == 1 && handoff.sequencer().euclidean_position(1) == 1);
    live.through(4);
    assert(handoff.gate_open(0) && handoff.gate_open(1) && live.admissions() == 2);

    const auto earlier_b = live.articulation(1);
    const auto retrigger_sample = live.sample(8);
    live.before(retrigger_sample);
    const auto retrigger_block_start = handoff.next_sample();
    live.block();
    assert(handoff.gate_open(0) && handoff.gate_open(1) && live.admissions() == 3 && live.key() == 72);
    assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) ==
           retrigger_sample - retrigger_block_start);
    assert(live.articulation(1) != earlier_b);
    assert(handoff.sequencer().euclidean_position(0) == 1 && handoff.sequencer().euclidean_position(1) == 0);

    live.setting(1, SLATE_PARAMETER_EUCLIDEAN_PULSES, 0);
    live.through(15);
    assert(handoff.gate_open(0) && handoff.gate_open(1) && live.admissions() == 3);

    const auto b_release_sample = live.sample(16);
    live.before(b_release_sample);
    const auto block_start = handoff.next_sample();
    live.block();
    assert(handoff.gate_open(0) && !handoff.gate_open(1) && live.admissions() == 3 &&
           BlockHandoffTestAccess::last_release_frame_offset(handoff) == b_release_sample - block_start);
    assert(handoff.sequencer().euclidean_position(0) == 1 && handoff.sequencer().euclidean_position(1) == 1);

    live.through(47);
    assert(handoff.gate_open(0) && !handoff.gate_open(1) && live.admissions() == 3);
    const auto a_release_sample = live.sample(48);
    live.before(a_release_sample);
    const auto a_block_start = handoff.next_sample();
    live.block();
    assert(!handoff.gate_open(0) && !handoff.gate_open(1) && live.admissions() == 3 &&
           BlockHandoffTestAccess::last_release_frame_offset(handoff) == a_release_sample - a_block_start);
    assert(handoff.sequencer().euclidean_position(0) == 2 && handoff.sequencer().euclidean_position(1) == 1);
}
}  // namespace
