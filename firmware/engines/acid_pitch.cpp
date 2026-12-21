/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "acid_pitch.h"
#include "acid_controls.h"
#include <cmath>
#include "audio_cadence.h"
#include "octave_ratio.h"
#include "shared_pitch.h"

namespace slate {
namespace {
constexpr float natural_log_per_octave = 1 / octaves_per_natural_log;
constexpr float acid_pitch_bend_range_octaves =
    pitch_bend_range_semitones / semitones_per_octave;
constexpr float motion_cubic_exponent_limit = 0.03125f;
constexpr float exponential_quadratic = 1.0f / 2.0f;
constexpr float exponential_cubic = 1.0f / 6.0f;

inline float motion_ratio(float octave_delta) {
    const float exponent = octave_delta * natural_log_per_octave;
    if (std::fabs(exponent) > motion_cubic_exponent_limit)
        return octave_ratio(octave_delta);
    return 1 + exponent * (1 + exponent * (exponential_quadratic + exponent * exponential_cubic));
}
}

void AcidPitch::reset() {
    const auto reference = SharedPitchService::from_key(midi_reference_key);
    const float reference_log = octave_count(reference.reference_hz);
    generation_ = 0;
    target_pitch_ = reference;
    bend_ramp_ = {normalized_pitch_bend_center, normalized_pitch_bend_center};
    current_log2_frequency_ = reference_log;
    target_log2_frequency_ = reference_log;
    slide_ = {};
    current_key_norm_ = reference.key_norm;
    target_key_norm_ = reference.key_norm;
    key_residual_ = 0;
    slide_response_ = 0;
    maximum_log_frequency_ = octave_count(audio_native_rate_hz * safe_oscillator_frequency_fraction);
    bend_target_ = normalized_pitch_bend_center;
    bend_semitones_ = 0;
    modulation_semitones_ = 0;
    increment_ = oscillator_phase_increment(reference.reference_hz, acid_maximum_phase_increment);
    current_unbent_increment_ = static_cast<float>(increment_);
    release_increment_ = increment_;
    slide_frames_ = 0;
    nominal_frames_ = 0;
    frame_position_ = 0;
    bend_ramp_start_ = 0;
    gate_ = false;
    has_pitch_ = false;
    bend_ramping_ = false;
}

void AcidPitch::retire_articulation() {
    slide_.reset();
    key_residual_ = 0;
    gate_ = false;
    has_pitch_ = false;
}

EngineOpStatus AcidPitch::prepare_block(const PreparedControls& input, uint16_t frames) {
    if (!input.compatible_with(EngineId::acid) || input.sound == nullptr ||
        input.sound->engine_generation != input.generation || frames == 0 ||
        frames > SLATE_AUDIO_BLOCK_FRAMES || input.generation < generation_ ||
        (has_pitch_ && nominal_frames_ != 0 && frame_position_ != nominal_frames_) ||
        !valid_normalized_pitch_bend(input.pitch_bend)) return EngineOpStatus::rejected;

    const auto& acid = acid_prepared(*input.sound);
    if (!(acid.slide_response >= 0 && acid.slide_response < 1 &&
          std::isfinite(acid.slide_response))) return EngineOpStatus::rejected;

    if (slide_.active()) {
        const float anchor = unbent_increment_for(current_log2_frequency_);
        if (!(anchor > 0)) return EngineOpStatus::rejected;
        current_unbent_increment_ = anchor;
    }
    bend_semitones_ = input.pitch_bend * pitch_bend_range_semitones;
    const float bend = bend_semitones_ + modulation_semitones_;
    generation_ = input.generation;
    slide_response_ = acid.slide_response;
    slide_frames_ = acid.slide_frames;
    bend_ramp_ = {bend_target_, bend};
    bend_ramping_ = bend_target_ != bend;
    bend_target_ = bend;
    nominal_frames_ = frames;
    frame_position_ = 0;
    bend_ramp_start_ = 0;
    return EngineOpStatus::applied;
}

bool AcidPitch::valid_boundary(const EngineBlockContext& block) const {
    return generation_ != 0 && block.frames == nominal_frames_ && block.frames != 0 &&
        block.frame_offset < block.frames &&
        (block.frame_offset == frame_position_ ||
         (!has_pitch_ && block.frame_offset >= frame_position_));
}

float AcidPitch::bend_at(uint16_t frame) const {
    return bend_ramping_ ? bend_ramp_.value(static_cast<uint16_t>(frame - bend_ramp_start_),
                                            static_cast<uint16_t>(nominal_frames_ - bend_ramp_start_))
                          : bend_target_;
}

void AcidPitch::set_modulation_pitch(float semitones, const EngineBlockContext& block) {
    if (modulation_semitones_ == semitones) return;
    modulation_semitones_ = semitones;
    const float target = bend_semitones_ + semitones;
    const float previous = block.frame_offset <= bend_ramp_start_ ? bend_ramp_.previous :
        bend_at(static_cast<uint16_t>(block.frame_offset - 1));
    bend_target_ = target;
    bend_ramp_ = {previous, target};
    bend_ramp_start_ = block.frame_offset;
    bend_ramping_ = previous != target;
    if (!bend_ramping_ && gate_ && !slide_.active())
        increment_ = increment_for(current_log2_frequency_, target);
}

float AcidPitch::unbent_increment_for(float log2_frequency) const {
    if (!std::isfinite(log2_frequency)) return 0;
    const float frequency = octave_ratio(log2_frequency);
    if (!std::isfinite(frequency) || !(frequency > 0)) return 0;
    return static_cast<float>(oscillator_phase_increment(frequency, UINT32_MAX));
}

uint32_t AcidPitch::increment_for(float log2_frequency, float bend_semitones) const {
    const float bent_log = log2_frequency + bend_semitones / semitones_per_octave;
    if (bent_log >= maximum_log_frequency_) return acid_maximum_phase_increment;
    return static_cast<uint32_t>(unbent_increment_for(bent_log));
}

uint32_t AcidPitch::target_increment() const {
    if (!gate_) return has_pitch_ ? release_increment_ : increment_;
    return increment_for(target_log2_frequency_, bend_target_);
}

uint32_t AcidPitch::combine_increment(float unbent_increment, float bend_multiplier) const {
    const float combined = unbent_increment * bend_multiplier;
    if (!(combined > 0 && std::isfinite(combined))) return 0;
    if (combined >= static_cast<float>(acid_maximum_phase_increment))
        return acid_maximum_phase_increment;
    return static_cast<uint32_t>(combined);
}

void AcidPitch::retarget(float target_log2_frequency, float target_key_norm, uint32_t frames, float response) {
    target_log2_frequency_ = target_log2_frequency;
    target_key_norm_ = target_key_norm;
    key_residual_ = target_key_norm - current_key_norm_;
    if (!slide_.start(target_log2_frequency_ - current_log2_frequency_, frames, response, semitones_per_octave)) {
        current_log2_frequency_ = target_log2_frequency_;
        current_key_norm_ = target_key_norm_;
        key_residual_ = 0;
        current_unbent_increment_ = unbent_increment_for(current_log2_frequency_);
    }
}

EngineOpStatus AcidPitch::apply_action(const EngineNoteAction& action,
    const EngineBlockContext& block, EnvelopeActionKind& envelope_action, float transition_seconds) {
    if (!valid_engine_note_action(action)) return EngineOpStatus::rejected;
    const bool native = action.kind == EngineActionKind::step;
    const bool release = action.kind == EngineActionKind::note_off ||
        (native && action.step_kind == StepKind::rest);
    const bool tie = native && action.step_kind == StepKind::tie;
    const bool pitch_on = action.kind == EngineActionKind::note_on ||
        (native && action.step_kind == StepKind::note);
    if (!release && !tie && !pitch_on) return EngineOpStatus::rejected;

    const bool boundary_release = release && block.frame_offset == 0 &&
        frame_position_ == nominal_frames_ && nominal_frames_ != 0;
    if (!boundary_release && !valid_boundary(block)) return EngineOpStatus::rejected;

    EnvelopeActionKind resolved = EnvelopeActionKind::unchanged;
    if (release) {
        if (has_pitch_) release_increment_ = increment_;
        if (release_increment_ == 0) return EngineOpStatus::rejected;
        increment_ = release_increment_;
        slide_.reset();
        key_residual_ = 0;
        gate_ = false;
        resolved = EnvelopeActionKind::release;
    } else if (tie) {
        if (gate_ && has_pitch_) resolved = EnvelopeActionKind::tie;
    } else if (pitch_on) {
        float target_log = octave_count(action.pitch.reference_hz);
        if (!std::isfinite(target_log)) return EngineOpStatus::rejected;
        const float unbent_limit = maximum_log_frequency_ + acid_pitch_bend_range_octaves;
        if (target_log > unbent_limit) target_log = unbent_limit;
        const uint8_t connection_flags = native
            ? static_cast<uint8_t>(gate_continuous | slide)
            : static_cast<uint8_t>(gate_continuous);
        const bool connected = (action.flags & force_retrigger) == 0 &&
            gate_ && (action.flags & connection_flags) != 0;
        const bool native_slide = native && connected && (action.flags & slide) != 0;
        const bool same_target = action.pitch.key == target_pitch_.key &&
            target_log == target_log2_frequency_;
        target_pitch_ = action.pitch;
        has_pitch_ = true;
        gate_ = true;

        if (connected && same_target && slide_.active() && (!native || native_slide)) {
            resolved = EnvelopeActionKind::slide;
        } else if (connected && (!native || native_slide) && target_log != current_log2_frequency_) {
            const auto frames = transition_seconds >= 0
                ? ceil_binary32_product(transition_seconds, audio_native_rate_hz) : slide_frames_;
            const float response = frames == slide_frames_ ? slide_response_ : slide_response_for_frames(frames);
            retarget(target_log, action.pitch.key_norm, frames, response);
            resolved = !slide_.active() ? EnvelopeActionKind::connected_note :
                                          EnvelopeActionKind::slide;
        } else {
            retarget(target_log, action.pitch.key_norm, 0);
            resolved = connected ? EnvelopeActionKind::connected_note : EnvelopeActionKind::trigger;
        }

        if (!connected || !slide_.active()) {
            increment_ = increment_for(current_log2_frequency_, bend_at(block.frame_offset));
            if (!connected) release_increment_ = increment_;
        }
        if (increment_ == 0) return EngineOpStatus::rejected;
    }
    if (!boundary_release) frame_position_ = block.frame_offset;
    envelope_action = resolved;
    return EngineOpStatus::applied;
}

bool AcidPitch::prepare_span(uint32_t* increments, uint16_t frames, const EngineBlockContext& block,
                             bool* constant) {
    if (increments == nullptr || frames == 0 || !valid_boundary(block) ||
        frames > block.frames - block.frame_offset) return false;

    const bool static_release = has_pitch_ && !gate_;
    const bool static_reference = !has_pitch_ && !gate_;
    const bool moving = gate_ && slide_.active();
    const bool fixed = static_release || static_reference || (!moving && !bend_ramping_);
    if (constant != nullptr) *constant = fixed;
    if (fixed) {
        if (!static_release && !static_reference && increment_ == 0) return false;
        if (static_release) increment_ = release_increment_;
        increments[0] = increment_;
        frame_position_ = static_cast<uint16_t>(block.frame_offset + frames);
        if (bend_ramping_ && frame_position_ == nominal_frames_) bend_ramping_ = false;
        return true;
    }

    const float active_slide_decay = 1 - slide_.response;
    const float steady_bend = bend_ramping_ || bend_target_ == 0 ? 1 :
        octave_ratio(bend_target_ / semitones_per_octave);
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const uint16_t position = static_cast<uint16_t>(block.frame_offset + frame);
        if (moving && slide_.active()) {
            float log_step = 0;
            const bool settled = slide_.step(log_step, semitones_per_octave);
            key_residual_ *= active_slide_decay;
            current_unbent_increment_ *= motion_ratio(log_step);
            if (settled) {
                key_residual_ = 0;
                current_log2_frequency_ = target_log2_frequency_;
                current_key_norm_ = target_key_norm_;
                current_unbent_increment_ = unbent_increment_for(current_log2_frequency_);
                if (!bend_ramping_) {
                    increment_ = increment_for(current_log2_frequency_, bend_target_);
                    if (increment_ == 0) return false;
                    for (; frame < frames; ++frame) increments[frame] = increment_;
                    break;
                }
            }
        }

        const float bend_multiplier = bend_ramping_ ?
            motion_ratio(bend_at(position) / semitones_per_octave) : steady_bend;
        increment_ = combine_increment(current_unbent_increment_, bend_multiplier);
        if (increment_ == 0) return false;
        increments[frame] = increment_;
    }
    if (moving && slide_.active()) {
        current_log2_frequency_ = target_log2_frequency_ - slide_.residual;
        current_key_norm_ = target_key_norm_ - key_residual_;
    }
    frame_position_ = static_cast<uint16_t>(block.frame_offset + frames);
    if (bend_ramping_ && frame_position_ == nominal_frames_) {
        bend_ramping_ = false;
        if (gate_ && !slide_.active()) {
            current_unbent_increment_ = unbent_increment_for(current_log2_frequency_);
            increment_ = increment_for(current_log2_frequency_, bend_target_);
            if (increment_ == 0) return false;
            increments[frames - 1] = increment_;
        }
    }
    return true;
}
}
