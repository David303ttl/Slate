/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "block_handoff/support.h"

namespace {
SLATE_TEST(test_sequencer_source_and_consumed_event_counters) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    static_assert(sizeof(decltype(sequencer.source_steps(0))) == sizeof(uint32_t));
    static_assert(sizeof(decltype(sequencer.consumed_events(0))) == sizeof(uint32_t));
    assert(SequencerRuntime::event_counter_workspace_bytes() ==
           direct_midi_timbre_count * sequencer_event_counters_per_timbre * sizeof(uint32_t));
    static_assert(static_cast<uint32_t>(1u - (UINT32_MAX - 1u)) == 3u,
                  "u32 event counter deltas must remain valid across wrap");
    assert(sequencer.source_steps(0) == 0 && sequencer.consumed_events(0) == 0);
    assert(sequencer.source_steps(1) == 0 && sequencer.consumed_events(1) == 0);
    assert(sequencer.source_steps(direct_midi_timbre_count) == 0 &&
           sequencer.consumed_events(direct_midi_timbre_count) == 0);

    assert(sequencer.write_setting(0, SLATE_PARAMETER_LINEAR_MODE,
                                   discrete_value(SLATE_PARAMETER_LINEAR_MODE_LINEAR)));
    assert(sequencer.replace_phrase(0, {{note, higher_note}, 2}));
    sequencer.start();
    assert(sequencer.take_step(0, idle_transport()) == note);
    assert(sequencer.source_steps(0) == 1 && sequencer.consumed_events(0) == 1);
    assert(sequencer.source_steps(1) == 0 && sequencer.consumed_events(1) == 0);

