/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ENGINE_CONTROLS_H
#define SLATE_ENGINE_CONTROLS_H

#include <cstdint>
#include <cmath>
#include <type_traits>
#include "engine_metadata.h"
#include "parameters.h"
#include "audio_cadence.h"
#include "pitch_types.h"
#include "note_velocity.h"
#include "modulation_clock.h"
#include "modulation_controllers.h"

namespace slate {
enum class EngineActionKind : uint8_t { note_on, note_off, step };
enum class StepKind : uint8_t { none, note, rest, tie };
/* Velocity of every step NOTE; Accent is the explicit flag, never inferred from velocity. */
constexpr uint8_t nominal_step_velocity = 100;
struct ModulationProgram;
enum EngineActionFlags : uint8_t {
    accent = 1u << 0,
    slide = 1u << 1,
    gate_continuous = 1u << 2,
    pitch_latch_strobe = 1u << 3,
    force_retrigger = 1u << 4
};

struct EngineNoteAction {
    uint32_t engine_generation;
    EngineActionKind kind;
    StepKind step_kind;
    ResolvedPitch pitch;
    NoteVelocity velocity;
    uint8_t flags;
    uint8_t reserved;
};
struct TimedEngineNoteAction {
    EngineNoteAction action;
    uint16_t frame_offset;
    uint32_t block_frame_start{};
    ModulationClockPoint clock{};
};
bool valid_engine_note_action(const EngineNoteAction& action);
struct VoiceInitializationContext {
    uint64_t slot_incarnation;
    uint32_t engine_generation;
    uint8_t slot_index;
};
/* The caller has resolved this boundary within one nominal block. */
struct EngineBlockContext {
    uint16_t frames;
    uint16_t frame_offset;
    uint32_t block_frame_start{};
    ModulationClockPoint clock{};
    const ModulationClockWindow* clock_window{};
};
enum class EngineOpStatus : uint8_t { applied, unsupported, rejected, invariant_fault };
enum class VoiceLifecycle : uint8_t { active, release_tail, quiescent, faulted };
struct PreparedSoundControls;
struct PreparedControls {
    uint64_t generation;
    const slate_parameter_value* values;
    uint16_t value_count;
    const ModulationProgram* modulation;
    float pitch_bend = normalized_pitch_bend_center;
    const PreparedSoundControls* sound = nullptr;
    EngineBlockContext block{};
    uint8_t timbre_index{};
    ModulationControllers controllers{};
    uint8_t solo_layer{};
    uint64_t modulation_generation{};
    bool compatible_with(EngineId engine) const;
};
}
#endif
