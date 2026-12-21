/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "block_handoff/support.h"

namespace {
SLATE_TEST(test_linear_hidden_cell_and_structural_edits) {
    auto cell = LinearStep{LinearStepKind::note, -9, 73};
    assert(SequencerRuntime::set_step_field(cell, SLATE_PARAMETER_LINEAR_STEP_KIND,
                                             discrete_value(SLATE_PARAMETER_LINEAR_STEP_KIND_REST)));
    assert(cell.kind == LinearStepKind::rest && cell.offset == -9 && cell.velocity == 73);
    slate_parameter_value field{};
    assert(SequencerRuntime::read_step_field(cell, SLATE_PARAMETER_LINEAR_STEP_OFFSET, field) &&
           field.discrete == -9);
    assert(SequencerRuntime::read_step_field(cell, SLATE_PARAMETER_LINEAR_STEP_VELOCITY, field) &&
           field.discrete == 73);
    assert(SequencerRuntime::set_step_field(cell, SLATE_PARAMETER_LINEAR_STEP_KIND,
                                             discrete_value(SLATE_PARAMETER_LINEAR_STEP_KIND_TIE)));
    assert(cell.offset == -9 && cell.velocity == 73);
    assert(SequencerRuntime::set_step_field(cell, SLATE_PARAMETER_LINEAR_STEP_KIND,
                                             discrete_value(SLATE_PARAMETER_LINEAR_STEP_KIND_NOTE)));
    assert(cell == (LinearStep{LinearStepKind::note, -9, 73}));

    SequencerRuntime sequence{};
    sequence.initialize();
    LinearPhrase phrase{{note, higher_note}, 2};
    assert(sequence.replace_phrase(0, phrase));
    const uint32_t stale_identity = sequence.phrase_identity(0);
    assert(sequence.insert_step(0, 0, false, false));
    auto* accepted = sequence.accepted_phrase(0);
    assert(accepted != nullptr && accepted->length == 3);
    assert(accepted->steps[0].kind == LinearStepKind::rest &&
           accepted->steps[0].offset == SLATE_PARAMETER_LINEAR_STEP_OFFSET_DEFAULT_A &&
           accepted->steps[0].velocity == SLATE_PARAMETER_LINEAR_STEP_VELOCITY_DEFAULT_A);
    assert(accepted->steps[1] == note && accepted->steps[2] == higher_note);
    assert(!sequence.commit_step_draft(0, 1, stale_identity, note, higher_note, false));

    assert(sequence.insert_step(0, 1, true, false));
    accepted = sequence.accepted_phrase(0);
    assert(accepted->length == 4 && accepted->steps[1] == note &&
           accepted->steps[2].kind == LinearStepKind::rest && accepted->steps[3] == higher_note);
    assert(sequence.delete_step(0, 1, false));
    accepted = sequence.accepted_phrase(0);
    assert(accepted->length == 3 && accepted->steps[1].kind == LinearStepKind::rest &&
           accepted->steps[2] == higher_note);
    assert(sequence.delete_step(0, 0, false) && sequence.delete_step(0, 0, false));
    assert(!sequence.delete_step(0, 0, false));

    LinearPhrase full{};
    full.length = linear_phrase_capacity;
    for (uint8_t index = 0; index < full.length; ++index) full.steps[index] = note;
    assert(sequence.replace_phrase(0, full));
    const auto full_identity = sequence.phrase_identity(0);
    assert(!sequence.edit_structure(0, linear_phrase_capacity - 1u, full_identity,
                                    SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_INSERT_AFTER, false));
    assert(!sequence.edit_structure(0, UINT16_MAX, full_identity,
                                    SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DELETE, false));

    SequencerRuntime actions{};
    actions.initialize();
    assert(actions.replace_phrase(0, {{note}, 1}));
    auto identity = actions.phrase_identity(0);
    assert(!actions.edit_structure(0, 0, identity - 1u,
                                   SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_INSERT_BEFORE, false));
    assert(!actions.edit_structure(0, 0, identity,
                                   SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DELETE, false));
    assert(actions.edit_structure(0, 0, identity,
                                  SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_INSERT_AFTER, false));
    assert(actions.length(0) == 2 && actions.phrase_identity(0) == identity + 1u);
    identity = actions.phrase_identity(0);
    assert(!actions.edit_structure(0, actions.length(0), identity,
                                   SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_INSERT_BEFORE, false));
    assert(!actions.edit_structure(0, 0, identity,
                                   SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DELETE + 1u, false));
    assert(actions.edit_structure(0, 1, identity,
                                  SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DELETE, false));
    assert(actions.length(0) == 1 && actions.phrase_identity(0) == identity + 1u);
    identity = actions.phrase_identity(0);
    assert(!actions.edit_structure(0, 0, identity,
                                   SLATE_PARAMETER_LINEAR_STRUCTURE_ACTION_DELETE, false));
}

SLATE_TEST(test_linear_publication_boundaries_survive_start) {
    SequencerRuntime content{};
    content.initialize();
    assert(content.replace_phrase(0, {{note, higher_note}, 2}));
    content.start();
    assert(content.take_step(0, idle_transport()) == note);
    const LinearStep edited{LinearStepKind::note, 12, 88};
    assert(content.edit_step(0, 1, edited, true));
    assert(content.pending_class(0) == LinearPublication::content &&
           content.committed_phrase(0)->steps[1] == higher_note);
    assert(content.take_step(0, idle_transport()) == edited);
    assert(!content.pending(0) && content.position(0) == 2);

    SequencerRuntime structural{};
    structural.initialize();
    assert(structural.replace_phrase(0, {{note, higher_note}, 2}));
    structural.start();
    assert(structural.take_step(0, idle_transport()) == note);
    assert(structural.insert_step(0, 0, true, true));
    const LinearPhrase* candidate = structural.accepted_phrase(0);
    assert(candidate != nullptr && candidate->length == 3 && structural.pending(0));

    structural.start(); // START resets the old phrase cursor but does not invent a wrap.
    assert(structural.take_step(0, idle_transport()) == note && structural.pending(0));
    assert(structural.take_step(0, idle_transport()) == higher_note);
    assert(!structural.pending(0) && structural.length(0) == 3);
    assert(structural.committed_phrase(0)->steps[1].kind == LinearStepKind::rest &&
           structural.committed_phrase(0)->steps[2] == higher_note);
    assert(structural.take_step(0, idle_transport()) == note);
}

SLATE_TEST(test_linear_load_from_empty_phrase) {
    const LinearPhrase phrase{{note, higher_note}, 2};

    LinearRenderFixture stopped;
    stopped.enable(0);
    assert(stopped.load_linear_pattern(phrase));
    assert(stopped.handoff.sequencer().length(0) == phrase.length &&
           !stopped.handoff.sequencer().pending(0));
    stopped.start();
    stopped.through(0);
    assert(stopped.admissions() == 1 && stopped.key() == 60 && stopped.audible());

    LinearRenderFixture running;
    running.enable(0);
    running.start();
    running.block();
    assert(running.handoff.transport().running() && running.admissions() == 0);
    assert(running.load_linear_pattern(phrase));
    assert(running.handoff.sequencer().length(0) == phrase.length &&
           !running.handoff.sequencer().pending(0));
    running.through(7);
    assert(running.admissions() == 0);
    running.through(8);
    assert(running.admissions() == 1);
    assert(running.key() == 60);
    running.block();
    assert(running.audible());
}

SLATE_TEST(test_linear_stopped_load_replaces_pending_structure) {
    LinearRenderFixture live;
    live.enable(0);
    assert(live.load_linear_pattern({{note, higher_note}, 2}));
    live.start();
    live.through(0);
    assert(live.admissions() == 1 && live.key() == 60);

    assert(live.load_linear_pattern({{rest, rest}, 2}));
    assert(live.handoff.sequencer().pending_class(0) == LinearPublication::structural);
    live.handoff.command_transport(TransportCommand::stop);
    live.block();
    assert(live.handoff.sequencer().pending(0));

    const LinearPhrase stopped_phrase{{higher_note, note}, 2};
    assert(live.load_linear_pattern(stopped_phrase));
    const auto* committed = live.handoff.sequencer().committed_phrase(0);
    assert(!live.handoff.sequencer().pending(0) && committed != nullptr && committed->length == 2 &&
           committed->steps[0] == higher_note && committed->steps[1] == note);
    live.start();
    live.through(0);
    assert(live.admissions() == 2 && live.key() == 67 && live.audible());
}

SLATE_TEST(test_linear_note_load_does_not_trigger_without_midi) {
    LinearRenderFixture live;
    live.enable(0);
    live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE);
    live.start();
    live.block();