    assert(sequencer.write_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER,
                                   discrete_value(SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE)));
    SharedTransport transport{};
    transport.initialize();
    transport.command(TransportCommand::start, 0);
    DirectInputSelection selected{};
    selected.raw_key = 60;
    selected.velocity = 100;
    selected.port = SLATE_MIDI_USB;
    selected.valid = true;
    LinearStep step{};
    assert(sequencer.note_on(0, selected, transport, 0, step) == LinearNoteResult::root);
    assert(sequencer.source_steps(0) == 1 && sequencer.consumed_events(0) == 1);
    assert(sequencer.note_on(0, selected, transport, 0, step) == LinearNoteResult::step &&
           step == higher_note);
    assert(sequencer.source_steps(0) == 2 && sequencer.consumed_events(0) == 2);

    assert(sequencer.write_setting(1, SLATE_PARAMETER_LINEAR_MODE,
                                   discrete_value(SLATE_PARAMETER_LINEAR_MODE_LINEAR)));
    assert(sequencer.write_setting(1, SLATE_PARAMETER_SEQUENCER_TRIGGER,
                                   discrete_value(SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN)));
    assert(sequencer.write_setting(1, SLATE_PARAMETER_EUCLIDEAN_STEPS, discrete_value(4)));
    assert(sequencer.write_setting(1, SLATE_PARAMETER_EUCLIDEAN_PULSES, discrete_value(1)));
    assert(sequencer.write_setting(1, SLATE_PARAMETER_EUCLIDEAN_ROTATION, discrete_value(0)));
    assert(sequencer.replace_phrase(1, {{note}, 1}));
    sequencer.start();
    LinearStep euclidean_step{};
    EuclideanPulse pulse{};
    uint8_t euclidean_consumed = 0;
    for (uint8_t source = 0; source < 4; ++source) {
        const auto action = sequencer.take_euclidean_step(1, idle_transport(), euclidean_step, pulse);
        if (action == EuclideanAction::linear) ++euclidean_consumed;
        assert(action == (source == 0 ? EuclideanAction::linear : EuclideanAction::none));
        assert(sequencer.source_steps(1) == static_cast<uint32_t>(source + 1u));
        assert(sequencer.consumed_events(1) == euclidean_consumed);
    }
    assert(sequencer.write_setting(1, SLATE_PARAMETER_EUCLIDEAN_PULSES, discrete_value(0)));
    for (uint8_t source = 0; source < 4; ++source) {
        assert(sequencer.take_euclidean_step(1, idle_transport(), euclidean_step, pulse) == EuclideanAction::none);
        assert(sequencer.source_steps(1) == static_cast<uint32_t>(5u + source));
        assert(sequencer.consumed_events(1) == 1);
    }

    assert(sequencer.write_setting(1, SLATE_PARAMETER_LINEAR_MODE,
                                   discrete_value(SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT)));
    assert(sequencer.write_setting(1, SLATE_PARAMETER_EUCLIDEAN_STEPS, discrete_value(1)));
    assert(sequencer.write_setting(1, SLATE_PARAMETER_EUCLIDEAN_PULSES, discrete_value(1)));
    sequencer.start();
    assert(sequencer.take_euclidean_step(1, idle_transport(), euclidean_step, pulse) == EuclideanAction::direct);
    assert(sequencer.source_steps(1) == 9 && sequencer.consumed_events(1) == 2);

    assert(sequencer.write_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER,
                                   discrete_value(SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK)));
    assert(sequencer.write_setting(0, SLATE_PARAMETER_LINEAR_MODE,
                                   discrete_value(SLATE_PARAMETER_LINEAR_MODE_ACID)));
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 2;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_REST;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
    PatternRevision revision{};
    assert(sequencer.acid_slot_revision(0, 0, revision));
    assert(sequencer.set_acid_working_pattern(0, revision, pattern));
    assert(sequencer.acid_slot_revision(0, 0, revision));
    assert(sequencer.queue_acid_slot(0, revision) && sequencer.adopt_acid_queue_stopped(0));
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpretedEvent event{};
    bool launched = false;
    assert(sequencer.take_acid_event(0, idle_transport(), {0, 0}, pitch_service, 60, 1, event, launched));
    assert(event.action.step_kind == StepKind::rest);
    assert(sequencer.take_acid_event(0, idle_transport(), {48, 0}, pitch_service, 60, 1, event, launched));
    assert(event.action.step_kind == StepKind::tie);
    assert(sequencer.source_steps(0) == 4 && sequencer.consumed_events(0) == 4);

    assert(sequencer.write_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER,
                                   discrete_value(SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN)));
    assert(sequencer.write_setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, discrete_value(1)));
    assert(sequencer.write_setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, discrete_value(0)));
    sequencer.start();
    LinearStep unused_step{};
    assert(sequencer.take_euclidean_step(0, idle_transport(), unused_step, pulse) == EuclideanAction::none);
    assert(sequencer.source_steps(0) == 5 && sequencer.consumed_events(0) == 4);
    assert(sequencer.write_setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, discrete_value(1)));
    assert(sequencer.take_euclidean_step(0, idle_transport(), unused_step, pulse) == EuclideanAction::acid);
    assert(sequencer.take_euclidean_acid_event(0, pulse, pitch_service, 60, 1, event, launched));
    assert(event.action.step_kind == StepKind::rest);
    assert(sequencer.source_steps(0) == 6 && sequencer.consumed_events(0) == 5);
    assert(sequencer.source_steps(1) == 9 && sequencer.consumed_events(1) == 2);
}

uint8_t condition_code(uint8_t a, uint8_t b) { return step_condition_canonical[step_condition_loop_position(a, b)]; }

void configure_euclidean_source(SequencerRuntime& sequencer, uint8_t timbre, int32_t mode, int32_t steps,
                                int32_t pulses, int32_t rotation, int32_t division) {
    assert(sequencer.write_setting(timbre, SLATE_PARAMETER_LINEAR_MODE, discrete_value(mode)));
    assert(sequencer.write_setting(timbre, SLATE_PARAMETER_SEQUENCER_TRIGGER,
                                   discrete_value(SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN)));
    assert(sequencer.write_setting(timbre, SLATE_PARAMETER_EUCLIDEAN_STEPS, discrete_value(steps)));
    assert(sequencer.write_setting(timbre, SLATE_PARAMETER_EUCLIDEAN_PULSES, discrete_value(pulses)));
    assert(sequencer.write_setting(timbre, SLATE_PARAMETER_EUCLIDEAN_ROTATION, discrete_value(rotation)));
    assert(sequencer.write_setting(timbre, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION, discrete_value(division)));
}

