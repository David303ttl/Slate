/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "control_preparation.h"
#include "modulation_program.h"
#include "parameter_controls.h"

namespace slate {
namespace {
bool common_sound_control(const slate_engine_parameter_layout* layout, uint32_t parameter) {
    switch (parameter) {
    case SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL:
    case SLATE_PARAMETER_ACCENT_LEVEL:
    case SLATE_PARAMETER_ACCENT_FILTER:
    case SLATE_PARAMETER_ENGINE_PITCH_OFFSET:
    case SLATE_PARAMETER_VCA_GAIN:
    case SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH:
    case SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH:
    case SLATE_PARAMETER_ENGINE_SUB_VELOCITY_CURVE:
        return true;
    default:
        return envelope_parameter(layout, parameter) || modulation_source_input(parameter) ||
               modulation_route_field(parameter);
    }
}
bool filter_control(uint32_t parameter) {
    switch (parameter) {
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE:
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_BASS_COMP:
    case SLATE_PARAMETER_ENV_FILTER_AMOUNT:
    case SLATE_PARAMETER_FILTER_UTILITY_BASE:
    case SLATE_PARAMETER_FILTER_UTILITY_WIDTH:
        return true;
    default:
        return false;
    }
}
}

bool engine_inputs_changed(const PreparedControls& input, const ParameterDelta* delta) {
    if (delta == nullptr) return true;
    for (uint8_t index = 0; index < delta->count; ++index)
        if (!common_sound_control(input.modulation->layout, delta->parameters[index])) return true;
    return false;
}

bool engine_filter_changed(const ParameterDelta* delta) {
    if (delta == nullptr) return true;
    for (uint8_t index = 0; index < delta->count; ++index)
        if (filter_control(delta->parameters[index])) return true;
    return false;
}

bool engine_source_changed(const PreparedControls& input, const ParameterDelta* delta) {
    if (delta == nullptr) return true;
    for (uint8_t index = 0; index < delta->count; ++index)
        if (!filter_control(delta->parameters[index]) &&
            !common_sound_control(input.modulation->layout, delta->parameters[index])) return true;
    return false;
}

bool prepare_sound_controls(const PreparedControls& input, const PreparedSoundControls* active,
                            EngineControlPreparation prepare_engine, PreparedSoundControls& output,
                            const PreparedControls* cached,
                            const UtilityFilterPrepared* preprepared_utility,
                            const PreparedGain* preprepared_level,
                            const ParameterDelta* delta, PreparationPart part,
                            const SectionMask* sections) {
    if (input.modulation == nullptr || !input.compatible_with(input.modulation->engine_id)) return false;
    if (cached != nullptr && (cached->sound == nullptr ||
        !cached->compatible_with(input.modulation->engine_id))) cached = nullptr;
    if (cached == nullptr) sections = nullptr;
    if (part == PreparationPart::whole || part == PreparationPart::head) {
        if (active != nullptr) output = *active;
        else output = {};
        if (cached != nullptr && cached->sound != active) {
            output.modulation_sources = cached->sound->modulation_sources;
            output.pitch = cached->sound->pitch;
            output.utility = cached->sound->utility;
            output.synthesis = cached->sound->synthesis;
            output.neutral_lowpass = cached->sound->neutral_lowpass;
            output.timbre_level = cached->sound->timbre_level;
        }
        if (preprepared_utility != nullptr) {
            const auto* base = control_parameter(input, SLATE_PARAMETER_FILTER_UTILITY_BASE);
            const auto* width = control_parameter(input, SLATE_PARAMETER_FILTER_UTILITY_WIDTH);
            if (base == nullptr || width == nullptr ||
                !preprepared_utility->matches({base->continuous, width->continuous})) return false;
            output.utility = *preprepared_utility;
        }
        bool envelopes_changed = sections != nullptr ? sections->envelopes : (delta == nullptr || cached == nullptr);
        for (uint8_t index = 0; sections == nullptr && !envelopes_changed && index < delta->count; ++index)
            envelopes_changed = envelope_parameter(input.modulation->layout, delta->parameters[index]);
        if (!envelopes_changed) {
            if (cached->sound != active) output.envelopes = cached->sound->envelopes;
            output.envelopes.generation = input.generation;
        } else if (!prepare_envelope_controls(input.modulation->layout, input.values, input.value_count,
                input.generation, &output.envelopes, static_cast<float>(audio_native_rate_hz),
                cached == nullptr ? nullptr : &cached->sound->envelopes,
                cached == nullptr ? nullptr : cached->values)) return false;
        if (part == PreparationPart::head) return true;
    }
    if (part == PreparationPart::whole || part == PreparationPart::sources) {
        const ParameterDelta empty_delta{};
        const auto* source_cached = cached == nullptr ? nullptr : &output.modulation_sources;
        const auto* source_delta = delta;
        if (sections != nullptr) {
            source_cached = sections->mod_sources ? nullptr : &output.modulation_sources;
            source_delta = sections->mod_sources ? nullptr : &empty_delta;
        }
        if (!prepare_modulation_source_controls(input, output.envelopes, output.modulation_sources,
                source_cached, source_delta))
            return false;
        if (part == PreparationPart::sources) return true;
    }
    if (part != PreparationPart::engine) {
        const auto* level = control_parameter(input, SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL);
        if (level == nullptr) return false;
        if (preprepared_level != nullptr) {
            if (!preprepared_level->matches(level->continuous)) return false;
            output.timbre_level = *preprepared_level;
        } else if (cached != nullptr &&
                   ((sections != nullptr && !sections->level) ||
                    (sections == nullptr && delta != nullptr && !delta->contains(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL)))) {
            // output.timbre_level already holds the cached gain prepared from the same level.
        } else if (!prepare_output_gain(SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL, level->continuous,
                                        output.timbre_level)) return false;
        const auto* accent_level = control_parameter(input, SLATE_PARAMETER_ACCENT_LEVEL);
        const auto* accent_filter = control_parameter(input, SLATE_PARAMETER_ACCENT_FILTER);
        if (accent_level == nullptr || accent_filter == nullptr ||
            !slate_parameter_validate(SLATE_PARAMETER_ACCENT_LEVEL, *accent_level) ||
            !slate_parameter_validate(SLATE_PARAMETER_ACCENT_FILTER, *accent_filter)) return false;
        const auto* accent_cache = cached != nullptr ? cached->sound : active;
        if (accent_cache == nullptr || accent_cache->accent_level_db != accent_level->continuous) {
            if (!slate_parameter_to_physical(SLATE_PARAMETER_ACCENT_LEVEL, accent_level->continuous,
                                             &output.accent_gain)) return false;
        } else {
            output.accent_gain = accent_cache->accent_gain;
        }
        output.accent_level_db = accent_level->continuous;
        output.accent_filter = accent_filter->continuous;
        const auto* pitch_offset = control_parameter(input, SLATE_PARAMETER_ENGINE_PITCH_OFFSET);
        if (pitch_offset == nullptr ||
            !slate_parameter_validate(SLATE_PARAMETER_ENGINE_PITCH_OFFSET, *pitch_offset)) return false;
        output.pitch_offset = pitch_offset->continuous;
        const auto* vca_gain = control_parameter(input, SLATE_PARAMETER_VCA_GAIN);
        if (vca_gain == nullptr || !slate_parameter_validate(SLATE_PARAMETER_VCA_GAIN, *vca_gain)) return false;
        output.vca_gain = vca_gain->continuous;
        const auto* vca = control_parameter(input, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCA_DEPTH);
        const auto* vcf = control_parameter(input, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_VCF_DEPTH);
        output.velocity_vca_depth = vca != nullptr ? vca->continuous : 0;
        output.velocity_vcf_depth = vcf != nullptr ? vcf->continuous : 0;
        const auto* curve = control_parameter(input, SLATE_PARAMETER_ENGINE_SUB_VELOCITY_CURVE);
        output.velocity_exponent = velocity_curve_exponent(curve != nullptr ? curve->continuous : 0);
        if (part == PreparationPart::common) return true;
    }
    ParameterDelta section_delta{};
    const ParameterDelta* engine_delta = cached != nullptr ? delta : nullptr;
    if (sections != nullptr) {
        if (sections->engine_source) {
            engine_delta = nullptr;
        } else if (sections->engine_pitch && input.modulation->engine_id != EngineId::fm) {
            engine_delta = nullptr;
        } else {
            if (sections->filter)
                section_delta.parameters[section_delta.count++] = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
            else if (sections->utility && preprepared_utility == nullptr)
                section_delta.parameters[section_delta.count++] = SLATE_PARAMETER_FILTER_UTILITY_BASE;
            if (sections->engine_pitch && input.modulation->engine_id == EngineId::fm)
                section_delta.parameters[section_delta.count++] = SLATE_PARAMETER_ENGINE_FM_ARTICULATION_PORTAMENTO_TIME;
            engine_delta = &section_delta;
        }
    }
    if (prepare_engine == nullptr || !prepare_engine(input, cached, engine_delta, output))
        return false;
    output.engine_generation = input.generation;
    return true;
}
}