    assert(live.load_linear_pattern({{note, higher_note}, 2}));
    live.wait_for(live.now() + 20'000);
    assert(live.admissions() == 0 && live.handoff.sequencer().position(0) == 0);

    usb_note(live.midi, 60, live.now());
    live.block();
    assert(live.admissions() == 0 && live.handoff.sequencer().position(0) == 0);
    usb_note(live.midi, 62, live.now());
    live.block();
    assert(live.admissions() == 1 && live.key() == 60 && live.audible());
}

SLATE_TEST(test_linear_load_preserves_active_library_snapshot) {
    LinearRenderFixture live;
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
    live.start();
    live.block();

    preset::Candidate candidate{};
    candidate.phrases[0] = {{higher_note}, 1};
    const LibraryPlaybackSource midi_source{static_cast<uint8_t>(preset::Kind::linear_pattern), 0, 1, true};
    assert(live.handoff.load_pattern(0, preset::Kind::linear_pattern, PatternLoadMode::playback_only,
                                     UINT8_MAX, {}, candidate, midi_source) == PatternLaunchStatus::staged);
    assert(live.handoff.active_library_source(0).valid);

    live.through(48);
    assert(live.admissions() == 1 && live.key() == 67 &&
           live.handoff.active_library_source(0).valid);
    assert(live.load_linear_pattern({{note}, 1}));
    const auto* working = live.handoff.sequencer().committed_phrase(0);
    assert(working != nullptr && working->length == 1 && working->steps[0] == note);
    assert(live.handoff.active_library_source(0).valid &&
           !live.handoff.sequencer().pending(0));

    live.through(96);
    assert(live.admissions() == 2);
    assert(live.key() == 60 && !live.handoff.active_library_source(0).valid);
    live.block();
    assert(live.audible());
}

SLATE_TEST(test_linear_admitted_tie_lookahead_is_frozen) {
    LinearRenderFixture live;
    live.enable(0);
    assert(live.handoff.replace_linear_phrase(0, {{note, tie}, 2}));
    live.start();
    live.through(0);
    const auto articulation = live.articulation(0);
    assert(articulation != 0 && live.handoff.gate_open(0));

    assert(live.handoff.edit_linear_step(0, 1, rest));
    live.through(4);
    assert(live.handoff.gate_open(0) && live.articulation(0) == articulation);
    live.through(8);
    assert(!live.handoff.gate_open(0) && live.handoff.sequencer().position(0) == 2);
}

SLATE_TEST(test_linear_frozen_release_survives_edit_to_tie) {
    for (const auto trigger : {SLATE_PARAMETER_SEQUENCER_TRIGGER_CLOCK,
                               SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN}) {
        LinearRenderFixture live;
        auto& handoff = live.handoff;
        live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_64);
        live.setting(0, SLATE_PARAMETER_LINEAR_GATE_PERCENT, 100);
        live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, trigger);
        if (trigger == SLATE_PARAMETER_SEQUENCER_TRIGGER_EUCLIDEAN) {
            live.setting(0, SLATE_PARAMETER_EUCLIDEAN_SOURCE_DIVISION,
                         SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_64);
            live.setting(0, SLATE_PARAMETER_EUCLIDEAN_STEPS, 2);
            live.setting(0, SLATE_PARAMETER_EUCLIDEAN_PULSES, 2);
        }
        assert(handoff.replace_linear_phrase(0, {{note, note}, 2}));
        live.start();
        live.through(0);
        assert(live.admissions() == 1 && handoff.gate_open(0));

