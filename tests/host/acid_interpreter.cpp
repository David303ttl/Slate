/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "acid_interpreter.h"
#include <cassert>
#include <cstring>

namespace {
using namespace slate;

uint32_t chance = step_condition_chance_seeds[0];
const StepGate always{0, &chance, false};

void set_grid(AcidPatternPayload& pattern, uint8_t grid) {
    pattern.grid = grid;
}

void set_pitch(AcidPatternPayload& pattern, uint8_t position, uint8_t note, uint8_t octave,
               bool accented, bool slide_out) {
    pattern.pitch[position] = acid_pack_pitch(note, octave, accented, slide_out);
}

SLATE_TEST(test_note_tie_slide_and_wrap) {
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 2;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
    set_pitch(pattern, 0, 7, SLATE_PARAMETER_ACID_PITCH_OCTAVE_PLUS_ONE, true, true);
    set_pitch(pattern, 1, 0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpreterState state{};
    AcidInterpretedEvent event{};

    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 60, 1, {100, 9}, always, event));
    assert(event.action.kind == EngineActionKind::step && event.action.step_kind == StepKind::note);
    assert(event.action.pitch.key == 79 && event.action.velocity.raw() == nominal_step_velocity);
    assert(event.action.flags == accent && event.pitch_position == 0 && event.has_pitch_position);
    assert(event.event_ticks == acid_straight_event_ticks && event.gate_ticks == acid_straight_gate_ticks);
    assert(event.gate_deadline.tick == 124 && event.gate_deadline.sub_tick == 9 && !event.release_at_deadline);
    assert(state.timing_cursor == 1 && state.pitch_cursor == 1 && state.live_articulation &&
           state.outgoing_slide);

    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 60, 1, {148, 9}, always, event));
    assert(event.action.step_kind == StepKind::tie && event.action.flags == gate_continuous);
    assert(!event.has_pitch_position && event.pitch_position == acid_no_pitch_position &&
           event.timing_wrapped && !event.release_at_deadline);
    assert(state.timing_cursor == 0 && state.pitch_cursor == 0 && state.live_articulation &&
           state.outgoing_slide);

    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 60, 1, {196, 9}, always, event));
    assert(event.action.step_kind == StepKind::note && event.action.pitch.key == 79);
    assert(event.action.flags == static_cast<uint8_t>(accent | gate_continuous | slide));
    assert(event.pitch_position == 0 && !event.timing_wrapped && !event.release_at_deadline);

    // The timbre pitch shape transposes and then quantizes the root-relative pattern pitch.
    assert(pitch_service.set_shape(0, {-1, 1, 0, SLATE_PARAMETER_PITCH_SCALE_MAJOR}));
    AcidInterpreterState shaped{};
    assert(acid_interpreter_consume(pattern, shaped, pitch_service, 0, 60, 1, {100, 9}, always, event));
    assert(event.action.pitch.key == 67);
}

