/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "block_handoff/support.h"

namespace {
constexpr LibraryPlaybackSource linear_source{static_cast<uint8_t>(preset::Kind::linear_pattern), 0, 5, true};

PatternLaunchStatus stage_linear_snapshot(LinearRenderFixture& live, const LinearPhrase& phrase) {
    preset::Candidate candidate{};
    candidate.phrases[0] = phrase;
    return live.handoff.load_pattern(0, preset::Kind::linear_pattern, PatternLoadMode::playback_only,
                                     UINT8_MAX, {}, candidate, linear_source);
}

void launch_mode(LinearRenderFixture& live, int32_t mode) {
    live.transport_setting(SLATE_PARAMETER_TRANSPORT_LAUNCH, mode);
}

SLATE_TEST(test_launch_now_adopts_at_once_and_aligns_step_zero_to_the_grid) {
    LinearRenderFixture live;
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
    launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NOW);
    assert(live.load_linear_pattern({{note, note, note, note, note, note, note, note}, 8}));
    live.start();
    live.through(100);
    assert(live.admissions() == 3 && live.key() == 60 && live.handoff.gate_open(0));

    assert(stage_linear_snapshot(live, {{higher_note, higher_note}, 2}) == PatternLaunchStatus::staged);
    assert(live.handoff.queued_library_source(0).valid);
    live.block();
    assert(!live.handoff.queued_library_source(0).valid && live.handoff.active_library_source(0).valid);
    assert(!live.handoff.gate_open(0) && live.admissions() == 3);
    live.through(143);
    assert(live.admissions() == 3);
    live.through(144);
    assert(live.admissions() == 4 && live.key() == 67);
    live.through(192);
    assert(live.admissions() == 5 && live.key() == 67);
}

SLATE_TEST(test_launch_next_bar_dispatches_step_zero_on_the_bar_tick) {
    LinearRenderFixture live;
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
    launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_BAR);
    assert(live.load_linear_pattern({{note, note, note, note, note, note, note, note}, 8}));
    live.start();
    live.through(100);
    assert(stage_linear_snapshot(live, {{higher_note}, 1}) == PatternLaunchStatus::staged);
    live.through(767);
    assert(live.admissions() == 16 && live.key() == 60 && live.handoff.queued_library_source(0).valid);
    live.through(768);
    assert(live.admissions() == 17 && live.key() == 67 && !live.handoff.queued_library_source(0).valid &&
           live.handoff.active_library_source(0).valid);
    live.through(816);
    assert(live.admissions() == 18 && live.key() == 67);
}

SLATE_TEST(test_launch_next_bar_reanchors_dotted_steps_without_a_stall) {
    LinearRenderFixture live;
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_3_16);
    launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_BAR);
    assert(live.load_linear_pattern({{note, note, note, note, note, note, note, note}, 8}));
    live.start();
    live.through(720);
    assert(live.admissions() == 6 && live.key() == 60);
    assert(stage_linear_snapshot(live, {{higher_note, higher_note, higher_note}, 3}) == PatternLaunchStatus::staged);
    live.through(767);
    assert(live.admissions() == 6 && live.handoff.queued_library_source(0).valid);
    live.through(768);
    assert(live.admissions() == 7 && live.key() == 67);
    live.through(911);
    assert(live.admissions() == 7);
    live.through(912);
    assert(live.admissions() == 8 && live.key() == 67);
}

SLATE_TEST(test_launch_next_bar_skips_the_wrap_and_survives_stop_and_start) {
    LinearRenderFixture live;
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
    launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_BAR);
    assert(live.load_linear_pattern({{note, note}, 2}));
    live.start();
    live.through(48);
    assert(stage_linear_snapshot(live, {{higher_note}, 1}) == PatternLaunchStatus::staged);
    live.through(300);
    assert(live.handoff.queued_library_source(0).valid && live.key() == 60);

    live.handoff.command_transport(TransportCommand::stop);
    live.block();
    assert(live.handoff.queued_library_source(0).valid);
    live.start();
    live.through(0);
    assert(!live.handoff.queued_library_source(0).valid && live.key() == 67);
}

SLATE_TEST(test_launch_next_bar_waits_for_the_bar_after_song_position) {
    LinearRenderFixture live;
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
    launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_BAR);
    assert(live.load_linear_pattern({{note, note, note, note}, 4}));
    live.start();
    live.through(0);
    assert(stage_linear_snapshot(live, {{higher_note}, 1}) == PatternLaunchStatus::staged);
    // Song Position 16 is tick 768; the staged launch waits for tick 1536.
    BlockHandoffTestAccess::set_song_position(live.handoff, 16);
    live.block();
    assert(live.handoff.queued_library_source(0).valid);
    live.through(760);
    assert(live.handoff.queued_library_source(0).valid && live.key() == 60);
    live.through(776);
    assert(live.key() == 67 && !live.handoff.queued_library_source(0).valid);
}

