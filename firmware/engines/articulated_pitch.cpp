/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "articulated_pitch.h"
#include "audio_cadence.h"
#include "control_preparation.h"
#include "binary32_integer.h"
#include "modulation_program.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate {
namespace {
bool same_pitch_field(const PreparedControls& left, const PreparedControls& right, uint16_t index) {
    return left.values[index].discrete == right.values[index].discrete;
}

bool same_pitch_fields(const PreparedControls& input, const PreparedControls* cached,
                       const ArticulatedPitchFields& fields) {
    if (cached == nullptr) return false;
    return same_pitch_field(input, *cached, fields.bend_range) &&
        same_pitch_field(input, *cached, fields.transition) &&
        same_pitch_field(input, *cached, fields.mode) &&
        input.values[fields.time].continuous == cached->values[fields.time].continuous &&
        (fields.register_value == no_register_parameter ||
         same_pitch_field(input, *cached, fields.register_value));
}

uint32_t duration_frames(float seconds) {
    const auto value = binary32_magnitude(seconds);
    if (value.significand == 0) return 0;
    const uint64_t numerator = static_cast<uint64_t>(value.significand) * SLATE_CORE_CLOCK_HZ;
    const uint32_t shift = static_cast<uint32_t>(-value.exponent);
    if (shift >= integer_product_bits) return 1;
    const auto divided = divide_u64_constant<SLATE_AUDIO_FRAME_CYCLES>(numerator >> shift);
    const bool fraction = (numerator & ((UINT64_C(1) << shift) - 1)) != 0;
    return divided.whole + (divided.remainder != 0 || fraction);
}
}

void ArticulatedPitch::reset() {
    *this = {};
}

void ArticulatedPitch::reset_articulation() {
    pitch_ = {};
    retarget(0, 0, false);
    gate_ = false;
    has_pitch_ = false;
}

bool prepare_articulated_pitch_configuration(const PreparedControls& input,
                                             const ArticulatedPitchFields& fields,
                                             ArticulatedPitchConfiguration& output,
                                             const PreparedControls* cached) {
    if (input.modulation == nullptr || !input.compatible_with(input.modulation->engine_id)) return false;
    if (same_pitch_fields(input, cached, fields)) {
        output = cached->sound->pitch;
        return true;
    }
    const auto& layout = *input.modulation->layout;
    const auto& range = input.values[fields.bend_range];
    const auto& transition = input.values[fields.transition];
    const auto& mode = input.values[fields.mode];
    const auto& time = input.values[fields.time];
    const auto valid_field = [&](uint16_t index) {
        const auto parameter = static_cast<uint32_t>(layout.parameters[index] - slate_parameters);
        return slate_parameter_validate(parameter, input.values[index]);
    };
    if (!valid_field(fields.bend_range) || !valid_field(fields.transition) ||
        !valid_field(fields.mode) || !valid_field(fields.time)) return false;
    ArticulatedPitchConfiguration candidate{};
    candidate.register_multiplier = wavetable_pitch_scale;
    if (fields.register_value != no_register_parameter) {
        const auto& reg = input.values[fields.register_value];
        const auto parameter = static_cast<uint32_t>(layout.parameters[fields.register_value] - slate_parameters);
        if (!slate_parameter_validate(parameter, reg) ||
            !slate_parameter_to_physical(parameter,
                static_cast<float>(reg.discrete), &candidate.register_multiplier)) return false;
    }
    candidate.bend_range = static_cast<uint8_t>(range.discrete);
    candidate.portamento_frames = duration_frames(time.continuous);
    candidate.legato = transition.discrete == fields.legato;
    candidate.portamento_mode = mode.discrete == fields.portamento_on ? PortamentoMode::on :
        mode.discrete == fields.portamento_automatic ? PortamentoMode::automatic : PortamentoMode::off;
    output = candidate;
    return true;
}

uint32_t ArticulatedPitch::phase_increment(const ResolvedPitch& pitch, const Controls& controls) {
#if defined(SLATE_TIMING)
    ProfileProbe probe(SLATE_TIMING_PITCH_CONVERSION);
#endif
    /* The register is an exact power of two. MIDI keys 0..127, bend +/-24
     * semitones and registers 16'..2' bound the numerator to 63 bits and
     * the divisor to 28 bits, including the exact output cadence. */
    return oscillator_phase_increment(pitch, controls.bend_multiplier,
                                      controls.register_multiplier, sub_maximum_phase_increment);
}

void ArticulatedPitch::retarget(uint32_t target, uint32_t frames, bool semantic) {
    target_ = target;
    remaining_ = frames;
    denominator_ = frames;
    error_ = 0;
    semantic_motion_ = semantic && frames != 0;
    if (frames == 0) {
        current_ = target;
        quotient_ = 0;
        remainder_ = 0;
        return;
    }
    const uint32_t distance = target >= current_ ? target - current_ : current_ - target;
    quotient_ = distance / frames;
    remainder_ = distance % frames;
}

