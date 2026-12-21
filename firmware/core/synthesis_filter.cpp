/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "synthesis_filter.h"
#include "saturating_counter.h"
#include "timing.h"

namespace slate {
bool SynthesisFilter::initialize(const SynthesisFilterPrepared& prepared) {
    if (!prepared.ready()) return false;
    *this = {};
    return begin_block(prepared);
}
void SynthesisFilter::clear_history(CharacterFilterType type) {
    switch (type) {
    case CharacterFilterType::ladder24: ladder_history_ = {}; break;
    case CharacterFilterType::ms20: ms20_history_ = {}; break;
    case CharacterFilterType::diode18: diode_history_ = {}; break;
    default: history_ = {}; break;
    }
}

bool SynthesisFilter::begin_block(const SynthesisFilterPrepared& prepared, uint16_t ramp_frames) {
    if (!prepared.ready() || ramp_frames > SLATE_AUDIO_BLOCK_FRAMES) return false;
    const auto type = prepared.type();
    if (ready_ && type != type_) {
        fading_type_ = type_;
        fade_remaining_ = SLATE_AUDIO_BLOCK_FRAMES;
        remaining_ = 0;
        clear_history(type);
        if (type == CharacterFilterType::clean12) ready_ = false;
    }
    type_ = type;
    if (type == CharacterFilterType::ladder24) {
        ladder_ = prepared.ladder();
        ready_ = true;
        return true;
    }
    if (type == CharacterFilterType::diode18) {
        diode_ = prepared.diode();
        ready_ = true;
        return true;
    }
    if (type == CharacterFilterType::ms20) {
        ms20_ = prepared.ms20();
        ready_ = true;
        return true;
    }
    const auto next = prepared.coefficients();
    if (ready_ && ramp_frames != 0 && remaining_ == 0 &&
        next.a1 == target_.a1 && next.a2 == target_.a2 && next.a3 == target_.a3 && next.g == target_.g) return true;
    if (ramp_frames != 0 && ready_) {
        const float reciprocal = 1 / static_cast<float>(ramp_frames);
        slope_ = {(next.a1 - target_.a1) * reciprocal, (next.a2 - target_.a2) * reciprocal,
                  (next.a3 - target_.a3) * reciprocal, 0};
    }
    remaining_ = ready_ ? ramp_frames : 0;
    target_ = next;
    const float cutoff = prepared.cutoff_hz();
    bounded_input_ = cutoff >= slate_parameters[SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF].physical_minimum &&
        cutoff <= filter_qualified_ceiling_hz && next.damping >= synthesis_filter_minimum_damping &&
        next.damping <= filter_butterworth_damping;
    ready_ = true;
    return true;
}
template<bool ramping>
[[gnu::always_inline]] inline void SynthesisFilter::render_span(const float* input, float* output, uint16_t frames) {
    const auto target = target_;
    const auto slope = slope_;
    auto coefficients = target;
    auto history = history_;
#if defined(SLATE_TIMING)
    uint32_t reset_count = 0;
#endif
    uint16_t first_frame = 0;
    if (!history.within_bounds(synthesis_filter_state_limit)) {
        history = {};
        output[0] = 0;
        faults_ = slate_saturating_increment(faults_);
        first_frame = 1;
#if defined(SLATE_TIMING)
        reset_count = 1;
#endif
    }
    if constexpr (!ramping) {
        if (bounded_input_ &&
            history.within_bounds(filter_bounded_input_entry_fraction * synthesis_filter_state_limit)) {
            first_frame += render_bounded_filter_prefix(input + first_frame, output + first_frame,
                frames - first_frame, utility_lowpass_state_limit, [&](float sample) {
                    return history.advance(sample, target);
                });
        }
    }
    float remaining = 0;
    if constexpr (ramping) remaining = static_cast<float>(remaining_ - first_frame - 1);
    for (uint16_t frame = first_frame; frame < frames; ++frame) {
        if constexpr (ramping) {
            coefficients.a1 = target.a1 - slope.a1 * remaining;
            coefficients.a2 = target.a2 - slope.a2 * remaining;
            coefficients.a3 = target.a3 - slope.a3 * remaining;
            --remaining;
        }
        float sample_output = history.advance<false, ramping>(input[frame], coefficients);
        if (!history.within_bounds(synthesis_filter_state_limit)) {
            history = {};
            sample_output = 0;
            faults_ = slate_saturating_increment(faults_);
#if defined(SLATE_TIMING)
            ++reset_count;
#endif
        }
        output[frame] = sample_output;
    }
    if constexpr (ramping) remaining_ -= frames;
    history_ = history;
#if defined(SLATE_TIMING)
    if (reset_count != 0) timing_record_filter_resets(reset_count);
#endif
}

void SynthesisFilter::render_character(CharacterFilterType type, const float* input, float* output,
                                       uint16_t frames) {
    const bool valid = type == CharacterFilterType::ladder24 ? ladder_history_.within_bounds(ladder_state_limit) :
        type == CharacterFilterType::diode18 ? diode_history_.within_bounds(diode_state_limit) :
        ms20_history_.within_bounds(ms20_state_limit);
    if (!valid) {
        clear_history(type);
        faults_ = slate_saturating_increment(faults_);
#if defined(SLATE_TIMING)
        timing_record_filter_resets(1);
#endif
    }
    if (type == CharacterFilterType::diode18) {
        if (diode_.bass_compensation) render_diode<true>(input, output, frames, diode_, diode_history_);
        else render_diode<false>(input, output, frames, diode_, diode_history_);
    } else if (type == CharacterFilterType::ladder24) {
        if (ladder_.bass_loss) render_ladder<true>(input, output, frames, ladder_, ladder_history_);
        else render_ladder<false>(input, output, frames, ladder_, ladder_history_);
    } else {
        render_ms20(input, output, frames, ms20_, ms20_history_);
    }
}

void SynthesisFilter::render_type(CharacterFilterType type, const float* input, float* output, uint16_t frames) {
    if (type != CharacterFilterType::clean12) {
        render_character(type, input, output, frames);
        return;
    }
    const uint16_t ramp_frames = remaining_ < frames ? remaining_ : frames;
    if (ramp_frames != 0) render_span<true>(input, output, ramp_frames);
    if (ramp_frames < frames) render_span<false>(input + ramp_frames, output + ramp_frames, frames - ramp_frames);
}

void SynthesisFilter::set_drive(const DriveSaturator& drive) {
    if (!drive_ready_) {
        drive_ = drive_start_ = drive_target_ = drive;
        drive_ramp_remaining_ = 0;
        drive_ready_ = true;
        return;
    }
    /* A type change ramps to bypass, then into the new type from the next block. */
    DriveSaturator next = drive;
    if (next.type != drive_.type) {
        if (drive_.wet == 0) drive_ = {1, 0, next.input_scale, next.type};
        else next = {1, 0, drive_.input_scale, drive_.type};
    }
    if (next.wet == 0 && drive_.wet == 0) {
        drive_ = drive_target_ = next;
        drive_ramp_remaining_ = 0;
    } else if (next != drive_target_) {
        drive_start_ = drive_;
        drive_target_ = next;
        drive_ramp_remaining_ = SLATE_AUDIO_BLOCK_FRAMES;
    }
}

bool SynthesisFilter::render(const float* input, float* output, uint16_t frames) {
    if (!ready_ || input == nullptr || output == nullptr || frames == 0 ||
        frames > SLATE_AUDIO_BLOCK_FRAMES) return false;
    if (fade_remaining_ == 0) {
        render_type(type_, input, output, frames);
    } else {
        float retiring[SLATE_AUDIO_BLOCK_FRAMES];
        render_type(fading_type_, input, retiring, frames);
        render_type(type_, input, output, frames);
        constexpr float fade_step = 1.0f / SLATE_AUDIO_BLOCK_FRAMES;
        const uint16_t fade_frames = fade_remaining_ < frames ? fade_remaining_ : frames;
        float weight = static_cast<float>(SLATE_AUDIO_BLOCK_FRAMES - fade_remaining_ + 1) * fade_step;
        for (uint16_t frame = 0; frame < fade_frames; ++frame, weight += fade_step)
            output[frame] = retiring[frame] + (output[frame] - retiring[frame]) * weight;
        fade_remaining_ -= fade_frames;
    }
    if (drive_ready_) {
        if (drive_ramp_remaining_ == 0) {
            render_drive_saturator(output, output, frames, drive_target_);
        } else {
            const uint16_t offset = static_cast<uint16_t>(SLATE_AUDIO_BLOCK_FRAMES - drive_ramp_remaining_);
            const uint16_t ramp_frames = drive_ramp_remaining_ < frames ? drive_ramp_remaining_ : frames;
            drive_ = render_drive_saturator_ramp(output, output, ramp_frames, drive_start_, drive_target_,
                                                 offset, SLATE_AUDIO_BLOCK_FRAMES);
            drive_ramp_remaining_ = static_cast<uint16_t>(drive_ramp_remaining_ - ramp_frames);
            if (ramp_frames < frames)
                render_drive_saturator(output + ramp_frames, output + ramp_frames,
                                       static_cast<uint16_t>(frames - ramp_frames), drive_target_);
        }
        if (drive_adds_dc(drive_target_.type) || drive_dc_blocker_.active()) drive_dc_blocker_.render(output, frames);
        else drive_dc_blocker_ = {};
    }
    return true;
}
}
