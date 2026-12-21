/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "block_handoff/support.h"

namespace {
SLATE_TEST(test_acid_default_and_cleared_patterns_play_on_start) {
    constexpr uint8_t timbre = 0;
    constexpr uint8_t slot = 0;
    constexpr uint8_t default_c3_key = 48;
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    live.setting(timbre, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);

    AcidPatternPayload initial{};
    assert(handoff.copy_acid_working_pattern(timbre, slot, initial));
    for (const auto kind : initial.timing) assert(kind == SLATE_PARAMETER_ACID_TIME_KIND_NOTE);
    live.start();
    live.through(0);
    assert(handoff.gate_open(timbre) && live.admissions() == 1 && live.key() == default_c3_key);
    assert(live.audible());
    live.through(acid_straight_event_ticks);
    assert(handoff.gate_open(timbre) && live.admissions() == 2 && live.key() == default_c3_key);

    handoff.command_transport(TransportCommand::stop);
    live.block();
    assert(handoff.edit_acid_pattern_field(timbre, live.acid_revision(timbre, slot), 0,
        SLATE_PARAMETER_ACID_TIME_KIND, discrete_value(SLATE_PARAMETER_ACID_TIME_KIND_REST)));
    live.start();
    live.through(0);
    assert(!handoff.gate_open(timbre) && live.admissions() == 2);

    handoff.command_transport(TransportCommand::stop);
    live.block();
    assert(handoff.clear_acid_working_slot(timbre, live.acid_revision(timbre, slot)));
    AcidPatternPayload cleared{};
    assert(handoff.copy_acid_working_pattern(timbre, slot, cleared));
    for (uint16_t index = 0; index < acid_pattern_payload_bytes; ++index)
        assert(acid_pattern_byte(cleared, index) == acid_pattern_byte(initial, index));
    live.start();
    live.through(0);
    assert(handoff.gate_open(timbre) && live.admissions() == 3 && live.key() == default_c3_key);
}

SLATE_TEST(test_acid_clock_root_ties_publication_and_exact_release) {
    LinearRenderFixture live(EngineId::acid);
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_ACID_ROOT, 48);

    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 3;
    pattern.grid = SLATE_PARAMETER_ACID_GRID_STRAIGHT;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
    pattern.timing[2] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.pitch[0] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, true);
    pattern.pitch[1] = acid_pack_pitch(7, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    live.set_acid_pattern(0, 0, pattern);

    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
    usb_note(live.midi, 60, live.now());
    live.block();
    usb_note_off(live.midi, 60, live.now());
    live.block();
    assert(live.admissions() == 0 && live.handoff.acid_playhead(0) == UINT8_MAX);

    live.start();
    const auto first_sample = live.sample(0);
    live.before(first_sample);
    const auto first_block = handoff.next_sample();
    live.block();
    assert(live.admissions() == 1 && live.key() == 60 && handoff.gate_open(0));
    assert(live.handoff.acid_playhead(0) == 0 &&
           BlockHandoffTestAccess::last_admission_frame_offset(handoff) == first_sample - first_block);

    AcidPatternPayload edited{};
    assert(handoff.copy_acid_working_pattern(0, 0, edited));
    edited.pitch[1] = acid_pack_pitch(5, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    live.set_acid_pattern(0, 0, edited);
    assert(handoff.acid_pending_class(0) == LinearPublication::content);
    live.through(24);
    assert(handoff.gate_open(0)); // Slide bridges the outgoing NOTE into the TIE.
    live.through(48);
    assert(handoff.acid_pending_class(0) == LinearPublication::none &&
           handoff.acid_playhead(0) == 1 && handoff.gate_open(0));
    live.through(72);
    assert(handoff.gate_open(0)); // The TIE bridges the slide into the next NOTE.

    const auto second_sample = live.sample(96);
    live.before(second_sample);
    const auto second_block = handoff.next_sample();
    live.block();
    assert(live.admissions() == 2 && live.key() == 65 && handoff.gate_open(0));
    assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) == second_sample - second_block);
    assert(handoff.acid_playhead(0) == 2);

    auto expected = live.acid_revision(0, 0);
    assert(handoff.edit_acid_pattern_field(0, expected, 0, SLATE_PARAMETER_ACID_LENGTH,
                                           discrete_value(2)));
    assert(handoff.acid_pending_class(0) == LinearPublication::structural);
    slate_parameter_value length{};
    assert(handoff.read_performance_setting(0, SLATE_PARAMETER_ACID_LENGTH, length) && length.discrete == 2);

    auto release_position = handoff.transport().position(second_sample);
    release_position.tick += slate::acid_straight_gate_ticks;
    slate::TransportDue release_due{};
    assert(handoff.transport().due(release_position, handoff.next_sample(),
                                   handoff.next_sample() + 4096, release_due));
    const auto release_sample = release_due.sample;
    live.before(release_sample);
    const auto release_block = handoff.next_sample();
    live.block();
    assert(!handoff.gate_open(0) && live.admissions() == 2);
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == release_sample - release_block);

    handoff.retire_midi_groups(SLATE_MIDI_USB, midi_group_bit(preset::MidiGroup::notes));
    const auto wrap_sample = live.sample(144);
    live.before(wrap_sample);
    const auto wrap_block = handoff.next_sample();
    live.block();
    const auto* resident = handoff.acid_resident(0);
    assert(resident != nullptr && resident->playing.valid && resident->playing.slot == 0);
    assert(resident->active_pattern().length == 2 && handoff.acid_pending_class(0) == LinearPublication::none);
    assert(live.admissions() == 3 && live.key() == 48 && handoff.gate_open(0));
    assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) == wrap_sample - wrap_block);
}

