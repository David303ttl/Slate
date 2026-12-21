/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "synthesis_filter.h"
#include "parameter_controls.h"
#include "filter_frequency.h"
#include <cmath>

namespace slate {
namespace {
constexpr auto lowpass_cutoff_id = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF;
constexpr auto lowpass_resonance_id = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_RESONANCE;
constexpr auto lowpass_track_id = SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK;

bool read_native(const PreparedControls& controls, uint32_t id, float& output) {
    const auto* value = control_parameter(controls, id);
    if (value == nullptr || !slate_parameter_validate(id, *value)) return false;
    output = value->continuous;
    return true;
}

DriveType drive_type_choice(int32_t choice) {
    switch (choice) {
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE_WARM: return DriveType::warm;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE_HARD: return DriveType::hard;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE_FUZZ: return DriveType::fuzz;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE_FOLD: return DriveType::fold;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE_SQUARE: return DriveType::square;
    default: return DriveType::soft;
    }
}

bool read_character(const PreparedControls& controls, const SynthesisFilterControls& previous,
                    SynthesisFilterControls& candidate) {
    auto& request = candidate.authored;
    const auto* type = control_parameter(controls, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE);
    const auto* compensation = control_parameter(controls, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_BASS_COMP);
    const auto* drive_type = control_parameter(controls, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE);
    float drive_amount = 0;
    if (type == nullptr || compensation == nullptr || drive_type == nullptr ||
        !slate_parameter_validate(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE_TYPE, *drive_type) ||
        !slate_parameter_validate(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE, *type) ||
        !slate_parameter_validate(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_BASS_COMP, *compensation) ||
        !read_native(controls, SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_DRIVE, drive_amount)) return false;
    candidate.drive_amount = drive_amount;
    candidate.drive_type = drive_type_choice(drive_type->discrete);
    if (previous.drive_amount == drive_amount && previous.drive_type == candidate.drive_type) {
        candidate.drive = previous.drive;
    } else {
        candidate.drive = prepare_drive_saturator(drive_amount, candidate.drive_type);
        if (!std::isfinite(candidate.drive.dry) || !std::isfinite(candidate.drive.wet) ||
            !std::isfinite(candidate.drive.input_scale)) return false;
    }
    switch (type->discrete) {
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE_LADDER24: request.type = CharacterFilterType::ladder24; break;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE_MS20: request.type = CharacterFilterType::ms20; break;
    case SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TYPE_DIODE18: request.type = CharacterFilterType::diode18; break;
    default: request.type = CharacterFilterType::clean12; break;
    }
    request.bass_compensation = (request.type == CharacterFilterType::ladder24 ||
                                 request.type == CharacterFilterType::diode18) &&
        compensation->discrete == SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_BASS_COMP_ON;
    return true;
}

/* Scales a program-level gain down once the loop free-oscillates, where oscillation adds to the level. */
float oscillation_level_trim(float resonance) {
    float over = (resonance - character_oscillation_onset) / (1 - character_oscillation_onset);
    over = over < 0 ? 0 : over > 1 ? 1 : over;
    return 1 - character_oscillation_level_droop * over * over;
}
}

LadderCoefficients prepare_ladder(float g, float resonance, bool bass_compensation) {
    const float stage = g / (1 + g);
    const float hold = 1 - stage;
    const float k = resonance * ladder_maximum_feedback;
    const float stage2 = stage * stage;
    const float solve = 1 / (1 + k * stage2 * stage2);
    const float scale = -k * solve * hold;
    LadderCoefficients output;
    output.stage = stage;
    const float restored = (1 + k) * oscillation_level_trim(resonance) * solve / ladder_output_scale;
    output.output_scale = ladder_output_scale;
    output.input = restored;
    if (!bass_compensation) {
        constexpr float open_corner = filter_bilinear_g(ladder_bass_open_corner_hz);
        constexpr float inverse_full_g = 1 / filter_bilinear_g(ladder_full_makeup_cutoff_hz);
        const float fraction = g * inverse_full_g;
        const float openness = fraction < 1 ? fraction : 1;
        const float corner_limit = open_corner * (ladder_bass_corner_range - openness);
        const float corner = g * ladder_bass_highpass_ratio;
        const float highpass_g = corner < corner_limit ? corner : corner_limit;
        const float share = ladder_makeup_minimum_share +
            openness * (ladder_makeup_maximum_share - ladder_makeup_minimum_share);
        const float loss = ladder_bass_loss_slope * k;
        output.bass_loss = true;
        output.highpass = highpass_g / (1 + highpass_g);
        output.input = restored / (1 + loss * (1 - share));
        output.feed_forward = output.input * loss;
    }
    output.weight0 = scale * stage2 * stage;
    output.weight1 = scale * stage2;
    output.weight2 = scale * stage;
    output.weight3 = scale;
    return output;
}

Ms20Coefficients prepare_ms20(float g, float resonance) {
    const float stage = g / (1 + g);
    const float hold = 1 - stage;
    const float k = resonance * ms20_maximum_feedback;
    const float alpha = 1 / (1 - k * stage * hold);
    Ms20Coefficients output;
    output.stage = stage;
    output.loop_input = alpha * ms20_passband_gain * oscillation_level_trim(resonance) / ms20_output_scale;
    output.output_scale = ms20_output_scale;
    output.weight2 = alpha * k * hold * hold;
    output.weight3 = -alpha * hold;
    output.feedback = k;
    return output;
}

DiodeCoefficients prepare_diode(float g, float resonance, bool bass_compensation) {
    const float stage = g / (1 + g);
    const float hold = 1 - stage;
    const float highpass_g = g * diode_feedback_highpass_ratio;
    const float highpass = highpass_g / (1 + highpass_g);
    const float k = resonance * diode_maximum_feedback;
    const float loop = k * (1 - highpass);
    const float solve = 1 / (1 + loop * stage * stage * stage);
    const float scale = -loop * solve;
    const float floor_g = g > diode_uncompensated_cutoff_floor_g ? g : diode_uncompensated_cutoff_floor_g;
    const float gain = bass_compensation ? diode_compensated_passband_gain :
        1 + diode_uncompensated_loss * resonance / floor_g;
    DiodeCoefficients output;
    output.stage = stage;
    output.input = solve * gain * oscillation_level_trim(resonance) / diode_output_scale;
    output.output_scale = diode_output_scale;
    output.compensation = bass_compensation ? output.input * k : 0;
    output.bass_compensation = bass_compensation;
    output.weight0 = scale * stage * stage * hold;
    output.weight1 = scale * stage * hold;
    output.weight2 = scale * hold;
    output.weight_highpass = -scale;
    output.highpass = highpass;
    return output;
}

bool SynthesisFilterPrepared::prepare_controls(const PreparedControls& controls, SynthesisFilterControls& output) {
    SynthesisFilterControls candidate{};
    const auto* cutoff = control_parameter(controls, lowpass_cutoff_id);
    const auto* resonance = control_parameter(controls, lowpass_resonance_id);
    if (cutoff == nullptr || resonance == nullptr ||
        !read_native(controls, lowpass_track_id, candidate.track) ||
        !read_native(controls, SLATE_PARAMETER_ENV_FILTER_AMOUNT, candidate.envelope_amount)) return false;
    candidate.authored = {cutoff->continuous, resonance->continuous};
    if (!read_character(controls, output, candidate)) return false;
    if (!prepare(candidate.authored)) return false;
    output = candidate;
    return true;
}

bool SynthesisFilter::begin_block(const SynthesisFilterControls& controls, const SynthesisFilterPrepared& neutral,
    SynthesisFilterPrepared& resolved, float key_norm, float filter_envelope, float cutoff_modulation,
    uint16_t ramp_frames) {
    auto request = controls.authored;
    bool started = false;
    if (controls.track == 0 && controls.envelope_amount == 0 && cutoff_modulation == 0) {
        started = neutral.matches(request) ? begin_block(neutral, ramp_frames) :
            resolved.prepare(request) && begin_block(resolved, ramp_frames);
    } else {
        if (!(key_norm >= pitch_key_norm_minimum && key_norm <= pitch_key_norm_maximum) ||
            !(filter_envelope >= 0 && filter_envelope <= 1)) return false;
        const float composed = request.cutoff + controls.track * key_norm +
                               controls.envelope_amount * filter_envelope + cutoff_modulation;
        if (!std::isfinite(composed)) return false;
        const auto& descriptor = slate_parameters[lowpass_cutoff_id];
        request.cutoff = composed <= descriptor.minimum ? descriptor.minimum :
            composed >= descriptor.maximum ? descriptor.maximum : composed;
        if (neutral.matches(request)) {
            started = begin_block(neutral, ramp_frames);
        } else if (resolved.matches(request)) {
            started = begin_block(resolved, ramp_frames);
        } else {
            float cutoff_hz = 0;
            if (!slate_parameter_to_physical(lowpass_cutoff_id, request.cutoff, &cutoff_hz) ||
                !std::isfinite(cutoff_hz)) return false;
            started = resolved.prepare_resolved(request, cutoff_hz) && begin_block(resolved, ramp_frames);
        }
    }
    if (started) set_drive(controls.drive);
    return started;
}

bool SynthesisFilterPrepared::prepare(const SynthesisFilterRequest& request) {
    if (matches(request)) return true;
    if (!slate_parameter_validate(lowpass_cutoff_id, {request.cutoff})) return false;
    float hz = cutoff_hz_;
    if ((!ready_ || cutoff_ != request.cutoff) &&
        (!slate_parameter_to_physical(lowpass_cutoff_id, request.cutoff, &hz) || !std::isfinite(hz)))
        return false;
    return prepare_cutoff_hz(request, hz);
}

bool SynthesisFilterPrepared::prepare_resolved(const SynthesisFilterRequest& request, float cutoff_hz) {
    return matches(request) || prepare_cutoff_hz(request, cutoff_hz);
}

bool SynthesisFilterPrepared::prepare_cutoff_hz(const SynthesisFilterRequest& request, float cutoff_hz) {
    if ((!ready_ || resonance_ != request.resonance) &&
        !slate_parameter_validate(lowpass_resonance_id, {request.resonance})) return false;
    const float next_cutoff_hz = !ready_ || cutoff_ != request.cutoff ? cutoff_hz : cutoff_hz_;
    const float g = !ready_ || next_cutoff_hz != cutoff_hz_ ? filter_bilinear_g(next_cutoff_hz) : coefficients_.g;
    if (!(g > 0 && std::isfinite(g))) return false;
    cutoff_hz_ = next_cutoff_hz;
    coefficients_.g = g;
    const float damping = filter_butterworth_damping +
        request.resonance * (synthesis_filter_minimum_damping - filter_butterworth_damping);
    switch (request.type) {
    case CharacterFilterType::ladder24:
        ladder_ = prepare_ladder(g, request.resonance, request.bass_compensation);
        break;
    case CharacterFilterType::ms20:
        ms20_ = prepare_ms20(g, request.resonance);
        break;
    case CharacterFilterType::diode18:
        diode_ = prepare_diode(g, request.resonance, request.bass_compensation);
        break;
    default:
        coefficients_ = prepare_filter(g, damping);
        break;
    }
    type_ = request.type;
    bass_compensation_ = request.bass_compensation;
    cutoff_ = request.cutoff;
    resonance_ = request.resonance;
    ready_ = true;
    return true;
}
}