SLATE_TEST(test_linear_clock_failed_note_is_consumed_as_rest) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    SharedTransport transport{};
    transport.initialize();
    assert(sequencer.write_setting(0, SLATE_PARAMETER_LINEAR_MODE,
                                   discrete_value(SLATE_PARAMETER_LINEAR_MODE_LINEAR)));
    assert(sequencer.write_setting(0, SLATE_PARAMETER_LINEAR_DIVISION,
                                   discrete_value(SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_1)));
    // One-bar loops and one step per bar, so step n is at loop n. The first NOTE sounds on odd loops.
    transport.publish_loop_settings(discrete_value(1), discrete_value(1));
    const LinearStep conditional{LinearStepKind::note, 5, 90, condition_code(2, 2)};
    assert(sequencer.replace_phrase(0, {{conditional, tie, rest}, 3}));
    sequencer.start();
    for (uint8_t n = 0; n < 12; ++n) {
        const auto step = sequencer.take_step(0, transport);
        const auto slot = n % 3;
        assert(sequencer.source_steps(0) == n + 1u && sequencer.consumed_events(0) == n + 1u);
        if (slot == 0) {
            assert(n % 2 == 1 ? step == conditional : step.kind == LinearStepKind::rest);
        } else {
            assert(step == (slot == 1 ? tie : rest));
        }
    }

    // All three sequencers share the exact generated COND choice count.
    assert(slate_parameters[SLATE_PARAMETER_LINEAR_STEP_CONDITION].choice_count == step_condition_codes);
    assert(slate_parameters[SLATE_PARAMETER_ACID_TIME_CONDITION].choice_count == step_condition_codes);
    assert(slate_parameters[SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION].choice_count == step_condition_codes);
    // A rejected COND code never reaches the phrase.
    assert(!sequencer.replace_phrase(0, {{{LinearStepKind::note, 0, 100, step_condition_codes}}, 1}));
}

SLATE_TEST(test_euclidean_pulse_condition_gates_the_driven_step) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    SharedTransport transport{};
    transport.initialize();
    configure_euclidean_source(sequencer, 1, SLATE_PARAMETER_LINEAR_MODE_LINEAR, 1, 1, 0,
                               SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_1);
    const LinearStep first{LinearStepKind::note, 1, 100};
    const LinearStep second{LinearStepKind::note, 2, 101};
    assert(sequencer.replace_phrase(1, {{first, second}, 2}));
    assert(sequencer.edit_euclidean_step(1, 0, SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION, discrete_value(condition_code(1, 2))));
    sequencer.start();
    LinearStep step{};
    EuclideanPulse pulse{};
    // Source n sits at loop n: the pulse passes on even loops. A failed pulse still consumes its step.
    for (uint8_t n = 0; n < 8; ++n) {
        assert(sequencer.take_euclidean_step(1, transport, step, pulse) == EuclideanAction::linear);
        assert(pulse.onset_tick == uint64_t{n} * grid_ticks_per_bar && pulse.loop == n);
        assert(pulse.silenced == (n % 2 == 1));
        assert(n % 2 == 1 ? step.kind == LinearStepKind::rest : step == first);
    }

    // The pulse and the step must both pass: the step sounds on odd loops, the pulse on even ones.
    SequencerRuntime both{};
    both.initialize();
    configure_euclidean_source(both, 0, SLATE_PARAMETER_LINEAR_MODE_LINEAR, 1, 1, 0,
                               SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_1);
    assert(both.replace_phrase(0, {{{LinearStepKind::note, 1, 100, condition_code(2, 2)}}, 1}));
    assert(both.edit_euclidean_step(0, 0, SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION, discrete_value(condition_code(1, 2))));
    both.start();
    for (uint8_t n = 0; n < 8; ++n) {
        assert(both.take_euclidean_step(0, transport, step, pulse) == EuclideanAction::linear);
        assert(step.kind == LinearStepKind::rest);
    }
}