SLATE_TEST(test_acid_euclidean_zero_pulses_queue_and_slot_handoff) {
    constexpr uint32_t source_division_denominator = 96;
    constexpr uint32_t source_ticks = slate::grid_ticks_per_whole_note / source_division_denominator;
    LinearRenderFixture live(EngineId::acid);
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_ACID_ROOT, 48);

    AcidPatternPayload playing{};
    assert(initialize_acid_pattern(playing));
    playing.length = 1;
    playing.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    playing.pitch[0] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, true);
    live.set_acid_pattern(0, 0, playing);

    AcidPatternPayload queued{};
    assert(initialize_acid_pattern(queued));
    queued.length = 3;
    queued.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
    queued.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_REST;
    queued.timing[2] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    queued.pitch[0] = acid_pack_pitch(4, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    live.set_acid_pattern(0, 1, queued);

    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                 SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_96);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 1);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 0);
    assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
    live.start();

    live.through(12);
    assert(live.admissions() == 0 && handoff.acid_playhead(0) == UINT8_MAX);
    const auto slot_one = live.acid_revision(0, 1);
    assert(handoff.queue_acid_slot(0, slot_one));
    const auto* resident = handoff.acid_resident(0);
    assert(resident != nullptr && resident->queued.valid && resident->playing.slot == 0);
    const auto content_revision = resident->content_revision;
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 0);
    resident = handoff.acid_resident(0);
    assert(resident->content_revision == content_revision);

    live.through(12);
    assert(live.admissions() == 0 && handoff.acid_playhead(0) == UINT8_MAX &&
           handoff.acid_resident(0)->queued.valid && handoff.acid_resident(0)->playing.slot == 0);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 1);

    const auto first_pulse = live.sample(2u * source_ticks);
    live.before(first_pulse);
    const auto first_block = handoff.next_sample();
    live.block();
    assert(live.admissions() == 1 && live.key() == 48 && handoff.gate_open(0));
    assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) == first_pulse - first_block);
    assert(handoff.acid_playhead(0) == 0 && handoff.acid_resident(0)->queued.valid);

    const auto launch_sample = live.sample(3u * source_ticks);
    live.before(launch_sample);
    const auto launch_block = handoff.next_sample();
    live.block();
    resident = handoff.acid_resident(0);
    assert(resident->playing.valid && resident->playing.slot == 1 && !resident->queued.valid);
    assert(!handoff.gate_open(0) && live.admissions() == 1); // A new slot starts with a cold TIE.
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == launch_sample - launch_block);

    live.through(4u * source_ticks);
    assert(live.admissions() == 1 && handoff.acid_playhead(0) == 1); // REST consumes timing, not pitch.
    const auto resumed_sample = live.sample(5u * source_ticks);
    live.before(resumed_sample);
    const auto resumed_block = handoff.next_sample();
    live.block();
    assert(live.admissions() == 2 && live.key() == 52 && handoff.gate_open(0));
    assert(handoff.acid_playhead(0) == 2 &&
           BlockHandoffTestAccess::last_admission_frame_offset(handoff) == resumed_sample - resumed_block);
}

