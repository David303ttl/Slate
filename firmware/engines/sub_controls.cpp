/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "sub_controls.h"
#include "articulated_pitch.h"

namespace slate {
namespace {
constexpr ArticulatedPitchFields sub_pitch_fields{
    SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_PITCH_BEND_RANGE,
    SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_TRANSITION,
    SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE,
    SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME,
    SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_REGISTER,
    SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_LEGATO,
    SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_ON,
    SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE_AUTO};
}

bool prepare_sub_controls(const PreparedControls& input, const PreparedControls* cached,
                          const ParameterDelta* delta, PreparedSoundControls& output) {
    if (!input.compatible_with(EngineId::subtractive)) return false;
    auto& source = sub_prepared(output);
    if (cached != nullptr && output.engine_generation == cached->sound->engine_generation &&
        !engine_source_changed(input, delta)) source.carry(input.generation);
    else if (!source.prepare_block(input, SLATE_AUDIO_BLOCK_FRAMES)) return false;
    return !engine_inputs_changed(input, delta) ||
        (prepare_articulated_pitch_configuration(input, sub_pitch_fields, output.pitch, cached) &&
         output.utility.prepare_controls(input) &&
         output.neutral_lowpass.prepare_controls(input, output.synthesis));
}
}
