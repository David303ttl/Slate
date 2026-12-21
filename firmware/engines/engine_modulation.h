/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ENGINE_MODULATION_H
#define SLATE_ENGINE_MODULATION_H

#include "modulation_program.h"
#include "utility_filter.h"
#include "octave_ratio.h"

namespace slate {
template<typename Timbre>
ModulationSourceInputs modulation_inputs(const Timbre& timbre) {
    return {timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP].value,
            timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER].value, timbre.velocity.note,
            timbre.pitch.resolved_pitch().key_norm, timbre.pitch_bend, timbre.controllers};
}

inline bool pitch_action(const EngineNoteAction& action) {
    return action.kind == EngineActionKind::note_on ||
        (action.kind == EngineActionKind::step && action.step_kind == StepKind::note);
}

template<typename Timbre>
EnvelopeActionKind anticipated_action(const Timbre& timbre, const EngineNoteAction& action) {
    if (action.kind == EngineActionKind::note_off ||
        (action.kind == EngineActionKind::step && action.step_kind == StepKind::rest))
        return EnvelopeActionKind::release;
    if (action.kind == EngineActionKind::step && action.step_kind == StepKind::tie)
        return EnvelopeActionKind::tie;
    if (action.kind == EngineActionKind::step && action.step_kind == StepKind::note) {
        const bool connected = timbre.pitch.gate() &&
            (action.flags & static_cast<uint8_t>(gate_continuous | slide)) != 0;
        return !connected ? EnvelopeActionKind::trigger :
            (action.flags & slide) != 0 ? EnvelopeActionKind::slide : EnvelopeActionKind::connected_note;
    }
    return (action.flags & force_retrigger) == 0 && timbre.pitch.gate() &&
           timbre.sound != nullptr && timbre.sound->pitch.legato
        ? EnvelopeActionKind::legato : EnvelopeActionKind::trigger;
}

template<typename Timbre>
bool apply_note_modulation(Timbre& timbre, const EngineNoteAction& action,
                           const EngineBlockContext& block, EnvelopeActionKind kind, ModulationValues& values,
                           float shaped_velocity) {
    auto inputs = modulation_inputs(timbre);
    inputs.velocity = shaped_velocity;
    inputs.key_tracking = action.pitch.key_norm;
    if (kind == EnvelopeActionKind::trigger) {
        inputs.amp_envelope = 0;
        inputs.filter_envelope = 0;
    }
    const auto& program = *timbre.modulation_program;
    return apply_modulation_action_parameters(timbre.modulation, program,
        timbre.sound->modulation_sources, block.clock, inputs, kind,
        program.entry_mask | program.envelope_stage_mask | program.note_fed_mask, values);
}

/* Effective transition seconds, or a negative value when the parameter is not routed. */
inline float transition_override(const ModulationValues& values, uint32_t parameter) {
    float output = -1;
    find_modulation_value(values, parameter, output);
    return output;
}

/* log2(10) / 20 converts a gain in dB to octaves for octave_ratio. */
constexpr float octaves_per_decibel = 0.16609640474f;

template<typename Timbre>
float accent_multiplier(const Timbre& timbre) {
    if (!timbre.accented || timbre.sound == nullptr) return 1;
    const auto& sound = *timbre.sound;
    float level_db = sound.accent_level_db;
    if (!find_modulation_value(timbre.modulation.values, SLATE_PARAMETER_ACCENT_LEVEL, level_db) ||
        level_db == sound.accent_level_db) return sound.accent_gain;
    return octave_ratio(level_db * octaves_per_decibel);
}

template<typename Timbre>
float accent_cutoff(const Timbre& timbre) {
    if (!timbre.accented) return 0;
    return modulation_value(timbre.modulation.values, SLATE_PARAMETER_ACCENT_FILTER,
                            timbre.sound->accent_filter) * timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER].value;
}

template<bool WithUtility, typename Timbre>
bool prepare_frame_controls(Timbre& timbre) {
    const auto& sound = *timbre.sound;
    const auto& values = timbre.modulation.values;
    timbre.modulated_synthesis = sound.synthesis;
    timbre.cutoff_modulation = values.cutoff_delta;
    auto& synthesis = timbre.modulated_synthesis;
    UtilityFilterRequest request{};
    if constexpr (WithUtility) request = sound.utility.request();
    bool utility_modulated = false;
#pragma GCC unroll 1
    for (uint32_t pending = values.present; pending != 0; pending &= pending - 1) {
        const uint32_t index = static_cast<uint32_t>(__builtin_ctz(pending));
        const float value = values.native_values[index];
        switch (values.parameters[index]) {
        case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE: synthesis.authored.resonance = value; break;
        case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK: synthesis.track = value; break;
        case SLATE_PARAMETER_ENV_FILTER_AMOUNT: synthesis.envelope_amount = value; break;
        case SLATE_PARAMETER_FILTER_UTILITY_BASE:
            if constexpr (WithUtility) { request.base = value; utility_modulated = true; }
            break;
        case SLATE_PARAMETER_FILTER_UTILITY_WIDTH:
            if constexpr (WithUtility) { request.width = value; utility_modulated = true; }
            break;
        default: break;
        }
    }
    if constexpr (WithUtility) {
        if (!utility_modulated) {
            timbre.modulated_utility = sound.utility;
            return true;
        }
        return timbre.modulated_utility.prepare_modulated(request);
    } else {
        return true;
    }
}

template<typename Timbre>
float timbre_modulation_level(const void* memory) {
    return modulation_runtime_level(static_cast<const Timbre*>(memory)->modulation);
}

template<typename Timbre>
void advance_timbre_idle_modulation(void* memory, const EngineBlockContext& block, uint16_t frames) {
    auto& timbre = *static_cast<Timbre*>(memory);
    if (timbre.sound != nullptr)
        advance_modulation_runtime(timbre.modulation, timbre.sound->modulation_sources, block.clock, frames);
}
}
#endif
