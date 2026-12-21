/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ACID_INTERPRETER_H
#define SLATE_ACID_INTERPRETER_H

#include "acid_pattern.h"
#include "engine_controls.h"
#include "shared_pitch.h"
#include "shared_transport.h"

namespace slate {
inline constexpr uint16_t acid_straight_event_ticks = 48;
inline constexpr uint16_t acid_straight_gate_ticks = 24;
inline constexpr uint16_t acid_triplet_event_ticks = 64;
inline constexpr uint16_t acid_triplet_gate_ticks = 40;
inline constexpr int32_t acid_pitch_octave_semitones = 12;
inline constexpr uint8_t acid_base_octave_index = SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE;
inline constexpr uint8_t acid_no_pitch_position = UINT8_MAX;
inline constexpr uint32_t acid_four_four_beats = 4;
inline constexpr uint32_t acid_three_four_beats = 3;

constexpr uint8_t acid_bar_positions(uint8_t meter, uint8_t grid) {
    const uint32_t beats = meter == SLATE_PARAMETER_ACID_METER_THREE_FOUR ? acid_three_four_beats : acid_four_four_beats;
    const uint32_t event_ticks = grid == SLATE_PARAMETER_ACID_GRID_TRIPLET ? acid_triplet_event_ticks :
                                                                              acid_straight_event_ticks;
    return static_cast<uint8_t>(beats * grid_ticks_per_quarter_note / event_ticks);
}
static_assert(acid_three_four_beats * grid_ticks_per_quarter_note % acid_straight_event_ticks == 0 &&
              acid_three_four_beats * grid_ticks_per_quarter_note % acid_triplet_event_ticks == 0 &&
              acid_four_four_beats * grid_ticks_per_quarter_note % acid_straight_event_ticks == 0 &&
              acid_four_four_beats * grid_ticks_per_quarter_note % acid_triplet_event_ticks == 0,
              "A bar must hold a whole number of Grid events");

struct AcidInterpreterState {
    uint8_t timing_cursor;
    uint8_t pitch_cursor;
    uint8_t last_timing_position;
    bool live_articulation;
    bool outgoing_slide;
    bool wrap_pending;
};

struct AcidInterpretedEvent {
    EngineNoteAction action;
    GridPosition onset;
    GridPosition gate_deadline;
    uint16_t event_ticks;
    uint16_t gate_ticks;
    uint8_t timing_position;
    uint8_t pitch_position;
    bool has_pitch_position;
    bool timing_wrapped;
    bool release_at_deadline;
};

void acid_interpreter_start(AcidInterpreterState& state);
void acid_interpreter_release(AcidInterpreterState& state);
void acid_interpreter_clear(AcidInterpreterState& state);
// A NOTE whose COND fails is consumed with its pitch position and plays as a REST.
bool acid_interpreter_consume(const AcidPatternPayload& pattern, AcidInterpreterState& state,
                              const SharedPitchService& pitch_service, uint8_t timbre, uint8_t root,
                              uint32_t engine_generation, GridPosition onset, const StepGate& gate,
                              AcidInterpretedEvent& event);
}

#endif