SLATE_TEST(test_acid_stop_start_keeps_queue_until_playing_pattern_wrap) {
    LinearRenderFixture live(EngineId::acid);
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_ACID_ROOT, 48);

    AcidPatternPayload playing{};
    assert(initialize_acid_pattern(playing));
    playing.length = 2;
    playing.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    playing.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    playing.pitch[0] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    playing.pitch[1] = acid_pack_pitch(2, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    live.set_acid_pattern(0, 0, playing);

    AcidPatternPayload queued{};
    assert(initialize_acid_pattern(queued));
    queued.length = 2;
    queued.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    queued.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    queued.pitch[0] = acid_pack_pitch(7, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    queued.pitch[1] = acid_pack_pitch(9, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    live.set_acid_pattern(0, 1, queued);

    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
    live.start();
    live.through(0);
    live.through(acid_straight_event_ticks);
    assert(live.key() == 50 && handoff.acid_playhead(0) == 1);

    const auto slot_one = live.acid_revision(0, 1);
    assert(handoff.select_acid_editor_slot(0, slot_one));
    assert(handoff.queue_acid_slot(0, slot_one));
    assert(handoff.acid_resident(0)->queued.valid && handoff.acid_resident(0)->playing.slot == 0);

    handoff.command_transport(TransportCommand::stop);
    live.block();
    assert(handoff.acid_resident(0)->queued.valid && handoff.acid_resident(0)->playing.slot == 0);
    live.start();
    live.through(0);
    assert(live.key() == 48 && handoff.acid_resident(0)->queued.valid &&
           handoff.acid_resident(0)->playing.slot == 0);
    live.through(acid_straight_event_ticks);
    assert(live.key() == 50 && handoff.acid_resident(0)->queued.valid &&
           handoff.acid_resident(0)->playing.slot == 0);
    live.through(2u * acid_straight_event_ticks);
    assert(live.key() == 55 && !handoff.acid_resident(0)->queued.valid &&
           handoff.acid_resident(0)->playing.slot == 1);
}

SLATE_TEST(test_project_metadata_resets_acid_interpreter) {
    LinearRenderFixture live(EngineId::acid);
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);

    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 2;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    live.set_acid_pattern(0, 0, pattern);
    assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
    live.start();
    live.through(0);
    live.through(acid_straight_event_ticks);
    assert(handoff.acid_playhead(0) == 1);
    handoff.command_transport(TransportCommand::stop);
    live.block();

    preset::Candidate candidate{};
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre)
        for (const auto& field : preset::project_timbre)
            assert(slate_parameter_default(field.parameter, timbre,
                                           &candidate.project_part[timbre][field.index]));
    BlockHandoffTestAccess::publish_project_candidate_metadata(handoff, candidate);

    const auto* resident = handoff.acid_resident(0);
    assert(resident != nullptr && resident->playing.valid && resident->playing.slot == 0 &&
           !resident->queued.valid);
    assert(handoff.acid_playhead(0) == UINT8_MAX);
}

constexpr EngineId all_engines[] = {EngineId::subtractive, EngineId::acid, EngineId::wavetable, EngineId::fm};

SLATE_TEST(test_acid_clock_triplet_deadlines_on_each_engine) {
    for (const auto engine : all_engines) {
        LinearRenderFixture live(engine);
        auto& handoff = live.handoff;
        live.setting(0, SLATE_PARAMETER_ACID_ROOT, 48);
        AcidPatternPayload pattern{};
        assert(initialize_acid_pattern(pattern));
        pattern.length = 2;
        pattern.grid = SLATE_PARAMETER_ACID_GRID_TRIPLET;
        pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        pattern.pitch[0] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        pattern.pitch[1] = acid_pack_pitch(7, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        live.set_acid_pattern(0, 0, pattern);
        live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
        live.start();

        live.through(0);
        assert(live.admissions() == 1 && live.key() == 48 && handoff.gate_open(0));
        live.through(39);
        assert(handoff.gate_open(0));
        const auto release_sample = live.sample(40);
        live.before(release_sample);
        const auto release_block = handoff.next_sample();
        assert(handoff.gate_open(0));
        live.block();
        assert(!handoff.gate_open(0) && live.admissions() == 1);
        assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == release_sample - release_block);

        const auto next_note_sample = live.sample(64);
        live.before(next_note_sample);
        const auto next_note_block = handoff.next_sample();
        assert(!handoff.gate_open(0));
        live.block();
        assert(handoff.gate_open(0) && live.admissions() == 2 && live.key() == 55);
        assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) == next_note_sample - next_note_block);
    }
}