SLATE_TEST(test_euclidean_direct_conditions_follow_the_source_position) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    SharedTransport transport{};
    transport.initialize();
    // One-bar loops: the loop count follows the bar, not the row.
    transport.publish_loop_settings(discrete_value(1), discrete_value(1));
    constexpr uint8_t steps = 3;
    configure_euclidean_source(sequencer, 0, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT, steps, steps, 0,
                               SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_1);
    assert(sequencer.edit_euclidean_step(0, 0, SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION, discrete_value(condition_code(1, 2))));
    assert(sequencer.edit_euclidean_step(0, 2, SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION, discrete_value(condition_code(1, 3))));
    sequencer.start();
    LinearStep step{};
    EuclideanPulse pulse{};
    uint32_t sounded = 0;
    for (uint8_t n = 0; n < 12; ++n) {
        const bool passes = n % steps == 0 ? n % 2 == 0 : n % steps == 2 ? n % 3 == 0 : true;
        const auto action = sequencer.take_euclidean_step(0, transport, step, pulse);
        assert(action == (passes ? EuclideanAction::direct : EuclideanAction::none));
        assert(pulse.silenced == !passes);
        sounded += passes;
        assert(sequencer.source_steps(0) == n + 1u && sequencer.consumed_events(0) == sounded);
    }

    // LOOP LEN AUTO: the count is the row's own pass, so a step tests the same loop for a whole pass.
    SequencerRuntime automatic{};
    automatic.initialize();
    SharedTransport row_transport{};
    row_transport.initialize();
    configure_euclidean_source(automatic, 0, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT, steps, steps, 0,
                               SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_1);
    assert(automatic.edit_euclidean_step(0, 0, SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION, discrete_value(condition_code(1, 2))));
    assert(automatic.edit_euclidean_step(0, 2, SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION, discrete_value(condition_code(1, 3))));
    automatic.start();
    for (uint8_t n = 0; n < 4u * 6u * steps; ++n) {
        const uint8_t pass = n / steps;
        const bool passes = n % steps == 0 ? pass % 2 == 0 : n % steps == 2 ? pass % 3 == 0 : true;
        const auto action = automatic.take_euclidean_step(0, row_transport, step, pulse);
        assert(action == (passes ? EuclideanAction::direct : EuclideanAction::none));
        assert(pulse.loop == pass && pulse.row_loops);
    }
    // Reset and START both set every row to the chosen loop; the Euclidean row adopts it at its next step.
    automatic.set_row_loops(2);
    assert(automatic.row_loop(0) == 2);
    (void)automatic.take_euclidean_step(0, row_transport, step, pulse);
    assert(pulse.loop == 2);
}

// LOOP LEN AUTO counts LINEAR phrase passes whatever the phrase length, so 1:8 plays once per eight passes.
SLATE_TEST(test_linear_conditions_count_phrase_passes_under_auto) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    SharedTransport transport{};
    transport.initialize();
    slate_parameter_value bars{};
    assert(transport.read_setting(SLATE_PARAMETER_TRANSPORT_LOOP_BARS, bars) && bars.discrete == 0);
    constexpr uint8_t length = 64;
    LinearPhrase phrase{};
    phrase.length = length;
    for (uint8_t index = 0; index < length; ++index)
        phrase.steps[index] = {LinearStepKind::note, 0, 100, condition_code(1, 8)};
    assert(sequencer.replace_phrase(0, phrase));
    assert(sequencer.write_setting(0, SLATE_PARAMETER_LINEAR_MODE, discrete_value(SLATE_PARAMETER_LINEAR_MODE_LINEAR)));
    sequencer.start();
    for (uint32_t n = 0; n < 16u * length; ++n) {
        const auto step = sequencer.take_step(0, transport);
        assert((step.kind == LinearStepKind::note) == ((n / length) % 8 == 0));
    }
}