SLATE_TEST(test_triplet_duration_pitch_consumption_and_accent) {
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    set_grid(pattern, SLATE_PARAMETER_ACID_GRID_TRIPLET);
    pattern.length = 4;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_REST;
    pattern.timing[2] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
    pattern.timing[3] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    set_pitch(pattern, 0, 0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_MINUS_ONE, true, true);
    set_pitch(pattern, 1, 12, SLATE_PARAMETER_ACID_PITCH_OCTAVE_PLUS_TWO, false, false);
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpreterState state{};
    AcidInterpretedEvent event{};

    assert(acid_interpreter_consume(pattern, state, pitch_service, 1, 0, 2, {0, 17}, always, event));
    assert(event.action.pitch.key == 0 && event.event_ticks == acid_triplet_event_ticks &&
           event.gate_ticks == acid_triplet_gate_ticks && event.gate_deadline.tick == 40 &&
           event.gate_deadline.sub_tick == 17 && event.release_at_deadline);
    assert((event.action.flags & accent) != 0 && state.outgoing_slide);

    assert(acid_interpreter_consume(pattern, state, pitch_service, 1, 0, 2, {64, 17}, always, event));
    assert(event.action.step_kind == StepKind::rest && event.gate_deadline.tick == 64 &&
           !event.release_at_deadline && state.pitch_cursor == 1 && state.timing_cursor == 2);
    assert(!state.live_articulation && !state.outgoing_slide);

    assert(acid_interpreter_consume(pattern, state, pitch_service, 1, 0, 2, {128, 17}, always, event));
    assert(event.action.step_kind == StepKind::tie && event.action.flags == 0 &&
           !event.release_at_deadline && state.pitch_cursor == 1);

    assert(acid_interpreter_consume(pattern, state, pitch_service, 1, 127, 2, {192, 17}, always, event));
    assert(event.action.step_kind == StepKind::note && event.action.pitch.key == 127 &&
           event.pitch_position == 1 && event.timing_wrapped && !event.action.flags);
    assert(state.pitch_cursor == 0 && state.timing_cursor == 0);
}

SLATE_TEST(test_cold_tie_release_and_invalid_inputs) {
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 3;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[2] = SLATE_PARAMETER_ACID_TIME_KIND_REST;
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpreterState state{};
    AcidInterpretedEvent event{};
    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {10, 0}, always, event));
    assert(event.action.step_kind == StepKind::tie && event.action.flags == 0 &&
           !event.release_at_deadline && !state.live_articulation);
    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {58, 0}, always, event));
    assert(event.action.step_kind == StepKind::note && event.release_at_deadline);
    acid_interpreter_release(state);
    assert(!state.live_articulation && !state.outgoing_slide && state.pitch_cursor == 1);
    const auto before_state = state;
    const auto before_event = event;
    pattern.timing[2] = UINT8_MAX;
    assert(!acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {100, 0}, always, event));
    assert(std::memcmp(&state, &before_state, sizeof(state)) == 0);
    assert(std::memcmp(&event, &before_event, sizeof(event)) == 0);
    acid_interpreter_clear(state);
    assert(state.timing_cursor == 0 && state.pitch_cursor == 0 && !state.live_articulation &&
           !state.outgoing_slide);
}

SLATE_TEST(test_connected_note_jumps_without_slide) {
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 2;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    set_pitch(pattern, 0, 0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    set_pitch(pattern, 1, 7, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpreterState state{};
    AcidInterpretedEvent event{};
    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {0, 0}, always, event));
    assert(event.action.flags == 0);
    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {8, 0}, always, event));
    assert(event.action.pitch.key == 55 && event.action.flags == gate_continuous);
}

SLATE_TEST(test_empty_reset_and_bounds) {
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpreterState state{2, 3, 1, true, true, true};
    acid_interpreter_start(state);
    assert(state.timing_cursor == 0 && state.pitch_cursor == 0 && !state.live_articulation &&
           !state.outgoing_slide && !state.wrap_pending);
    AcidInterpretedEvent event{};
    assert(!acid_interpreter_consume(pattern, state, pitch_service, 0, 128, 1, {0, 0}, always, event));
    assert(!acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 0, {0, 0}, always, event));
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    assert(!acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {UINT64_MAX, 0}, always, event));
    state.pitch_cursor = acid_pitch_position_capacity;
    assert(!acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {0, 0}, always, event));
    state.pitch_cursor = 0;
    pattern.length = 0;
    assert(!acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {0, 0}, always, event));
    pattern.length = static_cast<uint8_t>(acid_timing_position_capacity + 1u);
    assert(!acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {0, 0}, always, event));
    pattern.length = 1;
    pattern.grid = UINT8_MAX;
    assert(!acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {0, 0}, always, event));
}