        assert(handoff.edit_linear_step(0, 1, tie));
        const auto release_sample = live.sample(12);
        live.before(release_sample);
        const auto block_start = handoff.next_sample();
        live.block();
        assert(!handoff.gate_open(0) && live.admissions() == 1 && handoff.sequencer().position(0) == 2);
        assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == release_sample - block_start);
    }
}

SLATE_TEST(test_linear_structural_wrap_keeps_admitted_lookahead) {
    LinearRenderFixture live;
    live.enable(0);
    assert(live.handoff.replace_linear_phrase(0, {{note, higher_note}, 2}));
    live.start();
    live.through(0);

    assert(live.handoff.insert_linear_step(0, 0, false));
    assert(live.handoff.edit_linear_step(0, 0, tie));
    assert(live.handoff.sequencer().pending_class(0) == LinearPublication::structural);
    assert(live.handoff.sequencer().accepted_phrase(0)->steps[0] == tie);

    live.through(8); // The last old NOTE retains its old first-cell lookahead.
    assert(!live.handoff.sequencer().pending(0));
    assert(live.handoff.sequencer().committed_phrase(0)->steps[0] == tie);
    live.through(12);
    assert(!live.handoff.gate_open(0)); // The old NOTE's captured gate deadline still applies.
    const auto admissions = live.admissions();
    live.through(16);
    assert(live.admissions() == admissions && !live.handoff.gate_open(0)); // The new leading TIE is cold.
}

SLATE_TEST(test_linear_rounding_and_same_sample_renewal) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    for (uint32_t division = 0; division < SLATE_PARAMETER_LINEAR_DIVISION_COUNT; ++division)
        live.enable(0, static_cast<int32_t>(division));
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_3_256);
    live.enable(1, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_3_256);
    live.setting(0, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, 48);
    live.setting(1, SLATE_PARAMETER_LINEAR_PLAYBACK_ROOT, 72);
    live.setting(1, SLATE_PARAMETER_LINEAR_GATE_PERCENT, 100);
    assert(handoff.replace_linear_phrase(0, {{note, rest}, 2}));
    assert(handoff.replace_linear_phrase(1, {{note, higher_note}, 2}));
    live.start();
    live.through(0);
    assert(live.admissions() == 2 && live.key() == 72);
    assert(handoff.gate_open(0) && handoff.gate_open(1) && live.audible());
    const auto earlier_b = live.kernel.primary_handle(1);

    live.through(4);
    assert(handoff.gate_open(0) && handoff.gate_open(1));
    live.through(5); // 9 ticks at 50% rounds from 4.5 to 5.
    assert(!handoff.gate_open(0) && handoff.gate_open(1));
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == live.sample(5) % SLATE_AUDIO_BLOCK_FRAMES);

    live.through(9);
    const auto expected_offset = live.sample(9) % SLATE_AUDIO_BLOCK_FRAMES;
    assert(!handoff.gate_open(0) && handoff.gate_open(1) && live.admissions() == 3 && live.key() == 79);
    assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) == expected_offset);
    assert(BlockHandoffTestAccess::rendered_frames_before_last_admission(handoff) == expected_offset);
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == live.sample(5) % SLATE_AUDIO_BLOCK_FRAMES);
    const auto successor = live.articulation(1);
    assert(successor != earlier_b.slot_incarnation);
    BlockHandoffTestAccess::release_captured(handoff, live.kernel, 1, earlier_b);
    assert(handoff.gate_open(1) && live.articulation(1) == successor);

    live.setting(0, SLATE_PARAMETER_LINEAR_GATE_PERCENT, 1);
    live.through(18);
    assert(handoff.gate_open(0));
    live.through(19); // A rounded zero is raised to one tick.
    assert(!handoff.gate_open(0));
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == live.sample(19) % SLATE_AUDIO_BLOCK_FRAMES);

    live.setting(1, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_OFF);
    live.setting(0, SLATE_PARAMETER_LINEAR_GATE_PERCENT, 100);
    live.through(36);
    const auto before_rest = live.articulation(0);
    assert(before_rest != 0);
    live.through(45);
    assert(!handoff.gate_open(0) && handoff.sequencer().position(0) == 2);
    assert(BlockHandoffTestAccess::last_release_handle(handoff).slot_incarnation == before_rest);
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == live.sample(45) % SLATE_AUDIO_BLOCK_FRAMES);
}