SLATE_TEST(test_euclidean_direct_velocity_per_step_and_randomization) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    SharedTransport transport{};
    transport.initialize();
    constexpr uint8_t steps = 3;
    configure_euclidean_source(sequencer, 0, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT, steps, steps, 0,
                               SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_1);
    constexpr uint8_t authored[steps] = {1, 100, 127};
    const auto velocity = [](uint8_t value) { return discrete_value(value); };
    for (uint8_t step = 0; step < steps; ++step)
        assert(sequencer.edit_euclidean_step(0, step, SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY, velocity(authored[step])));
    assert(!sequencer.edit_euclidean_step(0, 0, SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY, velocity(0)));
    assert(!sequencer.edit_euclidean_step(0, 0, SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY, velocity(128)));
    assert(!sequencer.edit_euclidean_step(0, euclidean_step_capacity, SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY, velocity(90)));
    assert(!sequencer.edit_euclidean_step(0, 0, SLATE_PARAMETER_LINEAR_STEP_VELOCITY, velocity(90)));
    sequencer.start();

    // Without randomization each step plays its authored velocity, whatever its value.
    LinearStep step{};
    EuclideanPulse pulse{};
    for (uint8_t n = 0; n < 2u * steps; ++n) {
        assert(sequencer.take_euclidean_step(0, transport, step, pulse) == EuclideanAction::direct);
        assert(step.kind == LinearStepKind::note && step.velocity == authored[n % steps]);
    }

    // Randomized velocities stay in the useful range and scale with the amount.
    constexpr uint8_t low = 60, high = 120;
    assert(!sequencer.write_setting(0, SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM, velocity(101)));
    assert(sequencer.write_setting(0, SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM, velocity(100)));
    uint8_t lowest = UINT8_MAX, highest = 0;
    for (uint8_t n = 0; n < 240; ++n) {
        assert(sequencer.take_euclidean_step(0, transport, step, pulse) == EuclideanAction::direct);
        assert(step.velocity >= low && step.velocity <= high);
        lowest = std::min(lowest, step.velocity);
        highest = std::max(highest, step.velocity);
    }
    assert(lowest <= low + 5 && highest >= high - 5);

    // Half the amount moves a step of 100 only half the way toward the random target.
    SequencerRuntime half{};
    half.initialize();
    configure_euclidean_source(half, 0, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT, 1, 1, 0,
                               SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_1);
    assert(half.write_setting(0, SLATE_PARAMETER_EUCLIDEAN_VELOCITY_RANDOM, velocity(50)));
    half.start();
    for (uint8_t n = 0; n < 240; ++n) {
        assert(half.take_euclidean_step(0, transport, step, pulse) == EuclideanAction::direct);
        assert(step.velocity >= 80 && step.velocity <= 110);
    }

    // The pulse velocity is a pure function: no amount keeps the velocity and the range clamps extremes.
    uint32_t state = 1;
    assert(randomized_euclidean_velocity(1, 0, state) == 1 && state == 1);
    for (uint8_t amount = 1; amount <= 100; ++amount)
        for (const uint8_t base : {uint8_t{1}, uint8_t{60}, uint8_t{127}}) {
            const auto played = randomized_euclidean_velocity(base, amount, state);
            assert(played >= low && played <= high);
        }
}

struct EuclideanOnset {
    uint64_t tick;
    bool silenced;
    EuclideanAction action;
    bool operator==(const EuclideanOnset& other) const {
        return tick == other.tick && silenced == other.silenced && action == other.action;
    }
};

// Plays source steps until the source passes `until_tick`, recording every masked onset.
void play_euclidean_until(SequencerRuntime& sequencer, const SharedTransport& transport, uint64_t until_tick,
                          EuclideanOnset* record, uint16_t& count) {
    LinearStep step{};
    for (;;) {
        EuclideanPulse pulse{UINT64_MAX, 0, false, false};
        const auto action = sequencer.take_euclidean_step(0, transport, step, pulse);
        if (pulse.onset_tick != UINT64_MAX) {
            record[count++] = {pulse.onset_tick, pulse.silenced, action};
            if (pulse.onset_tick >= until_tick) return;
        } else if (sequencer.source_steps(0) > 4096u) {
            return;
        }
    }
}