EngineOpStatus ArticulatedPitch::prepare_block(const PreparedControls& input, uint16_t frames) {
    if (frames == 0 || frames > SLATE_AUDIO_BLOCK_FRAMES ||
        (has_pitch_ && frame_position_ != nominal_frames_) ||
        input.generation < controls_.generation || input.modulation == nullptr)
        return EngineOpStatus::rejected;

    const EngineId owner = input.modulation->engine_id;
    if (!valid_engine_id(owner) ||
        !input.compatible_with(owner) ||
        input.sound == nullptr || input.sound->envelopes.generation != input.generation ||
        !(input.sound->pitch.register_multiplier > 0 && std::isfinite(input.sound->pitch.register_multiplier)) ||
        !valid_normalized_pitch_bend(input.pitch_bend))
        return EngineOpStatus::rejected;

    const bool controls_changed = input.generation != controls_.generation ||
        input.sound != controls_.sound_owner || owner != controls_.owner;
    if (!controls_changed && input.pitch_bend * controls_.bend_range == controls_.bend_semitones) {
        nominal_frames_ = frames;
        frame_position_ = 0;
        return EngineOpStatus::applied;
    }

    const bool initial = controls_.generation == 0;
    const float previous_register = controls_.register_multiplier;
    const float previous_bend = controls_.bend_multiplier;
    if (controls_changed) {
        const auto& config = input.sound->pitch;
        controls_.generation = input.generation;
        controls_.sound_owner = input.sound;
        controls_.register_multiplier = config.register_multiplier;
        controls_.portamento_frames = config.portamento_frames;
        controls_.legato = config.legato;
        controls_.portamento_mode = config.portamento_mode;
        controls_.bend_range = config.bend_range;
        controls_.owner = owner;
    }
    const float bend_semitones = input.pitch_bend * controls_.bend_range;
    if (initial || bend_semitones != controls_.bend_semitones) {
        controls_.bend_semitones = bend_semitones;
        controls_.bend_multiplier = pitch_ratio_for_semitones(bend_semitones + controls_.modulation_semitones);
    }
    const bool register_changed = previous_register != controls_.register_multiplier;
    const bool bend_changed = previous_bend != controls_.bend_multiplier;
    if (has_pitch_ && gate_ && (register_changed || bend_changed)) {
        const uint32_t target = phase_increment(pitch_, controls_);
        if (semantic_motion_ && remaining_ != 0) {
            if (target != target_) retarget(target, remaining_, true);
        } else if (register_changed) {
            retarget(target, 0, false);
        } else if (target != target_) {
            retarget(target, SLATE_AUDIO_BLOCK_FRAMES, false);
        }
    }
    nominal_frames_ = frames;
    frame_position_ = 0;
    return EngineOpStatus::applied;
}

void ArticulatedPitch::set_modulation_pitch(float semitones, const EngineBlockContext& block) {
    if (controls_.modulation_semitones == semitones) return;
    stage_modulation_pitch(semitones);
    retarget_modulation_pitch(block);
}

void ArticulatedPitch::stage_modulation_pitch(float semitones) {
    if (controls_.modulation_semitones == semitones) return;
    controls_.modulation_semitones = semitones;
    controls_.bend_multiplier = pitch_ratio_for_semitones(controls_.bend_semitones + semitones);
}

void ArticulatedPitch::retarget_modulation_pitch(const EngineBlockContext& block) {
    if (!has_pitch_ || !gate_) return;
    const auto target = phase_increment(pitch_, controls_);
    if (target != target_) {
        const bool gliding = semantic_motion_ && remaining_ != 0;
        retarget(target, gliding ? remaining_ : block.frames - block.frame_offset, gliding);
    }
}

bool ArticulatedPitch::valid_boundary(const EngineBlockContext& block) const {
    return controls_.generation != 0 && block.frames == nominal_frames_ &&
        block.frames != 0 && block.frame_offset < block.frames &&
        (block.frame_offset == frame_position_ ||
         (!has_pitch_ && block.frame_offset >= frame_position_));
}

namespace {
bool releases_gate(const EngineNoteAction& action) {
    return action.kind == EngineActionKind::note_off ||
        (action.kind == EngineActionKind::step && action.step_kind == StepKind::rest);
}
}

bool ArticulatedPitch::boundary_release(const EngineNoteAction& action,
                                        const EngineBlockContext& block) const {
    return releases_gate(action) && block.frame_offset == 0 &&
        frame_position_ == nominal_frames_ && controls_.generation != 0 &&
        block.frames != 0 && block.frames <= SLATE_AUDIO_BLOCK_FRAMES;
}

bool ArticulatedPitch::admits_validated(const EngineNoteAction& action, const EngineBlockContext& block) const {
    return boundary_release(action, block) || valid_boundary(block);
}