SLATE_TEST(test_linear_tie_wrap_and_pending_publication) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    live.enable(0);
    assert(!handoff.replace_linear_phrase(0, {}));
    assert(!handoff.replace_linear_phrase(0, {{{LinearStepKind::note, 0, 0}}, 1}));
    assert(handoff.replace_linear_phrase(0, {{tie, note, tie}, 3}));
    live.start();
    live.through(0);
    assert(live.admissions() == 0 && handoff.sequencer().position(0) == 1);
    live.through(8);
    const auto held = live.articulation(0);
    assert(held != 0 && live.key() == 60);
    for (const uint32_t tick : {12u, 16u, 20u, 24u}) {
        live.through(tick);
        assert(live.admissions() == 1 && live.articulation(0) == held);
    }
    assert(handoff.sequencer().position(0) == 1);
    live.through(28);
    assert(!handoff.gate_open(0));
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) == live.sample(28) % SLATE_AUDIO_BLOCK_FRAMES);

    assert(!handoff.edit_linear_step(0, 3, note));
    assert(handoff.edit_linear_step(0, 0, higher_note));
    assert(handoff.edit_linear_step(0, 2, rest));
    assert(handoff.sequencer().pending(0) && handoff.sequencer().accepted_phrase(0)->steps[2].kind == LinearStepKind::rest);
    live.through(32);
    assert(!handoff.sequencer().pending(0)); // Content publishes before its next consuming event.
    live.through(40);
    assert(!handoff.gate_open(0) && handoff.sequencer().position(0) == 3); // The published REST closes the gate.
    handoff.command_transport(TransportCommand::stop);
    live.block();
    assert(!handoff.sequencer().pending(0) && handoff.sequencer().position(0) == 0 && !handoff.gate_open(0));
    handoff.command_transport(TransportCommand::resume);
    live.block();
    assert(!handoff.sequencer().pending(0));
    live.start();
    live.through(0);
    assert(!handoff.sequencer().pending(0) && live.key() == 67 && handoff.gate_open(0));

    assert(handoff.edit_linear_step(0, 0, note));
    handoff.command_transport(TransportCommand::stop);
    assert(handoff.edit_linear_step(0, 1, rest));
    assert(handoff.sequencer().pending(0) &&
           handoff.sequencer().accepted_phrase(0)->steps[0] == note &&
           handoff.sequencer().accepted_phrase(0)->steps[1] == rest &&
           handoff.sequencer().committed_phrase(0)->steps[0] == higher_note);
}

SLATE_TEST(test_linear_capture_and_mixed_input) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    live.enable(0);
    live.enable(1);
    live.setting(0, SLATE_PARAMETER_LINEAR_RECORD_ROOT, 52);
    assert(handoff.capture_action(0, CaptureAction::arm));
    assert(!handoff.capture_action(0, CaptureAction::finish) && !handoff.capture_action(1, CaptureAction::arm));
    assert(handoff.set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));
    live.setting(1, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_OFF);
    usb_note(live.midi, 48, live.now());
    usb_note(live.midi, 59, live.now());
    live.block();
    assert(live.admissions() == 3 && handoff.sequencer().draft_length() == 2);
    assert(handoff.gate_open(0) && handoff.gate_open(1) && live.audible());
    const auto direct = live.articulation(1);
    assert(handoff.capture_action(0, CaptureAction::rest) && handoff.capture_action(0, CaptureAction::tie));
    assert(handoff.capture_action(0, CaptureAction::finish));
    live.block();
    assert(!handoff.gate_open(0) && live.articulation(1) == direct && handoff.input_metrics(0).held_count == 0);
    const auto& phrase = *handoff.sequencer().accepted_phrase(0);
    assert(phrase.length == 4 && phrase.steps[0].offset == -4 && phrase.steps[1].offset == 7 &&
           phrase.steps[1].velocity == 100 && phrase.steps[2].kind == LinearStepKind::rest &&
           phrase.steps[3].kind == LinearStepKind::tie);
    live.start();
    live.through(0);
    assert(live.key() == 48 && live.articulation(1) == direct);
    live.through(8);
    assert(live.key() == 59 && live.articulation(1) == direct);
    handoff.command_transport(TransportCommand::stop);
    live.block();
    assert(!handoff.gate_open(0) && live.articulation(1) == direct);

    assert(handoff.capture_action(0, CaptureAction::arm));
    for (uint8_t index = 0; index < linear_phrase_capacity; ++index)
        assert(handoff.capture_action(0, CaptureAction::tie));
    assert(!handoff.capture_action(0, CaptureAction::rest));
    usb_note(live.midi, 62, live.now());
    live.block();
    assert(handoff.sequencer().draft_length() == linear_phrase_capacity);
    assert(!handoff.gate_open(0) && handoff.input_metrics(0).held_count == 0 && handoff.gate_open(1));
    live.start();
    live.through(0);
    assert(handoff.sequencer().capture_owner() == SequencerRuntime::no_capture_owner &&
           handoff.sequencer().length(0) == 4);
}