SLATE_TEST(test_euclidean_phase_survives_an_edit_and_its_restore) {
    constexpr int32_t division = SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_2;
    constexpr int32_t edited_division = SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_4;
    constexpr int32_t steps = 8;
    constexpr int32_t pulses = 5;
    constexpr int32_t rotation = 2;
    struct Edit {
        uint32_t parameter;
        int32_t original;
        int32_t edited;
    };
    const Edit edits[] = {
        {SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION, division, edited_division},
        {SLATE_PARAMETER_EUCLIDEAN_STEPS, steps, 6},
        {SLATE_PARAMETER_EUCLIDEAN_PULSES, pulses, 3},
        {SLATE_PARAMETER_EUCLIDEAN_ROTATION, rotation, 4},
        {SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK, 0, 1},
        {SLATE_PARAMETER_EUCLIDEAN_MUTE, 0, 1},
    };
    constexpr uint64_t edit_tick = 8ull * grid_ticks_per_bar;
    constexpr uint64_t restore_tick = 12ull * grid_ticks_per_bar;
    constexpr uint64_t end_tick = 24ull * grid_ticks_per_bar;
    // Onsets from one bar after the restore are on the grid of the original rhythm again.
    constexpr uint64_t compare_tick = restore_tick + grid_ticks_per_bar;
    constexpr uint16_t record_capacity = 512;
    SharedTransport transport{};
    transport.initialize();
    static EuclideanOnset reference[record_capacity];
    static EuclideanOnset edited[record_capacity];
    const auto build = [&](SequencerRuntime& sequencer) {
        sequencer.initialize();
        configure_euclidean_source(sequencer, 0, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT, steps, pulses,
                                   rotation, division);
        for (uint8_t step = 0; step < steps; ++step)
            assert(sequencer.edit_euclidean_step(0, step, SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION, discrete_value(condition_code(1 + step % 2, 2))));
        sequencer.start();
    };
    SequencerRuntime base{};
    build(base);
    uint16_t reference_count = 0;
    play_euclidean_until(base, transport, end_tick, reference, reference_count);
    for (const auto& edit : edits) {
        SequencerRuntime sequencer{};
        build(sequencer);
        uint16_t count = 0;
        play_euclidean_until(sequencer, transport, edit_tick, edited, count);
        assert(sequencer.write_setting(0, edit.parameter, discrete_value(edit.edited)));
        play_euclidean_until(sequencer, transport, restore_tick, edited, count);
        assert(sequencer.write_setting(0, edit.parameter, discrete_value(edit.original)));
        play_euclidean_until(sequencer, transport, end_tick, edited, count);
        uint16_t matched = 0;
        uint16_t expected = 0;
        for (uint16_t i = 0; i < reference_count; ++i)
            if (reference[i].tick >= compare_tick && reference[i].tick < end_tick) ++expected;
        for (uint16_t i = 0; i < count; ++i) {
            if (edited[i].tick < compare_tick || edited[i].tick >= end_tick) continue;
            bool found = false;
            for (uint16_t j = 0; j < reference_count && !found; ++j) found = reference[j] == edited[i];
            assert(found);
            ++matched;
        }
        assert(matched == expected && expected != 0);
    }
}

SLATE_TEST(test_euclidean_driven_acid_spends_its_pitch_on_a_failed_pulse) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    SharedTransport transport{};
    transport.initialize();
    configure_euclidean_source(sequencer, 0, SLATE_PARAMETER_LINEAR_MODE_ACID, 1, 1, 0,
                               SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_1);
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 4;
    for (uint8_t position = 0; position < pattern.length; ++position) {
        pattern.timing[position] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        pattern.pitch[position] = acid_pack_pitch(position, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    }
    PatternRevision revision{};
    assert(sequencer.acid_slot_revision(0, 0, revision));
    assert(sequencer.set_acid_working_pattern(0, revision, pattern));
    assert(sequencer.acid_slot_revision(0, 0, revision));
    assert(sequencer.queue_acid_slot(0, revision) && sequencer.adopt_acid_queue_stopped(0));
    assert(sequencer.edit_euclidean_step(0, 0, SLATE_PARAMETER_EUCLIDEAN_STEP_CONDITION, discrete_value(condition_code(1, 2))));
    sequencer.start();
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    LinearStep step{};
    EuclideanPulse pulse{};
    AcidInterpretedEvent event{};
    bool launched = false;
    for (uint8_t n = 0; n < 8; ++n) {
        assert(sequencer.take_euclidean_step(0, transport, step, pulse) == EuclideanAction::acid);
        assert(sequencer.take_euclidean_acid_event(0, pulse, pitch_service, 60, 1, event, launched));
        // Odd loops fail the pulse: the pattern still advances, so sounding steps land on even positions.
        if (n % 2 == 1) {
            assert(event.action.step_kind == StepKind::rest);
        } else {
            assert(event.action.step_kind == StepKind::note && event.pitch_position == n % pattern.length);
            assert(event.action.pitch.key == 60 + event.pitch_position);
        }
    }
}