// NOTE, REST, TIE, Accent and connected Slide reach every engine as the same shared actions.
SLATE_TEST(test_native_acid_semantics_on_each_engine) {
    constexpr uint8_t root = 48;
    constexpr uint8_t fifth = 7;
    constexpr uint8_t second = 2;
    for (const auto engine : all_engines) {
        LinearRenderFixture live(engine);
        auto& handoff = live.handoff;
        live.setting(0, SLATE_PARAMETER_ACID_ROOT, root);
        AcidPatternPayload pattern{};
        assert(initialize_acid_pattern(pattern));
        pattern.length = 5;
        pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        pattern.timing[2] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
        pattern.timing[3] = SLATE_PARAMETER_ACID_TIME_KIND_REST;
        pattern.timing[4] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        pattern.pitch[0] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, true, true);
        pattern.pitch[1] = acid_pack_pitch(fifth, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        pattern.pitch[2] = acid_pack_pitch(second, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        live.set_acid_pattern(0, 0, pattern);
        live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
        live.start();

        live.through(0);
        assert(live.admissions() == 1 && live.key() == root && handoff.gate_open(0));
        assert(BlockHandoffTestAccess::last_admission_flags(handoff) == accent);
        live.through(acid_straight_gate_ticks);
        assert(live.audible());

        live.through(acid_straight_event_ticks);
        assert(live.admissions() == 2 && live.key() == root + fifth && handoff.gate_open(0));
        assert(BlockHandoffTestAccess::last_admission_flags(handoff) == (gate_continuous | slide));

        live.through(2u * acid_straight_event_ticks);
        assert(live.admissions() == 2 && handoff.gate_open(0)); // TIE keeps the live articulation without a new note.
        live.through(2u * acid_straight_event_ticks + acid_straight_gate_ticks);
        assert(live.audible());

        live.through(3u * acid_straight_event_ticks);
        assert(live.admissions() == 2 && !handoff.gate_open(0)); // REST closes the gate.

        live.through(4u * acid_straight_event_ticks);
        assert(live.admissions() == 3 && live.key() == root + second && handoff.gate_open(0));
        assert(BlockHandoffTestAccess::last_admission_flags(handoff) == 0); // A note after REST is cold and plain.
    }
}

SLATE_TEST(test_acid_terminal_ties_expire_and_cold_ties_stay_silent) {
    struct GridCase { uint8_t grid; uint16_t event_ticks; uint16_t gate_ticks; };
    const GridCase cases[] = {{SLATE_PARAMETER_ACID_GRID_STRAIGHT, acid_straight_event_ticks,
                               acid_straight_gate_ticks},
                              {SLATE_PARAMETER_ACID_GRID_TRIPLET, acid_triplet_event_ticks,
                               acid_triplet_gate_ticks}};
    for (const auto& grid : cases) {
        LinearRenderFixture live(EngineId::acid);
        AcidPatternPayload pattern{};
        assert(initialize_acid_pattern(pattern));
        pattern.length = 3;
        pattern.grid = grid.grid;
        pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
        pattern.timing[2] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
        live.set_acid_pattern(0, 0, pattern);
        live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        assert(live.handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
        live.start();
        live.through(0);
        assert(live.handoff.gate_open(0) && live.admissions() == 1);
        live.through(grid.event_ticks);
        assert(live.handoff.gate_open(0) && live.admissions() == 1);
        live.through(2u * grid.event_ticks);
        assert(live.handoff.gate_open(0) && live.admissions() == 1);

        const uint32_t deadline_tick = 2u * grid.event_ticks + grid.gate_ticks;
        live.through(deadline_tick - 1u);
        assert(live.handoff.gate_open(0));
        auto deadline_position = live.handoff.transport().position(
            live.sample(2u * grid.event_ticks));
        deadline_position.tick += grid.gate_ticks;
        slate::TransportDue deadline_due{};
        assert(live.handoff.transport().due(deadline_position, live.handoff.next_sample(),
                                             live.handoff.next_sample() + 4096, deadline_due));
        const auto deadline_sample = deadline_due.sample;
        live.before(deadline_sample);
        const auto deadline_block = live.handoff.next_sample();
        live.block();
        assert(!live.handoff.gate_open(0) && live.admissions() == 1);
        assert(BlockHandoffTestAccess::last_release_frame_offset(live.handoff) ==
               deadline_sample - deadline_block);
    }

    LinearRenderFixture cold(EngineId::acid);
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 1;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
    cold.set_acid_pattern(0, 0, pattern);
    cold.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    assert(cold.handoff.queue_acid_slot(0, cold.acid_revision(0, 0)));
    cold.start();
    cold.through(0);
    assert(cold.admissions() == 0 && !cold.handoff.gate_open(0));
}

SLATE_TEST(test_acid_physical_roots_ignore_sustain_and_scope_source_loss) {
    LinearRenderFixture live(EngineId::acid);
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_ACID_ROOT, 48);
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 4;
    for (uint8_t position = 0; position < pattern.length; ++position)
        pattern.timing[position] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    live.set_acid_pattern(0, 0, pattern);
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));

    din_note(live.midi, 60, live.now());
    live.block();
    usb_note(live.midi, 72, live.now());
    live.block();
    live.usb_cc(SLATE_MIDI_CC_SUSTAIN, SLATE_MIDI_CC64_PRESSED_VALUE);
    live.block();
    usb_note_off(live.midi, 72, live.now());
    live.block();
    auto physical = BlockHandoffTestAccess::physical_selection(handoff, 0);
    assert(physical.valid && physical.raw_key == 60 && handoff.input_metrics(0).held_count == 2);

    live.start();
    live.through(0);
    assert(live.admissions() == 1 && live.key() == 60); // Sustain-retained 72 is not a physical root.

    din_note_off(live.midi, 60, live.now());
    live.block();
    physical = BlockHandoffTestAccess::physical_selection(handoff, 0);
    assert(!physical.valid);
    live.through(48);
    assert(live.admissions() == 2 && live.key() == 72); // Fall back to the last physically selected root.

    live.usb_cc(SLATE_MIDI_CC_ALL_NOTES_OFF, 0);
    live.block();
    assert(!BlockHandoffTestAccess::physical_selection(handoff, 0).valid);
    live.through(96);
    assert(live.admissions() == 3 && live.key() == 72); // CC123 and CC64 do not alter the retained root.

    live.usb_cc(SLATE_MIDI_CC_ALL_SOUND_OFF, 0);
    live.block();
    live.through(144);
    assert(live.admissions() == 4 && live.key() == 48); // CC120 removes only USB root provenance.

    din_note(live.midi, 55, live.now());
    live.block();
    usb_note(live.midi, 80, live.now());
    live.block();
    handoff.retire_midi_groups(SLATE_MIDI_USB, midi_group_bit(preset::MidiGroup::notes));
    live.through(192);
    assert(live.admissions() == 5 && live.key() == 55); // USB loss falls back to held DIN root.
}