SLATE_TEST(test_linear_root_selection_and_scoped_cleanup) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    live.enable(0);
    assert(handoff.replace_linear_phrase(0, {{higher_note}, 1}));
    live.start();
    live.through(0);
    assert(live.key() == 67);

    live.before(live.sample(8));
    usb_note(live.midi, 126, live.timestamp(live.sample(8)));
    live.block();
    assert(live.key() == 127); // A root at the exact same sample is visible to the NOTE.
    const auto generated = live.articulation(0);
    live.usb_cc(SLATE_MIDI_CC_SUSTAIN, 127);
    live.usb_cc(SLATE_MIDI_CC_ALL_NOTES_OFF, 0);
    live.block();
    uint8_t root = 0;
    assert(handoff.root_override(0, root) && root == 126 && live.articulation(0) == generated);

    din_note(live.midi, 35, live.now());
    live.block();
    assert(handoff.root_override(0, root) && root == 35);
    live.usb_cc(SLATE_MIDI_CC_SUSTAIN, 0);
    live.block();
    assert(handoff.input_metrics(0).held_count == 1);
    live.setting(0, SLATE_PARAMETER_LINEAR_LATCH, 1);
    usb_note(live.midi, 50, live.now());
    usb_note_off(live.midi, 50, live.now());
    live.block();
    assert(handoff.root_override(0, root) && root == 50);
    live.through(16);
    assert(live.key() == 57);
    const auto latched_articulation = live.articulation(0);
    live.usb_cc(SLATE_MIDI_CC_ALL_SOUND_OFF, 0);
    live.block();
    assert(handoff.root_override(0, root) && root == 35 && live.articulation(0) == latched_articulation);

    din_note_off(live.midi, 35, live.now());
    live.block();
    assert(handoff.root_override(0, root) && root == 35);
    slate_midi_capture_reset(SLATE_MIDI_DIN);
    live.block();
    assert(!handoff.root_override(0, root) && live.articulation(0) == latched_articulation);
    live.through(24);
    assert(live.key() == 67);
    usb_note(live.midi, 53, live.now());
    live.block();
    assert(handoff.root_override(0, root) && root == 53);
    assert(handoff.set_receive_channel(0, SLATE_MIDI_CHANNEL_2_INDEX));
    live.block();
    assert(!handoff.root_override(0, root) && handoff.gate_open(0));

    live.setting(0, SLATE_PARAMETER_LINEAR_MODE, SLATE_PARAMETER_LINEAR_MODE_OFF);
    const auto obsolete = live.kernel.primary_handle(0);
    usb_packet(live.midi, 0x09, 0x91, 60, 100, live.now());
    live.block();
    const auto direct_owner = live.articulation(0);
    assert(direct_owner != 0 && direct_owner != obsolete.slot_incarnation);
    live.through(28);
    assert(live.articulation(0) == direct_owner);
    usb_packet(live.midi, 0x08, 0x81, 60, 0, live.now());
    live.block();
    assert(!handoff.gate_open(0) && live.kernel.member_count(0) == 1);
    usb_packet(live.midi, 0x0b, 0xb1, SLATE_MIDI_CC_ALL_SOUND_OFF, 0, live.now());
    live.block();
    assert(live.kernel.member_count(0) == 0);
    handoff.panic(live.midi, live.kernel);
    assert(!handoff.transport().running() && !handoff.gate_open(0) && handoff.sequencer().length(0) == 1);
}