SLATE_TEST(test_sequencer_idempotent_settings_preserve_session_and_revisions) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    assert(sequencer.write_setting(0, SLATE_PARAMETER_LINEAR_MODE,
                                   discrete_value(SLATE_PARAMETER_LINEAR_MODE_LINEAR)));
    assert(sequencer.write_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER,
                                   discrete_value(SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE)));
    SharedTransport transport{};
    transport.initialize();
    transport.command(TransportCommand::start, 0);
    DirectInputSelection selected{};
    selected.raw_key = 60;
    selected.velocity = 100;
    selected.port = SLATE_MIDI_USB;
    selected.valid = true;
    LinearStep step{};
    assert(sequencer.note_on(0, selected, transport, 0, step) == LinearNoteResult::root);
    uint8_t root = 0;
    assert(sequencer.note_session_root(0, root) && root == 60);
    const auto settings_revision = sequencer.content_revision(0);
    assert(sequencer.write_setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER,
                                   discrete_value(SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE)));
    assert(sequencer.content_revision(0) == settings_revision &&
           sequencer.note_session_root(0, root) && root == 60);

    const auto* prepared = sequencer.prepared_euclidean(0);
    assert(prepared != nullptr);
    const auto prepared_revision = prepared->working_revision;
    const auto euclidean_content_revision = sequencer.content_revision(0);
    slate_parameter_value pulses{};
    assert(sequencer.read_setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, pulses));
    assert(sequencer.write_setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, pulses));
    assert(sequencer.content_revision(0) == euclidean_content_revision &&
           sequencer.prepared_euclidean(0)->working_revision == prepared_revision);
}

SLATE_TEST(test_sequencer_intent_methods) {
    SequencerRuntime seq{};
    seq.initialize();

    assert(!seq.library_queue_pending(0));
    assert(!seq.library_queue_pending(direct_midi_timbre_count));
    const LibraryPlaybackSource src{static_cast<uint8_t>(preset::Kind::acid_pattern), 1, 2, true};
    seq.queue_library_source(0, src);
    assert(seq.library_queue_pending(0));
    assert(seq.queued_library_source(0).valid);
    seq.cancel_library_queue(0);
    assert(!seq.library_queue_pending(0));

    assert(seq.can_replace_working_linear(0, false));
    assert(!seq.can_replace_working_linear(direct_midi_timbre_count, false));
    EuclideanSettings euc{};
    assert(seq.euclidean_settings(0, euc));
    assert(seq.can_replace_working_euclidean(0, euc));
    assert(!seq.can_replace_working_euclidean(direct_midi_timbre_count, euc));

    assert(seq.set_acid_authored_root(0, 62));
    assert(seq.acid_resident(0)->authored_root == 62);
    assert(!seq.set_acid_authored_root(direct_midi_timbre_count, 60));

    AcidPatternPayload stored{};
    assert(initialize_acid_pattern(stored));
    stored.pitch[0] = acid_pack_pitch(5, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, true, false);
    const auto original_pitch = seq.acid_resident(0)->payloads[1].pitch[0];
    seq.swap_acid_working_slot(0, 1, stored);
    assert(seq.acid_resident(0)->payloads[1].pitch[0] ==
           acid_pack_pitch(5, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, true, false));
    assert(stored.pitch[0] == original_pitch);

    const auto rev_before = seq.acid_resident(0)->content_revision;
    const auto inc_before = seq.acid_resident(0)->slot_incarnation[2];
    seq.publish_acid_project_timbre(0, 64, 2);
    assert(seq.acid_resident(0)->authored_root == 64);
    assert(seq.acid_resident(0)->playing.valid && seq.acid_resident(0)->playing.slot == 2);
    assert(seq.acid_resident(0)->slot_incarnation[2] == inc_before + 1);
    assert(seq.acid_resident(0)->content_revision == rev_before + 1);
}
}  // namespace