SLATE_TEST(test_acid_held_root_capacity_evicts_oldest_physical_key) {
    LinearRenderFixture live(EngineId::acid);
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 1;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    live.set_acid_pattern(0, 0, pattern);
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    assert(live.handoff.queue_acid_slot(0, live.acid_revision(0, 0)));

    for (uint8_t index = 0; index <= direct_held_note_capacity; ++index) {
        usb_note(live.midi, static_cast<uint8_t>(48 + index), live.now());
        live.block();
    }
    assert(live.handoff.input_metrics(0).held_count == direct_held_note_capacity);
    auto selected = BlockHandoffTestAccess::physical_selection(live.handoff, 0);
    assert(selected.valid && selected.raw_key == 48 + direct_held_note_capacity);
    usb_note_off(live.midi, static_cast<uint8_t>(48 + direct_held_note_capacity), live.now());
    live.block();
    selected = BlockHandoffTestAccess::physical_selection(live.handoff, 0);
    assert(selected.valid && selected.raw_key == 47 + direct_held_note_capacity);

    live.start();
    live.through(0);
    assert(live.admissions() == 1 && live.key() == 47 + direct_held_note_capacity);
}

SLATE_TEST(test_acid_euclidean_live_masks_release_and_timbre_isolation) {
    LinearRenderFixture live(EngineId::acid);
    auto& handoff = live.handoff;
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        live.setting(timbre, SLATE_PARAMETER_ACID_ROOT, timbre == 0 ? 48 : 72);
        AcidPatternPayload pattern{};
        assert(initialize_acid_pattern(pattern));
        pattern.length = 1;
        pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        pattern.pitch[0] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        live.set_acid_pattern(timbre, 0, pattern);
        live.setting(timbre, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        live.setting(timbre, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN);
        live.setting(timbre, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                     SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_96);
        live.setting(timbre, SLATE_PARAMETER_EUCLIDEAN_STEPS, 8);
        live.setting(timbre, SLATE_PARAMETER_EUCLIDEAN_PULSES, 3);
        assert(handoff.queue_acid_slot(timbre, live.acid_revision(timbre, 0)));
    }
    live.start();
    live.through(0);
    assert(live.admissions() == 2 && live.key() == 72 && handoff.gate_open(0) && handoff.gate_open(1));
    live.through(23);
    assert(live.admissions() == 2 && handoff.gate_open(0) && handoff.gate_open(1));

    const auto adjacent_pulse = live.sample(24);
    live.before(adjacent_pulse);
    const auto adjacent_block = handoff.next_sample();
    live.block();
    assert(live.admissions() == 4 && handoff.gate_open(0) && handoff.gate_open(1));
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == adjacent_pulse - adjacent_block &&
           BlockHandoffTestAccess::last_admission_frame_offset(handoff) == adjacent_pulse - adjacent_block);

    live.through(48);
    assert(live.admissions() == 6 && live.key() == 72);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 4);
    live.setting(1, SLATE_PARAMETER_EUCLIDEAN_PULSES, 0);
    live.through(56);
    assert(live.admissions() == 6 && handoff.gate_open(0) && handoff.gate_open(1));
    live.through(64);
    assert(live.admissions() == 7 && live.key() == 48 && handoff.gate_open(0) && handoff.gate_open(1));

    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 8);
    const auto quiet_release = live.sample(72);
    live.before(quiet_release);
    const auto quiet_block = handoff.next_sample();
    live.block();
    assert(live.admissions() == 8 && live.key() == 48 && handoff.gate_open(0) && !handoff.gate_open(1));
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == quiet_release - quiet_block &&
           BlockHandoffTestAccess::last_admission_frame_offset(handoff) == quiet_release - quiet_block);

    const auto full_pulse = live.sample(80);
    live.before(full_pulse);
    const auto full_block = handoff.next_sample();
    live.block();
    assert(live.admissions() == 9 && live.key() == 48 && handoff.gate_open(0) && !handoff.gate_open(1));
    assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) == full_pulse - full_block);
}

SLATE_TEST(test_acid_song_position_reanchors_without_resetting_pattern_cursor) {
    LinearRenderFixture live(EngineId::acid);
    auto& handoff = live.handoff;
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 3;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[2] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.pitch[0] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    pattern.pitch[1] = acid_pack_pitch(2, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    live.set_acid_pattern(0, 0, pattern);
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
    live.start();
    live.through(0);
    assert(live.admissions() == 1 && handoff.acid_playhead(0) == 0);

    BlockHandoffTestAccess::set_song_position(handoff, 1);
    const auto spp_sample = handoff.next_sample();
    live.block();
    assert(live.admissions() == 1 && !handoff.gate_open(0) && handoff.acid_playhead(0) == 0);
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == 0);
    assert(handoff.next_sample() == spp_sample + SLATE_AUDIO_BLOCK_FRAMES);

    const auto next_acid_tick = slate::grid_ticks_per_song_position + slate::acid_straight_event_ticks;
    slate::TransportDue next_acid_due{};
    assert(handoff.transport().due(next_acid_tick, handoff.next_sample(),
                                   handoff.next_sample() + 4096, next_acid_due));
    live.before(next_acid_due.sample);
    const auto next_block = handoff.next_sample();
    live.block();
    assert(live.admissions() == 2 && live.key() == 50 && handoff.acid_playhead(0) == 1);
    assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) == next_acid_due.sample - next_block);
}