SLATE_TEST(test_hidden_positions_are_not_scanned_per_event) {
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 1;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.pitch[acid_pitch_position_capacity - 1u] = UINT8_MAX;
    pattern.timing[acid_timing_position_capacity - 1u] = UINT8_MAX;
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpreterState state{};
    AcidInterpretedEvent event{};
    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {0, 0}, always, event));
    assert(event.action.step_kind == StepKind::note && event.pitch_position == 0);

    const auto before_state = state;
    const auto before_event = event;
    set_pitch(pattern, 0, 13, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    assert(!acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1, {48, 0}, always, event));
    assert(std::memcmp(&state, &before_state, sizeof(state)) == 0);
    assert(std::memcmp(&event, &before_event, sizeof(event)) == 0);
}

SLATE_TEST(test_deadline_uses_selected_grid_bound) {
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpreterState state{};
    AcidInterpretedEvent event{};
    const auto onset_tick = UINT64_MAX - acid_straight_gate_ticks;
    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1,
                                    {onset_tick, 5}, always, event));
    assert(event.gate_deadline.tick == UINT64_MAX && event.gate_deadline.sub_tick == 5);
}

SLATE_TEST(test_rest_and_cold_tie_need_no_deadline_addition) {
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_REST;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpreterState state{};
    AcidInterpretedEvent event{};
    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1,
                                    {UINT64_MAX, 7}, always, event));
    assert(event.action.step_kind == StepKind::rest &&
           event.gate_deadline.tick == UINT64_MAX && event.gate_deadline.sub_tick == 7);
    assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 48, 1,
                                    {UINT64_MAX, 7}, always, event));
    assert(event.action.step_kind == StepKind::tie &&
           event.gate_deadline.tick == UINT64_MAX && event.gate_deadline.sub_tick == 7);
}

SLATE_TEST(test_resident_payload_roles_swap_by_index) {
    AcidResidentState resident{};
    assert(initialize_acid_resident(resident, SLATE_PARAMETER_PERFORMANCE_TARGET_A));
    assert(resident.active_payload_role == acid_active_payload_index &&
           resident.staged_payload_role == acid_staged_payload_index &&
           resident.frozen_payload_role == acid_frozen_launch_payload_index &&
           resident.preparation_payload_role == acid_preparation_payload_index);
    resident.active_pattern().pitch[0] = 3;
    resident.payloads[resident.preparation_payload_role].pitch[0] = 7;
    resident.promote_preparation_to_staged();
    assert(resident.staged_payload_role == acid_preparation_payload_index &&
           resident.preparation_payload_role == acid_staged_payload_index);
    const auto old_active_role = resident.active_payload_role;
    resident.swap_active_staged();
    assert(resident.active_payload_role == acid_preparation_payload_index &&
           resident.staged_payload_role == old_active_role && resident.active_pattern().pitch[0] == 7 &&
           resident.payloads[resident.staged_payload_role].pitch[0] == 3);
    resident.payloads[resident.frozen_payload_role].pitch[0] = 11;
    const auto previous_active_role = resident.active_payload_role;
    resident.swap_active_frozen();
    assert(resident.active_pattern().pitch[0] == 11 && resident.frozen_payload_role == previous_active_role);
    resident.reset_payload_roles();
    assert(resident.active_payload_role == acid_active_payload_index &&
           resident.staged_payload_role == acid_staged_payload_index &&
           resident.frozen_payload_role == acid_frozen_launch_payload_index &&
           resident.preparation_payload_role == acid_preparation_payload_index);
}

uint8_t condition_code(uint8_t a, uint8_t b) { return step_condition_canonical[step_condition_loop_position(a, b)]; }

