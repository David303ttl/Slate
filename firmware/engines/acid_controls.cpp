/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "acid_controls.h"
#include <cmath>
#include "acid_pitch.h"
#include "audio_cadence.h"
#include "binary32_integer.h"
#include "parameter_controls.h"

namespace slate {
namespace {
bool read_acid_value(const PreparedControls& input, uint32_t id, slate_parameter_value& value) {
    const auto* candidate = control_parameter(input, id);
    if (candidate == nullptr || !slate_parameter_validate(id, *candidate)) return false;
    value = *candidate;
    return true;
}
}

bool prepare_acid_controls(const PreparedControls& input, const PreparedControls*,
                           const ParameterDelta* delta, PreparedSoundControls& output) {
    if (!input.compatible_with(EngineId::acid) ||
        (engine_inputs_changed(input, delta) &&
         !output.neutral_lowpass.prepare_controls(input, output.synthesis))) return false;

    slate_parameter_value waveform{};
    slate_parameter_value slide{};
    if (!read_acid_value(input, SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM, waveform) ||
        !read_acid_value(input, SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME, slide)) return false;

    const uint32_t slide_frames = ceil_binary32_product(slide.continuous, audio_native_rate_hz);
    float slide_response = acid_prepared(output).slide_response;
    if (slide_frames != acid_prepared(output).slide_frames)
        slide_response = slide_response_for_frames(slide_frames);

    AcidSoundControls candidate{};
    candidate.slide_frames = slide_frames;
    candidate.slide_response = slide_response;
    candidate.waveform = static_cast<uint8_t>(waveform.discrete);
    if (!std::isfinite(candidate.slide_response) || candidate.slide_response < 0 ||
        candidate.slide_response >= 1) return false;
    acid_prepared(output) = candidate;
    return true;
}
}