SLATE_TEST(test_acid_indexed_field_edits_validate_capture_and_publication) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    assert(sequencer.write_setting(0, SLATE_PARAMETER_LINEAR_MODE,
                                   discrete_value(SLATE_PARAMETER_LINEAR_MODE_ACID)));
    PatternRevision capture{};
    assert(sequencer.acid_slot_revision(0, 0, capture));
    assert(sequencer.queue_acid_slot(0, capture) && sequencer.adopt_acid_queue_stopped(0));

    assert(sequencer.edit_acid_pattern_field(0, capture, 3, SLATE_PARAMETER_ACID_PITCH_NOTE,
                                             discrete_value(7)));
    assert(sequencer.acid_pending_class(0) == LinearPublication::content);
    assert(!sequencer.edit_acid_pattern_field(0, capture, 3, SLATE_PARAMETER_ACID_PITCH_NOTE,
                                              discrete_value(8)));
    assert(sequencer.acid_slot_revision(0, 0, capture) && capture.revision == 1);
    assert(sequencer.edit_acid_pattern_field(0, capture, 3, SLATE_PARAMETER_ACID_PITCH_NOTE,
                                             discrete_value(7)));
    PatternRevision unchanged{};
    assert(sequencer.acid_slot_revision(0, 0, unchanged) && unchanged.revision == capture.revision);

    assert(sequencer.edit_acid_pattern_field(0, capture, 3, SLATE_PARAMETER_ACID_PITCH_OCTAVE,
                                             discrete_value(SLATE_PARAMETER_ACID_PITCH_OCTAVE_PLUS_ONE)));
    assert(sequencer.acid_slot_revision(0, 0, capture));
    assert(sequencer.edit_acid_pattern_field(0, capture, 3, SLATE_PARAMETER_ACID_PITCH_ACCENT,
                                             discrete_value(1)));
    assert(sequencer.acid_slot_revision(0, 0, capture));
    assert(sequencer.edit_acid_pattern_field(0, capture, 3, SLATE_PARAMETER_ACID_PITCH_SLIDE,
                                             discrete_value(1)));
    assert(sequencer.acid_slot_revision(0, 0, capture));
    assert(sequencer.edit_acid_pattern_field(0, capture, 5, SLATE_PARAMETER_ACID_TIME_KIND,
                                             discrete_value(SLATE_PARAMETER_ACID_TIME_KIND_REST)));
    assert(sequencer.acid_slot_revision(0, 0, capture));

    AcidPatternPayload pattern{};
    assert(sequencer.copy_acid_working_pattern(0, 0, pattern));
    assert((pattern.pitch[3] & acid_pitch_note_mask) == 7 &&
           ((pattern.pitch[3] >> acid_pitch_octave_shift) & acid_pitch_octave_mask) ==
               SLATE_PARAMETER_ACID_PITCH_OCTAVE_PLUS_ONE &&
           (pattern.pitch[3] & acid_pitch_accent_mask) != 0 &&
           (pattern.pitch[3] & acid_pitch_slide_mask) != 0 &&
           pattern.timing[5] == SLATE_PARAMETER_ACID_TIME_KIND_REST);
    assert(!sequencer.edit_acid_pattern_field(0, capture, 1, SLATE_PARAMETER_ACID_LENGTH,
                                              discrete_value(3)));
    assert(sequencer.edit_acid_pattern_field(0, capture, 0, SLATE_PARAMETER_ACID_LENGTH,
                                             discrete_value(3)));
    assert(sequencer.acid_pending_class(0) == LinearPublication::structural);
}