SLATE_TEST(test_launch_next_wrap_keeps_the_wrap_boundary) {
    LinearRenderFixture live;
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
    launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_WRAP);
    assert(live.load_linear_pattern({{note, note, note, note}, 4}));
    live.start();
    live.through(48);
    assert(stage_linear_snapshot(live, {{higher_note}, 1}) == PatternLaunchStatus::staged);
    live.through(144);
    assert(live.key() == 60 && live.handoff.queued_library_source(0).valid);
    live.through(192);
    assert(live.key() == 67 && !live.handoff.queued_library_source(0).valid);
}

SLATE_TEST(test_return_to_working_follows_the_launch_mode) {
    for (const auto mode : {SLATE_PARAMETER_TRANSPORT_LAUNCH_NOW, SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_WRAP,
                            SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_BAR}) {
        LinearRenderFixture live;
        live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
        launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NOW);
        assert(live.load_linear_pattern({{note, note, note, note}, 4}));
        live.start();
        live.through(48);
        assert(stage_linear_snapshot(live, {{higher_note}, 1}) == PatternLaunchStatus::staged);
        live.block();
        live.through(96);
        assert(live.key() == 67 && live.handoff.active_library_source(0).valid);

        launch_mode(live, mode);
        assert(live.handoff.return_to_working(0));
        const uint32_t expected_tick = mode == SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_BAR ? 768 : 144;
        if (mode == SLATE_PARAMETER_TRANSPORT_LAUNCH_NOW) {
            live.block();
            assert(!live.handoff.active_library_source(0).valid);
            live.through(144);
        } else {
            assert(live.handoff.active_library_source(0).valid);
            live.through(expected_tick - 1);
            assert(live.key() == 67 && live.handoff.active_library_source(0).valid);
            live.through(expected_tick);
        }
        assert(live.key() == 60 && !live.handoff.active_library_source(0).valid);
        const auto* working = live.handoff.sequencer().committed_phrase(0);
        assert(working != nullptr && working->length == 4);
    }
}

SLATE_TEST(test_return_to_working_while_stopped_adopts_and_unchanged_without_a_snapshot) {
    LinearRenderFixture live;
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
    assert(live.load_linear_pattern({{note, note}, 2}));
    assert(live.handoff.return_to_working(0));
    assert(stage_linear_snapshot(live, {{higher_note}, 1}) == PatternLaunchStatus::staged);
    assert(live.handoff.active_library_source(0).valid);
    assert(live.handoff.return_to_working(0));
    assert(!live.handoff.active_library_source(0).valid && !live.handoff.queued_library_source(0).valid);
    live.start();
    live.through(0);
    assert(live.key() == 60);
}

SLATE_TEST(test_launch_next_bar_reanchors_euclidean_source_ticks) {
    LinearRenderFixture live;
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_EUCLIDEAN_DIRECT);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK, 0);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 8);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 8);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_ROTATION, 0);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_3_16);
    launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_BAR);
    live.start();
    live.through(720);
    assert(live.handoff.sequencer().consumed_events(0) == 6);

    const EuclideanSettings queued{4, 4, 0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_3_16, false, 4, 4, 0, {}, {}};
    preset::Candidate candidate{};
    preset::store_euclidean_rhythm(candidate, 0, queued);
    const LibraryPlaybackSource source{static_cast<uint8_t>(preset::Kind::euclidean_pattern), 0, 2, true};
    assert(live.handoff.load_pattern(0, preset::Kind::euclidean_pattern, PatternLoadMode::playback_only,
                                     UINT8_MAX, {}, candidate, source) == PatternLaunchStatus::staged);
    live.through(767);
    assert(live.handoff.sequencer().consumed_events(0) == 6 && live.handoff.queued_library_source(0).valid);
    live.through(768);
    assert(live.handoff.sequencer().consumed_events(0) == 7 && live.handoff.sequencer().euclidean_position(0) == 1);
    live.through(911);
    assert(live.handoff.sequencer().consumed_events(0) == 7);
    live.through(912);
    assert(live.handoff.sequencer().consumed_events(0) == 8 && live.handoff.sequencer().euclidean_position(0) == 2);
}