SLATE_TEST(test_linear_external_projection_loss_and_position) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    constexpr uint32_t period_us = 20'833;
    const auto origin = live.now();
    live.transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_USB);
    live.enable(0);
    assert(handoff.replace_linear_phrase(0, {{note, tie, higher_note}, 3}));

    usb_packet(live.midi, 0x09, 0x91, 50, 100, live.now());
    live.usb_realtime(SLATE_MIDI_START);
    live.usb_realtime(SLATE_MIDI_CLOCK);
    live.block();
    assert(handoff.transport().state() == TransportState::waiting && live.admissions() == 2);
    const auto direct = live.articulation(1);
    assert(direct != 0 && handoff.gate_open(0));
    assert(handoff.edit_linear_step(0, 0, higher_note));
    live.wait_for(origin + period_us);
    usb_packet(live.midi, SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_CLOCK, 0, 0, origin + period_us);
    live.block();
    assert(handoff.transport().state() == TransportState::playing);
    assert(handoff.sequencer().position(0) == 2 && live.admissions() == 2 && handoff.gate_open(0));

    live.wait_for(origin + period_us * 3 / 2);
    assert(!handoff.gate_open(0));
    live.wait_for(origin + period_us * 2);
    live.block();
    assert(handoff.sequencer().position(0) == 3 && live.admissions() == 3 && live.key() == 67);
    live.wait_for(origin + period_us * 5 / 2 + 1);
    live.block();
    assert(handoff.transport().state() == TransportState::lost && !handoff.gate_open(0));
    assert(live.articulation(1) == direct && !handoff.sequencer().pending(0));

    const auto reacquire = live.now();
    live.usb_realtime(SLATE_MIDI_CLOCK);
    live.block();
    assert(live.admissions() == 3 && handoff.transport().state() == TransportState::lost);
    live.wait_for(reacquire + period_us);
    usb_packet(live.midi, SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_CLOCK, 0, 0, reacquire + period_us);
    live.block();
    assert(handoff.transport().state() == TransportState::playing && handoff.sequencer().position(0) == 1);
    assert(live.admissions() == 4 && live.key() == 67);
    usb_packet(live.midi, 0x03, SLATE_MIDI_SONG_POSITION, 7, 0, live.now());
    live.block();
    assert(handoff.transport().position(handoff.next_sample()).tick == 7 * grid_ticks_per_song_position);
    assert(!handoff.gate_open(0) && handoff.sequencer().position(0) == 0 && live.articulation(1) == direct);

    live.usb_realtime(SLATE_MIDI_STOP);
    live.block();
    assert(!handoff.sequencer().pending(0) && !handoff.transport().running());
    live.usb_realtime(SLATE_MIDI_START);
    live.block();
    assert(!handoff.sequencer().pending(0) && live.key() == 67 && live.articulation(1) == direct);
    live.transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN);
    live.block();
    assert(handoff.transport().state() == TransportState::waiting && !handoff.gate_open(0));
    assert(live.articulation(1) == direct);
}

SLATE_TEST(test_linear_usb_clock_at_jittered_maximum_rate) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    constexpr uint32_t intervals_us[] = {8000, 8000, 9000};
    constexpr uint32_t pulses = 120;
    live.transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_USB);
    for (uint8_t timbre = 0; timbre < timbre_count; ++timbre) {
        live.enable(timbre);
        assert(handoff.replace_linear_phrase(timbre, {{note}, 1}));
    }

    auto captured_us = live.now();
    live.usb_realtime(SLATE_MIDI_START);
    live.usb_realtime(SLATE_MIDI_CLOCK);
    live.block();
    assert(live.admissions() == timbre_count);
    const auto generation = handoff.transport().generation();
    for (uint32_t pulse = 0; pulse < pulses; ++pulse) {
        captured_us += intervals_us[pulse % 3];
        live.wait_for(captured_us);
        usb_packet(live.midi, SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_CLOCK, 0, 0, captured_us);
        live.block();
        assert(handoff.transport().state() == TransportState::playing &&
               handoff.transport().generation() == generation);
        assert(live.admissions() == (pulse + 2) * timbre_count);
    }
}

SLATE_TEST(test_linear_external_tick_confirmed_after_midi_event) {
    LinearRenderFixture live;
    constexpr uint32_t pulse_us = 20'000;
    constexpr uint64_t pulse_cycles = uint64_t{pulse_us} * core_cycles_per_microsecond;
    constexpr uint64_t due_sample = (pulse_cycles + SLATE_AUDIO_FRAME_CYCLES - 1) / SLATE_AUDIO_FRAME_CYCLES;
    static_assert(pulse_cycles % SLATE_AUDIO_FRAME_CYCLES != 0, "confirmation must round into the next sample");
    live.transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_USB);
    live.enable(0);
    assert(live.handoff.replace_linear_phrase(0, {{tie, higher_note}, 2}));
    live.usb_realtime(SLATE_MIDI_START);
    live.usb_realtime(SLATE_MIDI_CLOCK);
    live.block();
    assert(!live.handoff.gate_open(0));
    live.before(due_sample);
    usb_packet(live.midi, SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_CLOCK, 0, 0, live.origin_us + pulse_us);
    live.block();
    assert(live.handoff.sequencer().position(0) == 2 && live.admissions() == 1 && live.key() == 67);
    const auto due_frame = due_sample % SLATE_AUDIO_BLOCK_FRAMES;
    assert(BlockHandoffTestAccess::frame_offset(live.handoff, 0) + 1 == due_frame);
    assert(BlockHandoffTestAccess::last_admission_frame_offset(live.handoff) == due_frame);
}