SLATE_TEST(test_acid_resident_roles_load_and_requeue_validation) {
    SequencerRuntime sequencer{};
    sequencer.initialize();
    PatternRevision revisions[acid_working_pattern_slot_count]{};
    for (uint8_t slot = 0; slot < acid_working_pattern_slot_count; ++slot) {
        AcidPatternPayload pattern{};
        assert(sequencer.copy_acid_working_pattern(0, slot, pattern));
        const auto note = static_cast<uint8_t>(slot % 13u == 0 ? 1u : slot % 13u);
        pattern.pitch[0] = acid_pack_pitch(note,
                                           SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        assert(sequencer.acid_slot_revision(0, slot, revisions[slot]));
        assert(sequencer.set_acid_working_pattern(0, revisions[slot], pattern));
        assert(sequencer.acid_slot_revision(0, slot, revisions[slot]));
        assert(revisions[slot].revision == 1);
    }
    assert(sequencer.acid_resident(1)->working_revision[0] == 0 &&
           sequencer.acid_resident(1)->content_revision == 0);
    assert(sequencer.write_setting(0, SLATE_PARAMETER_LINEAR_MODE,
                                   discrete_value(SLATE_PARAMETER_LINEAR_MODE_ACID)));

    assert(sequencer.queue_acid_slot(0, revisions[1]));
    const auto queued = sequencer.acid_resident(0)->queued;
    AcidPatternPayload frozen{};
    frozen = sequencer.acid_resident(0)->payloads[sequencer.acid_resident(0)->frozen_payload_role];
    auto stale_replacement = revisions[2];
    AcidPatternPayload replacement{};
    assert(sequencer.copy_acid_working_pattern(0, 2, replacement));
    replacement.pitch[0] = acid_pack_pitch(12, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, true, true);
    assert(sequencer.set_acid_working_pattern(0, revisions[2], replacement));
    assert(!sequencer.requeue_acid_slot(0, stale_replacement));
    const auto* resident = sequencer.acid_resident(0);
    assert(resident->queued.slot == queued.slot && resident->queued.incarnation == queued.incarnation &&
           resident->queued.revision == queued.revision);
    for (uint16_t index = 0; index < acid_pattern_payload_bytes; ++index)
        assert(acid_pattern_byte(resident->payloads[resident->frozen_payload_role], index) ==
               acid_pattern_byte(frozen, index));

    const auto playing = resident->playing;
    AcidPatternPayload active{};
    active = resident->active_pattern();
    AcidPatternPayload loaded{};
    assert(initialize_acid_pattern(loaded));
    loaded.length = 2;
    loaded.pitch[0] = acid_pack_pitch(11, SLATE_PARAMETER_ACID_PITCH_OCTAVE_PLUS_TWO, false, false);
    assert(sequencer.load_acid_working_pattern(0, 0, loaded, revisions[0]));
    resident = sequencer.acid_resident(0);
    assert(resident->playing.slot == playing.slot && resident->playing.incarnation == playing.incarnation &&
           resident->playing.revision == playing.revision);
    assert(resident->queued.slot == queued.slot && resident->queued.incarnation == queued.incarnation &&
           resident->queued.revision == queued.revision);
    for (uint16_t index = 0; index < acid_pattern_payload_bytes; ++index)
        assert(acid_pattern_byte(resident->active_pattern(), index) == acid_pattern_byte(active, index));
    PatternRevision loaded_revision{};
    assert(sequencer.acid_slot_revision(0, 0, loaded_revision));
    assert(loaded_revision.incarnation == revisions[0].incarnation + 1u && loaded_revision.revision == 0);
    assert(!sequencer.load_acid_working_pattern(0, 0, active, revisions[0]));

    const auto* final_resident = sequencer.acid_resident(0);
    bool roles[acid_resident_payload_role_count]{};
    const uint8_t role_indices[] = {final_resident->active_payload_role, final_resident->staged_payload_role,
                                    final_resident->frozen_payload_role, final_resident->preparation_payload_role};
    for (const auto role : role_indices) {
        assert(role < acid_resident_payload_role_count && !roles[role]);
        roles[role] = true;
    }
    for (uint8_t slot = 0; slot < acid_working_pattern_slot_count; ++slot) assert(!roles[slot]);

    PatternRevision current_slot_two{};
    assert(sequencer.acid_slot_revision(0, 2, current_slot_two));
    assert(sequencer.requeue_acid_slot(0, current_slot_two));
    assert(sequencer.acid_resident(0)->queued.slot == 2);
    const auto queued_capture = sequencer.acid_resident(0)->queued;
    assert(sequencer.cancel_acid_queue(0, queued_capture));
    assert(!sequencer.cancel_acid_queue(0, queued_capture));
    assert(!sequencer.acid_resident(0)->queued.valid);
}

SLATE_TEST(test_acid_stopped_adoption_and_transport_queue_lifecycle) {
    LinearRenderFixture live(EngineId::acid);
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);

    AcidPatternPayload target{};
    assert(initialize_acid_pattern(target));
    target.length = 1;
    target.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    target.pitch[0] = acid_pack_pitch(3, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    live.set_acid_pattern(0, 1, target);
    assert(handoff.queue_acid_slot(0, live.acid_revision(0, 1)));
    const auto* resident = handoff.acid_resident(0);
    assert(resident->playing.valid && resident->playing.slot == 1 && !resident->queued.valid);
    assert(live.admissions() == 0 && handoff.acid_playhead(0) == UINT8_MAX);
    live.block();
    assert(live.admissions() == 0 && !handoff.gate_open(0));

    target.pitch[0] = acid_pack_pitch(8, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    live.set_acid_pattern(0, 2, target);
    live.start();
    assert(handoff.queue_acid_slot(0, live.acid_revision(0, 2)));
    assert(handoff.acid_resident(0)->queued.valid && handoff.acid_resident(0)->playing.slot == 1);
    handoff.command_transport(TransportCommand::stop);
    assert(handoff.acid_resident(0)->queued.valid);
    handoff.command_transport(TransportCommand::resume);
    assert(handoff.acid_resident(0)->queued.valid);
    handoff.command_transport(TransportCommand::start);
    assert(handoff.acid_resident(0)->queued.valid);

    assert(handoff.begin_acid_pitch_draft(0, 0));
    assert(handoff.set_acid_pitch_draft(0, SLATE_PARAMETER_ACID_PITCH_NOTE, discrete_value(5)));
    assert(handoff.acid_resident(0)->pitch_draft.active);

    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_OFF);
    resident = handoff.acid_resident(0);
    assert(!resident->queued.valid && !resident->pitch_draft.active && !resident->time_draft.active);
}

SLATE_TEST(test_performance_revision_tracks_acid_playing_snapshot) {
    const auto performance_changed = [](const MusicalRevision& before, const MusicalRevision& after) {
        return !before.matches(after, all_timbres_mask, true);
    };

    {
        LinearRenderFixture live(EngineId::acid);
        auto& handoff = live.handoff;
        live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        const auto initial = handoff.musical_revision(live.kernel, live.controls);
        assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
        const auto idempotent = handoff.musical_revision(live.kernel, live.controls);
        assert(!performance_changed(initial, idempotent));

        AcidPatternPayload target{};
        assert(initialize_acid_pattern(target));
        target.length = 1;
        target.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        target.pitch[0] = acid_pack_pitch(5, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        live.set_acid_pattern(0, 1, target);
        const auto before_adoption = handoff.musical_revision(live.kernel, live.controls);
        assert(handoff.queue_acid_slot(0, live.acid_revision(0, 1)));
        const auto after_adoption = handoff.musical_revision(live.kernel, live.controls);
        assert(performance_changed(before_adoption, after_adoption));
        assert(after_adoption.playing_slot[0] == 1);
    }

    {
        LinearRenderFixture live(EngineId::acid);
        auto& handoff = live.handoff;
        live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        live.start();
        live.through(0);
        AcidPatternPayload edited{};
        assert(handoff.copy_acid_working_pattern(0, 0, edited));
        const auto note = static_cast<uint8_t>(edited.pitch[0] & acid_pitch_note_mask);
        edited.pitch[0] = acid_pack_pitch(static_cast<uint8_t>((note + 1u) % 13u),
            static_cast<uint8_t>((edited.pitch[0] >> acid_pitch_octave_shift) & acid_pitch_octave_mask),
            (edited.pitch[0] & acid_pitch_accent_mask) != 0,
            (edited.pitch[0] & acid_pitch_slide_mask) != 0);
        const auto before_edit = handoff.musical_revision(live.kernel, live.controls);
        live.set_acid_pattern(0, 0, edited);
        const auto before_publication = handoff.musical_revision(live.kernel, live.controls);
        assert(performance_changed(before_edit, before_publication));
        assert(handoff.acid_resident(0)->staged.valid && !handoff.acid_resident(0)->staged_structural);
        live.through(acid_straight_event_ticks);
        const auto after_publication = handoff.musical_revision(live.kernel, live.controls);
        assert(!performance_changed(before_publication, after_publication));
    }

    {
        LinearRenderFixture live(EngineId::acid);
        auto& handoff = live.handoff;
        live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        AcidPatternPayload initial{};
        assert(initialize_acid_pattern(initial));
        initial.length = 2;
        initial.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        initial.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        live.set_acid_pattern(0, 1, initial);
        assert(handoff.queue_acid_slot(0, live.acid_revision(0, 1)));
        live.start();
        live.through(0);

        auto structural = initial;
        structural.length = 1;
        live.set_acid_pattern(0, 1, structural);
        const auto before_wrap = handoff.musical_revision(live.kernel, live.controls);
        assert(handoff.acid_resident(0)->staged.valid && handoff.acid_resident(0)->staged_structural);
        live.through(acid_straight_event_ticks);
        assert(!performance_changed(before_wrap,
                                    handoff.musical_revision(live.kernel, live.controls)));
        live.through(2u * acid_straight_event_ticks);
        const auto after_wrap = handoff.musical_revision(live.kernel, live.controls);
        assert(!performance_changed(before_wrap, after_wrap));
    }

    {
        LinearRenderFixture live(EngineId::acid);
        auto& handoff = live.handoff;
        live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        AcidPatternPayload initial{};
        assert(initialize_acid_pattern(initial));
        initial.length = 1;
        initial.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
        live.set_acid_pattern(0, 0, initial);
        assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));

        AcidPatternPayload target = initial;
        target.pitch[0] = acid_pack_pitch(7, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        live.set_acid_pattern(0, 1, target);
        live.start();
        live.through(0);
        assert(handoff.queue_acid_slot(0, live.acid_revision(0, 1)));
        const auto before_launch = handoff.musical_revision(live.kernel, live.controls);
        live.through(acid_straight_event_ticks);
        const auto after_launch = handoff.musical_revision(live.kernel, live.controls);
        assert(performance_changed(before_launch, after_launch));
        assert(after_launch.playing_slot[0] == 1);
    }
}
}  // namespace