SLATE_TEST(test_launch_now_and_next_bar_adopt_a_queued_acid_slot) {
    for (const auto mode : {SLATE_PARAMETER_TRANSPORT_LAUNCH_NOW, SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_BAR}) {
        LinearRenderFixture live(EngineId::acid);
        auto& handoff = live.handoff;
        live.setting(0, SLATE_PARAMETER_ACID_ROOT, 48);
        AcidPatternPayload playing{};
        assert(initialize_acid_pattern(playing));
        playing.length = 8;
        for (uint8_t index = 0; index < playing.length; ++index) {
            playing.timing[index] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
            playing.pitch[index] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        }
        live.set_acid_pattern(0, 0, playing);
        AcidPatternPayload queued = playing;
        queued.length = 2;
        queued.pitch[0] = acid_pack_pitch(7, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        queued.pitch[1] = acid_pack_pitch(9, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
        live.set_acid_pattern(0, 1, queued);
        live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
        launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NEXT_WRAP);
        assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
        live.start();
        live.through(acid_straight_event_ticks);
        assert(live.key() == 48 && handoff.acid_playhead(0) == 1);

        launch_mode(live, mode);
        const auto slot_one = live.acid_revision(0, 1);
        assert(handoff.select_acid_editor_slot(0, slot_one) && handoff.queue_acid_slot(0, slot_one));
        if (mode == SLATE_PARAMETER_TRANSPORT_LAUNCH_NOW) {
            live.block();
            assert(handoff.acid_resident(0)->playing.slot == 1 && !handoff.acid_resident(0)->queued.valid);
            live.through(2u * acid_straight_event_ticks);
            assert(live.key() == 55);
        } else {
            live.through(767);
            assert(handoff.acid_resident(0)->queued.valid && handoff.acid_resident(0)->playing.slot == 0);
            live.through(768);
            assert(handoff.acid_resident(0)->playing.slot == 1 && live.key() == 55);
            live.through(768 + acid_straight_event_ticks);
            assert(live.key() == 57);
        }
    }
}

SLATE_TEST(test_return_to_working_requeues_the_acid_editor_slot) {
    LinearRenderFixture live(EngineId::acid);
    auto& handoff = live.handoff;
    live.setting(0, SLATE_PARAMETER_ACID_ROOT, 48);
    AcidPatternPayload working{};
    assert(initialize_acid_pattern(working));
    working.length = 2;
    working.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    working.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    working.pitch[0] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    working.pitch[1] = acid_pack_pitch(2, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    live.set_acid_pattern(0, 0, working);
    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_ACID);
    assert(handoff.queue_acid_slot(0, live.acid_revision(0, 0)));
    launch_mode(live, SLATE_PARAMETER_TRANSPORT_LAUNCH_NOW);

    AcidPatternPayload snapshot = working;
    snapshot.pitch[0] = acid_pack_pitch(7, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    preset::Candidate candidate{};
    candidate.pattern = snapshot;
    const LibraryPlaybackSource source{static_cast<uint8_t>(preset::Kind::acid_pattern), 0, 3, true};
    live.start();
    live.through(0);
    assert(live.key() == 48);
    const auto working_revision = handoff.musical_revision(live.kernel, live.controls);
    assert(handoff.load_pattern(0, preset::Kind::acid_pattern, PatternLoadMode::playback_only, UINT8_MAX, {},
                                candidate, source) == PatternLaunchStatus::staged);
    live.block();
    assert(handoff.acid_resident(0)->playing.slot == UINT8_MAX && handoff.active_library_source(0).valid);
    live.through(acid_straight_event_ticks);
    assert(live.key() == 55);
    assert(working_revision.matches(handoff.musical_revision(live.kernel, live.controls), all_timbres_mask, true));

    assert(handoff.return_to_working(0));
    live.block();
    assert(handoff.acid_resident(0)->playing.slot == 0 && !handoff.active_library_source(0).valid);
    assert(working_revision.matches(handoff.musical_revision(live.kernel, live.controls), all_timbres_mask, true));
    live.through(2u * acid_straight_event_ticks);
    assert(live.key() == 48);
}

SLATE_TEST(test_linear_pattern_cutover_releases_tied_owner) {
    for (const auto first_step : {rest, tie}) {
        LinearRenderFixture live;
        live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_64);
        assert(live.load_linear_pattern({{tie, note}, 2}));
        live.start();
        live.through(0);
        assert(live.admissions() == 0 && !live.handoff.gate_open(0));
        live.through(12);
        assert(live.admissions() == 1 && live.handoff.gate_open(0));

        assert(live.load_linear_pattern({{first_step, rest}, 2}));
        assert(live.handoff.sequencer().pending_class(0) == LinearPublication::structural);
        live.through(24);
        assert(!live.handoff.gate_open(0) && !BlockHandoffTestAccess::physical_valid(live.handoff, 0));
    }
}

SLATE_TEST(test_euclidean_pattern_cutover_releases_tied_owner) {
    for (const auto first_step : {rest, tie}) {
        LinearRenderFixture live;
        live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_64);
        assert(live.load_linear_pattern({{tie, note}, 2}));
        live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN);
        live.setting(0, SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK, 0);
        live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 2);
        live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 2);
        live.setting(0, SLATE_PARAMETER_EUCLIDEAN_ROTATION, 0);
        live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                     SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_64);
        live.start();
        live.through(0);
        assert(live.admissions() == 0 && !live.handoff.gate_open(0));
        live.through(12);
        assert(live.admissions() == 1 && live.handoff.gate_open(0));

        assert(live.load_linear_pattern({{first_step, rest}, 2}));
        live.through(24);
        assert(!live.handoff.gate_open(0) && !BlockHandoffTestAccess::physical_valid(live.handoff, 0));
    }
}