SLATE_TEST(test_linear_note_trigger_order_sessions_and_capture) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    assert(handoff.set_receive_channel(1, SLATE_MIDI_CHANNEL_2_INDEX));
    live.enable(0);
    live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE);
    assert(handoff.replace_linear_phrase(0, {{note, higher_note, rest}, 3}));

    uint8_t root = 0;
    usb_note(live.midi, 60, live.timestamp(handoff.next_sample() + 5));
    live.block();
    assert(!handoff.sequencer().note_session_root(0, root));
    assert(handoff.sequencer().position(0) == 0 && live.admissions() == 0);

    live.start();
    const auto event_sample = handoff.next_sample() + 9;
    const auto event_time = live.timestamp(event_sample);
    usb_note(live.midi, 60, event_time);
    usb_note(live.midi, 60, event_time);
    usb_note(live.midi, 60, event_time);
    live.block();
    assert(handoff.sequencer().note_session_root(0, root) && root == 60);
    assert(handoff.sequencer().position(0) == 2 && live.admissions() == 2 && live.key() == 67);
    assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) ==
           BlockHandoffTestAccess::frame_offset(handoff, 0));

    handoff.command_transport(TransportCommand::stop);
    live.block();
    assert(!handoff.gate_open(0) && handoff.sequencer().note_session_root(0, root) && root == 60);
    handoff.command_transport(TransportCommand::resume);
    live.block();
    assert(handoff.sequencer().note_session_root(0, root) && root == 60);

    usb_note(live.midi, 72, live.now());
    live.block();
    assert(handoff.sequencer().position(0) == 3 && live.admissions() == 2 && !handoff.gate_open(0));
    assert(handoff.sequencer().note_session_root(0, root) && root == 60);

    handoff.command_transport(TransportCommand::start);
    live.block();
    assert(!handoff.sequencer().note_session_root(0, root) && handoff.sequencer().position(0) == 0);
    usb_note(live.midi, 55, live.now());
    live.block();
    assert(handoff.sequencer().note_session_root(0, root) && root == 55 &&
           handoff.sequencer().position(0) == 0 && live.admissions() == 2);

    usb_note(live.midi, 80, live.now());
    live.block();
    assert(handoff.sequencer().position(0) == 1 && live.admissions() == 3 && live.key() == 55);
    assert(handoff.rearm_linear_note(0));
    live.block();
    assert(!handoff.gate_open(0) && !handoff.sequencer().note_session_root(0, root) &&
           handoff.sequencer().position(0) == 0);

    handoff.command_transport(TransportCommand::stop);
    live.block();
    assert(handoff.capture_action(0, CaptureAction::arm));
    usb_note(live.midi, 64, live.now());
    live.block();
    assert(handoff.sequencer().draft_length() == 1 && !handoff.sequencer().note_session_root(0, root));
    assert(live.admissions() == 4 && handoff.gate_open(0));
    assert(handoff.capture_action(0, CaptureAction::cancel));
}