bool ArticulatedPitch::admits(const EngineNoteAction& action, const EngineBlockContext& block) const {
    return valid_engine_note_action(action) && admits_validated(action, block);
}

EngineOpStatus ArticulatedPitch::apply_action(const EngineNoteAction& action,
    const EngineBlockContext& block, EnvelopeActionKind& envelope_action, float transition_seconds) {
    if (!admits(action, block)) return EngineOpStatus::rejected;
    return apply_admitted_action(action, block, envelope_action, transition_seconds);
}

EngineOpStatus ArticulatedPitch::apply_admitted_action(const EngineNoteAction& action,
    const EngineBlockContext& block, EnvelopeActionKind& envelope_action, float transition_seconds) {
    const bool boundary_release = this->boundary_release(action, block);
    const bool releases_gate = slate::releases_gate(action);
    EnvelopeActionKind resolved = EnvelopeActionKind::trigger;
    if (releases_gate) {
        retarget(current_, 0, false);
        gate_ = false;
        resolved = EnvelopeActionKind::release;
    } else if (action.kind == EngineActionKind::step && action.step_kind == StepKind::tie) {
        resolved = EnvelopeActionKind::tie;
    } else {
        const uint32_t target = phase_increment(action.pitch, controls_);
        bool glide = false;
        bool same_slide_target = false;
        if (action.kind == EngineActionKind::step) {
            const bool connected_slide = gate_ && (action.flags & slide) != 0;
            if (connected_slide) {
                resolved = EnvelopeActionKind::slide;
                glide = true;
                same_slide_target = action.pitch.key == pitch_.key && target == target_;
            } else if (gate_ && (action.flags & gate_continuous) != 0) {
                resolved = EnvelopeActionKind::connected_note;
            }
        } else {
            const bool retrigger = (action.flags & force_retrigger) != 0;
            const bool legato = !retrigger && gate_ && controls_.legato;
            if (legato) resolved = EnvelopeActionKind::legato;
            glide = !retrigger && gate_ && (controls_.portamento_mode == PortamentoMode::on ||
                                            (legato && controls_.portamento_mode == PortamentoMode::automatic));
        }
        if (!same_slide_target) {
            const uint32_t frames = glide && target != current_
                ? (transition_seconds >= 0 ? duration_frames(transition_seconds) : controls_.portamento_frames)
                : 0;
            retarget(target, frames, glide);
        }
        pitch_ = action.pitch;
        has_pitch_ = true;
        gate_ = true;
    }
    if (!boundary_release) frame_position_ = block.frame_offset;
    envelope_action = resolved;
    return EngineOpStatus::applied;
}

uint32_t ArticulatedPitch::block_peak_increment() const {
    const uint32_t rest = nominal_frames_ > frame_position_ ? nominal_frames_ - frame_position_ : 0;
    const uint32_t moving = remaining_ < rest ? remaining_ : rest;
    if (moving == 0) return current_;
    // The bounded trajectory keeps remainder * frames within 32 bits, as in prepare_span.
    const uint32_t travelled = quotient_ * moving + (error_ + remainder_ * moving) / denominator_;
    const uint32_t end = target_ >= current_ ? current_ + travelled : current_ - travelled;
    return end > current_ ? end : current_;
}

bool ArticulatedPitch::prepare_span(PhaseIncrementSpan& increments, uint16_t frames,
                                    const EngineBlockContext& block) {
    if (frames == 0 || !valid_boundary(block) || frames > block.frames - block.frame_offset)
        return false;

    PhaseIncrementSpan candidate{};
    candidate.start_ = current_;
    candidate.target_ = current_;
    candidate.moving_frames_ = static_cast<uint16_t>(remaining_ < frames ? remaining_ : frames);
    if (candidate.moving_frames_ != 0) {
        const bool increasing = target_ >= current_;
        candidate.signed_step_ = increasing ? static_cast<int32_t>(quotient_) :
            -static_cast<int32_t>(quotient_);
        candidate.signed_correction_ = increasing ? 1 : -1;
        candidate.remainder_ = remainder_;
        candidate.denominator_ = denominator_;
        candidate.error_ = error_;

        // The trajectory is bounded by one render span, so remainder * frames
        // fits in 32 bits. Advance the owned state without expanding samples.
        const uint32_t accumulated_error = error_ + remainder_ * candidate.moving_frames_;
        const uint32_t carry = accumulated_error / denominator_;
        const uint32_t travelled = quotient_ * candidate.moving_frames_ + carry;
        current_ = increasing ? current_ + travelled : current_ - travelled;
        error_ = accumulated_error - carry * denominator_;
        remaining_ -= candidate.moving_frames_;
        candidate.target_ = current_;
        if (remaining_ == 0) semantic_motion_ = false;
    }

    frame_position_ = static_cast<uint16_t>(block.frame_offset + frames);
    increments = candidate;
    return true;
}
}
