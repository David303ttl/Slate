/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "acid_interpreter.h"

namespace {
bool grid_timing(uint8_t grid, uint16_t& event_ticks, uint16_t& gate_ticks) {
    if (grid == SLATE_PARAMETER_ACID_GRID_STRAIGHT) {
        event_ticks = slate::acid_straight_event_ticks;
        gate_ticks = slate::acid_straight_gate_ticks;
        return true;
    }
    if (grid == SLATE_PARAMETER_ACID_GRID_TRIPLET) {
        event_ticks = slate::acid_triplet_event_ticks;
        gate_ticks = slate::acid_triplet_gate_ticks;
        return true;
    }
    return false;
}

uint8_t next_timing_kind(const slate::AcidPatternPayload& pattern, uint8_t timing_position) {
    const uint8_t next_position = timing_position + 1u == pattern.length ? 0u :
                                  static_cast<uint8_t>(timing_position + 1u);
    return slate::packed_step_kind(pattern.timing[next_position]);
}

bool deadline_suppressed(const slate::AcidPatternPayload& pattern, uint8_t timing_position,
                         bool live_articulation, bool outgoing_slide) {
    if (!live_articulation) return false;
    const auto next_kind = next_timing_kind(pattern, timing_position);
    return next_kind == SLATE_PARAMETER_ACID_TIME_KIND_TIE ||
           (outgoing_slide && next_kind == SLATE_PARAMETER_ACID_TIME_KIND_NOTE);
}
}

void slate::acid_interpreter_start(AcidInterpreterState& state) {
    state.timing_cursor = 0;
    state.pitch_cursor = 0;
    state.last_timing_position = acid_no_pitch_position;
    state.live_articulation = false;
    state.outgoing_slide = false;
    state.wrap_pending = false;
}

void slate::acid_interpreter_release(AcidInterpreterState& state) {
    state.live_articulation = false;
    state.outgoing_slide = false;
}

void slate::acid_interpreter_clear(AcidInterpreterState& state) {
    state = {};
}