SLATE_TEST(test_note_trigger_pattern_cutover_releases_tied_owner) {
    for (const auto first_step : {rest, tie}) {
        LinearRenderFixture live;
        live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_64);
        live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE);
        assert(live.load_linear_pattern({{tie, note}, 2}));
        live.start();
        live.block();
        for (const uint8_t key : {60, 62, 64}) {
            usb_note(live.midi, key, live.now());
            live.block();
        }
        assert(live.admissions() == 1 && live.handoff.gate_open(0));

        assert(live.load_linear_pattern({{first_step, rest}, 2}));
        usb_note(live.midi, 65, live.now());
        live.block();
        assert(!live.handoff.gate_open(0) && !BlockHandoffTestAccess::physical_valid(live.handoff, 0));
    }
}

SLATE_TEST(test_linear_working_load_rejection_preserves_queued_library) {
    LinearRenderFixture live;
    live.enable(0);
    assert(live.load_linear_pattern({{note, higher_note}, 2}));
    live.start();
    live.through(0);

    preset::Candidate queued{};
    queued.phrases[0] = {{higher_note, note}, 2};
    const LibraryPlaybackSource source{static_cast<uint8_t>(preset::Kind::linear_pattern), 0, 3, true};
    assert(live.handoff.load_pattern(0, preset::Kind::linear_pattern, PatternLoadMode::playback_only,
                                     UINT8_MAX, {}, queued, source) == PatternLaunchStatus::staged);
    assert(live.handoff.queued_library_source(0).valid);

    BlockHandoffTestAccess::set_linear_revisions(live.handoff, 0, UINT32_MAX, UINT64_MAX);
    preset::Candidate replacement{};
    replacement.phrases[0] = {{rest}, 1};
    const PatternRevision exhausted{UINT32_MAX, preset::phrase_crc32({{note, higher_note}, 2}), 0, true};
    assert(live.handoff.load_pattern(0, preset::Kind::linear_pattern, PatternLoadMode::replace_working,
                                     0, exhausted, replacement) == PatternLaunchStatus::rejected);
    assert(live.handoff.queued_library_source(0).valid &&
           live.handoff.queued_library_source(0).slot == source.slot);
    const auto* working = live.handoff.sequencer().committed_phrase(0);
    assert(working != nullptr && working->length == 2 && working->steps[0] == note &&
           working->steps[1] == higher_note);
}

SLATE_TEST(test_euclidean_working_load_adopts_at_source_wrap) {
    LinearRenderFixture live;
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_64);
    assert(live.load_linear_pattern({{note}, 1}));
    live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_DENSITY_LOCK, 0);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 2);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 2);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_ROTATION, 0);
    live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                 SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_64);

    EuclideanSettings old_settings{};
    assert(live.handoff.sequencer().euclidean_settings(0, old_settings));
    live.start();
    live.through(0);
    const uint32_t first_cycle_events = live.handoff.sequencer().consumed_events(0);
    assert(first_cycle_events == 1 && live.handoff.sequencer().euclidean_position(0) == 1);

    const EuclideanSettings loaded{3, 0, 0,
        SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION_FRACTION_1_64, false, 3, 0, 0, {}, {}};
    preset::Candidate candidate{};
    preset::store_euclidean_rhythm(candidate, 0, loaded);
    const PatternRevision expected{live.handoff.sequencer().euclidean_revision(0),
                                   preset::euclidean_crc32(old_settings), 0, true};
    assert(live.handoff.load_pattern(0, preset::Kind::euclidean_pattern, PatternLoadMode::replace_working,
                                     0, expected, candidate) == PatternLaunchStatus::staged);
    assert(live.handoff.sequencer().euclidean_position(0) == 1 &&
           live.handoff.sequencer().consumed_events(0) == first_cycle_events);

    live.through(12);
    assert(live.handoff.sequencer().euclidean_position(0) == 0 &&
           live.handoff.sequencer().consumed_events(0) == first_cycle_events + 1u);
    live.through(24);
    assert(live.handoff.sequencer().euclidean_position(0) == 1 &&
           live.handoff.sequencer().consumed_events(0) == first_cycle_events + 1u);
}
}  // namespace