SLATE_TEST(test_linear_note_trigger_waiting_loss_and_root_source_recovery) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    assert(handoff.set_receive_channel(1, SLATE_MIDI_CHANNEL_2_INDEX));
    live.enable(0);
    live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE);
    assert(handoff.replace_linear_phrase(0, {{note, higher_note}, 2}));
    live.transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_USB);
    live.start();

    uint8_t root = 0;
    assert(handoff.transport().state() == TransportState::waiting);
    usb_note(live.midi, 51, live.now());
    live.block();
    assert(!handoff.sequencer().note_session_root(0, root) && handoff.sequencer().position(0) == 0 &&
           live.admissions() == 0);

    live.usb_realtime(SLATE_MIDI_CLOCK);
    live.block();
    live.wait_for(live.origin_us + 200'000);
    live.block();
    assert(handoff.transport().state() == TransportState::lost);
    usb_note(live.midi, 52, live.now());
    live.block();
    assert(!handoff.sequencer().note_session_root(0, root) && handoff.sequencer().position(0) == 0 &&
           live.admissions() == 0);

    handoff.command_transport(TransportCommand::start);
    live.usb_realtime(SLATE_MIDI_CLOCK);
    live.wait_for(live.now() + 20'000);
    usb_packet(live.midi, SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_CLOCK, 0, 0, live.now());
    live.block();
    assert(handoff.transport().state() == TransportState::playing);
    usb_note(live.midi, 60, live.now());
    live.block();
    assert(handoff.sequencer().note_session_root(0, root) && root == 60 && live.admissions() == 0);

    slate_midi_capture_reset(SLATE_MIDI_DIN);
    live.block();
    assert(handoff.sequencer().note_session_root(0, root) && root == 60);
    slate_midi_capture_reset(SLATE_MIDI_USB);
    live.block();
    assert(!handoff.sequencer().note_session_root(0, root) && handoff.sequencer().position(0) == 0);

    live.usb_realtime(SLATE_MIDI_STOP);
    live.block();
    assert(!handoff.transport().running());
}

SLATE_TEST(test_linear_note_fractional_gate_and_publication) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    assert(handoff.set_receive_channel(1, SLATE_MIDI_CHANNEL_2_INDEX));
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_96);
    live.setting(0, SLATE_PARAMETER_SEQUENCER_TRIGGER, SLATE_PARAMETER_SEQUENCER_TRIGGER_NOTE);
    assert(handoff.replace_linear_phrase(0, {{note, higher_note}, 2}));
    live.start();

    const auto root_sample = handoff.next_sample() + 7;
    usb_note(live.midi, 60, live.timestamp(root_sample));
    live.block();
    const auto onset_sample = handoff.next_sample() + 11;
    usb_note(live.midi, 62, live.timestamp(onset_sample));
    live.block();
    assert(live.admissions() == 1 && handoff.gate_open(0) && live.key() == 60);
    assert(BlockHandoffTestAccess::last_admission_frame_offset(handoff) ==
           BlockHandoffTestAccess::frame_offset(handoff, 0));

    constexpr uint32_t one_event_gate_ticks = 4;
    auto release_position = handoff.transport().position(onset_sample);
    release_position.tick += one_event_gate_ticks;
    slate::TransportDue release_due{};
    assert(handoff.transport().due(release_position, handoff.next_sample(),
                                   handoff.next_sample() + 512, release_due));

    assert(handoff.edit_linear_step(0, 1, rest));
    assert(handoff.sequencer().pending(0));

    live.before(release_due.sample);
    const auto before_release_block = handoff.next_sample();
    live.block();
    assert(handoff.sequencer().pending(0));
    assert(BlockHandoffTestAccess::last_release_frame_offset(handoff) ==
           release_due.sample - before_release_block);
    assert(!handoff.gate_open(0));

    usb_note(live.midi, 62, live.now());
    live.block();
    assert(!handoff.sequencer().pending(0) && handoff.sequencer().position(0) == 2 && !handoff.gate_open(0));

    assert(handoff.insert_linear_step(0, 0, true));
    assert(handoff.sequencer().pending_class(0) == LinearPublication::structural);
    handoff.command_transport(TransportCommand::stop);
    live.block();
    handoff.command_transport(TransportCommand::start);
    live.block();
    assert(handoff.sequencer().pending_class(0) == LinearPublication::structural);
    uint8_t root = 0;
    usb_note(live.midi, 52, live.now());
    live.block();
    assert(handoff.sequencer().note_session_root(0, root) && root == 52 &&
           handoff.sequencer().pending_class(0) == LinearPublication::structural);
    usb_note(live.midi, 62, live.now());
    live.block();
    assert(handoff.sequencer().pending_class(0) == LinearPublication::structural);
    usb_note(live.midi, 62, live.now());
    live.block();
    assert(!handoff.sequencer().pending(0) && handoff.sequencer().length(0) == 3);
}
SLATE_TEST(test_linear_steps_send_generated_midi) {
    LinearRenderFixture live;
    auto& handoff = live.handoff;
    constexpr uint8_t out_channel = 5;
    assert(handoff.set_out_channel(0, out_channel));
    live.enable(0, SLATE_PARAMETER_LINEAR_DIVISION_FRACTION_1_16);
    assert(handoff.replace_linear_phrase(0, {{note, higher_note, rest}, 3}));
    live.block();
    live.start();
    std::vector<GeneratedMessage> sent;
    std::vector<uint8_t> admitted;
    uint32_t admissions = live.admissions();
    for (uint32_t tick = 0; tick < 4 * 192; tick += 2) {
        live.through(tick);
        if (live.admissions() != admissions) admitted.push_back(live.key());
        admissions = live.admissions();
        GeneratedMessage message{};
        while (handoff.generated_midi().take(message)) sent.push_back(message);
    }
    handoff.command_transport(TransportCommand::stop);
    live.block();
    GeneratedMessage message{};
    while (handoff.generated_midi().take(message)) sent.push_back(message);

    const uint8_t on = SLATE_MIDI_NOTE_ON | (out_channel - 1), off = SLATE_MIDI_NOTE_OFF | (out_channel - 1);
    assert(sent.front().bytes[0] == SLATE_MIDI_START && sent.back().bytes[0] == SLATE_MIDI_STOP);
    uint32_t clocks = 0;
    int held = -1;
    std::vector<uint8_t> played;
    uint32_t previous_due = sent.front().due_us;
    for (const auto& midi : sent) {
        assert(static_cast<int32_t>(midi.due_us - previous_due) >= -1);
        previous_due = midi.due_us;
        if (midi.bytes[0] == SLATE_MIDI_CLOCK) ++clocks;
        if (midi.bytes[0] == on) {
            assert(held < 0);
            held = midi.bytes[1];
            played.push_back(midi.bytes[1]);
        } else if (midi.bytes[0] == off) {
            assert(held == midi.bytes[1]);
            held = -1;
        }
    }
    assert(held < 0 && played == admitted && !played.empty());
    assert(clocks >= 4 * midi_clocks_per_quarter_note - 1 && clocks <= 4 * midi_clocks_per_quarter_note + 1);
}
}  // namespace