SLATE_TEST(test_failed_condition_consumes_the_pitch_and_breaks_the_articulation) {
    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 4;
    // The second NOTE sounds on even loop numbers of a 2-loop cycle only.
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[1] = pack_step_kind(SLATE_PARAMETER_ACID_TIME_KIND_NOTE, condition_code(2, 2));
    pattern.timing[2] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[3] = SLATE_PARAMETER_ACID_TIME_KIND_TIE;
    set_pitch(pattern, 0, 0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, true);
    set_pitch(pattern, 1, 3, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    set_pitch(pattern, 2, 5, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    SharedPitchService pitch_service{};
    pitch_service.initialize();
    AcidInterpreterState state{};
    AcidInterpretedEvent event{};
    uint32_t stream = step_condition_chance_seeds[0];
    const auto consume = [&](uint16_t loop, uint64_t tick) {
        const StepGate gate{loop, &stream, false};
        assert(acid_interpreter_consume(pattern, state, pitch_service, 0, 60, 1, {tick, 0}, gate, event));
    };

    consume(0, 0);
    assert(event.action.step_kind == StepKind::note && event.pitch_position == 0 && event.action.pitch.key == 60);
    // Loop 0 fails 2:2: the step is a REST that spends pitch position 1 and ends the slide.
    consume(0, acid_straight_event_ticks);
    assert(event.action.step_kind == StepKind::rest && !event.has_pitch_position && !event.release_at_deadline);
    assert(state.pitch_cursor == 2 && !state.live_articulation && !state.outgoing_slide);
    consume(0, 2 * acid_straight_event_ticks);
    assert(event.action.step_kind == StepKind::note && event.pitch_position == 2 && event.action.pitch.key == 65);
    assert(event.action.flags == 0);
    consume(0, 3 * acid_straight_event_ticks);
    assert(event.action.step_kind == StepKind::tie && event.timing_wrapped);

    // Loop 1 passes 2:2: the slide reaches position 1 and the pitch sequence stays aligned.
    consume(1, 4 * acid_straight_event_ticks);
    assert(event.pitch_position == 0);
    consume(1, 5 * acid_straight_event_ticks);
    assert(event.action.step_kind == StepKind::note && event.pitch_position == 1 && event.action.pitch.key == 63);
    assert(event.action.flags == (gate_continuous | slide));
    consume(1, 6 * acid_straight_event_ticks);
    assert(event.pitch_position == 2);

    // The condition stream advances only for chance codes.
    assert(stream == step_condition_chance_seeds[0]);
    pattern.timing[1] = pack_step_kind(SLATE_PARAMETER_ACID_TIME_KIND_NOTE,
                                       step_condition_canonical[step_condition_loop_codes]);
    AcidInterpreterState chance_state{};
    const StepGate chance_gate{0, &stream, false};
    assert(acid_interpreter_consume(pattern, chance_state, pitch_service, 0, 60, 1, {0, 0}, chance_gate, event));
    assert(stream == step_condition_chance_seeds[0]);
    assert(acid_interpreter_consume(pattern, chance_state, pitch_service, 0, 60, 1, {48, 0}, chance_gate, event));
    assert(stream != step_condition_chance_seeds[0]);

    // A silenced source fails every condition, the always-on code included, and spends the pitch.
    AcidInterpreterState silenced_state{};
    uint32_t silenced_stream = step_condition_chance_seeds[1];
    const StepGate silenced{0, &silenced_stream, true};
    pattern.timing[0] = pack_step_kind(SLATE_PARAMETER_ACID_TIME_KIND_NOTE, step_condition_always);
    assert(acid_interpreter_consume(pattern, silenced_state, pitch_service, 0, 60, 1, {0, 0}, silenced, event));
    assert(event.action.step_kind == StepKind::rest && silenced_state.pitch_cursor == 1);
    assert(silenced_stream == step_condition_chance_seeds[1]);

    // An unknown COND code is rejected without moving the interpreter.
    pattern.timing[0] = pack_step_kind(SLATE_PARAMETER_ACID_TIME_KIND_NOTE, step_condition_codes);
    AcidInterpreterState rejected{};
    assert(!acid_interpreter_consume(pattern, rejected, pitch_service, 0, 60, 1, {0, 0}, always, event));
    assert(rejected.timing_cursor == 0 && rejected.pitch_cursor == 0);
}
}