bool slate::acid_interpreter_consume(const AcidPatternPayload& pattern, AcidInterpreterState& state,
                                     const SharedPitchService& pitch_service, uint8_t timbre, uint8_t root,
                                     uint32_t engine_generation, GridPosition onset, const StepGate& gate,
                                     AcidInterpretedEvent& event) {
    if (timbre >= shared_pitch_timbre_count || root > midi_key_max || engine_generation == 0 ||
        !slate_parameter_validate(SLATE_PARAMETER_ACID_LENGTH, acid_discrete(pattern.length)) ||
        !slate_parameter_validate(SLATE_PARAMETER_ACID_GRID, acid_discrete(pattern.grid)) ||
        state.timing_cursor >= pattern.length || state.pitch_cursor >= acid_pitch_position_capacity)
        return false;

    uint16_t event_ticks = 0;
    uint16_t gate_ticks = 0;
    if (!grid_timing(pattern.grid, event_ticks, gate_ticks)) return false;

    const uint8_t timing_position = state.timing_cursor;
    const uint8_t timing_byte = pattern.timing[timing_position];
    const uint8_t timing_kind = packed_step_kind(timing_byte);
    if (!slate_parameter_validate(SLATE_PARAMETER_ACID_TIME_KIND, acid_discrete(timing_kind)) ||
        !valid_step_condition(packed_step_condition(timing_byte))) return false;
    const bool timing_wrapped = timing_position + 1u == pattern.length;
    AcidInterpreterState candidate_state = state;
    AcidInterpretedEvent candidate_event{};
    candidate_event.action.engine_generation = engine_generation;
    candidate_event.action.kind = EngineActionKind::step;
    candidate_event.action.velocity = NoteVelocity{};
    candidate_event.onset = onset;
    candidate_event.gate_deadline = onset;
    candidate_event.event_ticks = event_ticks;
    candidate_event.gate_ticks = gate_ticks;
    candidate_event.timing_position = timing_position;
    candidate_event.pitch_position = acid_no_pitch_position;
    candidate_event.timing_wrapped = timing_wrapped;

    const bool silenced = timing_kind == SLATE_PARAMETER_ACID_TIME_KIND_NOTE &&
                          !gate.passes(packed_step_condition(timing_byte));
    if (silenced) {
        candidate_event.action.step_kind = StepKind::rest;
        candidate_event.gate_deadline = onset;
        candidate_state.live_articulation = false;
        candidate_state.outgoing_slide = false;
        candidate_state.pitch_cursor = static_cast<uint8_t>(state.pitch_cursor + 1u);
    } else if (timing_kind == SLATE_PARAMETER_ACID_TIME_KIND_NOTE) {
        if (onset.tick > UINT64_MAX - gate_ticks) return false;
        const uint8_t pitch_position = state.pitch_cursor;
        const uint8_t packed_pitch = pattern.pitch[pitch_position];
        const uint8_t note = packed_pitch & acid_pitch_note_mask;
        if (!slate_parameter_validate(SLATE_PARAMETER_ACID_PITCH_NOTE, acid_discrete(note))) return false;
        const uint8_t octave = static_cast<uint8_t>((packed_pitch >> acid_pitch_octave_shift) & acid_pitch_octave_mask);
        const int32_t key = static_cast<int32_t>(root) + note +
            (static_cast<int32_t>(octave) - acid_base_octave_index) * acid_pitch_octave_semitones;
        ResolvedPitch pitch{};
        if (!pitch_service.resolve(timbre, key, pitch)) return false;

        const bool connected = state.live_articulation;
        const bool connected_slide = connected && state.outgoing_slide;
        candidate_event.action.step_kind = StepKind::note;
        candidate_event.action.pitch = pitch;
        candidate_event.action.velocity = NoteVelocity{nominal_step_velocity};
        candidate_event.action.flags = static_cast<uint8_t>(
            ((packed_pitch & acid_pitch_accent_mask) != 0 ? static_cast<uint8_t>(accent) : uint8_t{0}) |
            (connected ? static_cast<uint8_t>(gate_continuous) : uint8_t{0}) |
            (connected_slide ? static_cast<uint8_t>(slide) : uint8_t{0}));
        candidate_event.pitch_position = pitch_position;
        candidate_event.has_pitch_position = true;
        candidate_event.gate_deadline = {onset.tick + gate_ticks, onset.sub_tick};
        candidate_event.release_at_deadline = !deadline_suppressed(
            pattern, timing_position, true,
            (packed_pitch & acid_pitch_slide_mask) != 0);
        candidate_state.live_articulation = true;
        candidate_state.outgoing_slide = (packed_pitch & acid_pitch_slide_mask) != 0;
        candidate_state.pitch_cursor = static_cast<uint8_t>(pitch_position + 1u);
    } else if (timing_kind == SLATE_PARAMETER_ACID_TIME_KIND_REST) {
        candidate_event.action.step_kind = StepKind::rest;
        candidate_event.gate_deadline = onset;
        candidate_state.live_articulation = false;
        candidate_state.outgoing_slide = false;
    } else if (timing_kind == SLATE_PARAMETER_ACID_TIME_KIND_TIE) {
        candidate_event.action.step_kind = StepKind::tie;
        if (state.live_articulation) {
            if (onset.tick > UINT64_MAX - gate_ticks) return false;
            candidate_event.action.flags = gate_continuous;
            candidate_event.gate_deadline = {onset.tick + gate_ticks, onset.sub_tick};
            candidate_event.release_at_deadline = !deadline_suppressed(
                pattern, timing_position, true, state.outgoing_slide);
        }
    } else {
        return false;
    }

    candidate_state.timing_cursor = timing_wrapped ? 0u : static_cast<uint8_t>(timing_position + 1u);
    if (timing_wrapped) candidate_state.pitch_cursor = 0;
    candidate_state.last_timing_position = timing_position;
    candidate_state.wrap_pending = timing_wrapped;
    state = candidate_state;
    event = candidate_event;
    return true;
}
