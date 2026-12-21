/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ACID_PITCH_H
#define SLATE_ACID_PITCH_H

#include <cstdint>
#include <type_traits>
#include "block_ramp.h"
#include "control_preparation.h"
#include "oscillator_phase.h"

namespace slate {
constexpr uint32_t acid_maximum_phase_increment = static_cast<uint32_t>(
    oscillator_phase_period * safe_oscillator_frequency_fraction);

class AcidPitch {
public:
    void reset();
    void retire_articulation();
    EngineOpStatus prepare_block(const PreparedControls& controls, uint16_t frames);
    EngineOpStatus apply_action(const EngineNoteAction& action, const EngineBlockContext& block,
                                EnvelopeActionKind& envelope_action, float transition_seconds = -1);
    void set_modulation_pitch(float semitones, const EngineBlockContext& block);
    bool prepare_span(uint32_t* increments, uint16_t frames, const EngineBlockContext& block,
                      bool* constant = nullptr);

    float key_norm() const { return current_key_norm_; }
    float note_key_norm() const { return target_pitch_.key_norm; }
    uint32_t increment() const { return increment_; }
    uint32_t target_increment() const;
    uint32_t remaining_frames() const { return slide_.remaining; }
    bool gate() const { return gate_; }
    bool sliding() const { return slide_.active(); }

private:
    bool valid_boundary(const EngineBlockContext& block) const;
    float bend_at(uint16_t frame) const;
    float unbent_increment_for(float log2_frequency) const;
    uint32_t increment_for(float log2_frequency, float bend_semitones) const;
    uint32_t combine_increment(float unbent_increment, float bend_multiplier) const;
    void retarget(float target_log2_frequency, float target_key_norm, uint32_t frames, float response = 0);

    uint64_t generation_;
    ResolvedPitch target_pitch_;
    BlockRamp bend_ramp_;
    float current_log2_frequency_;
    float target_log2_frequency_;
    ExponentialSlide slide_;
    float current_key_norm_;
    float target_key_norm_;
    float key_residual_;
    float slide_response_;
    float maximum_log_frequency_;
    float bend_target_;
    float bend_semitones_;
    float modulation_semitones_;
    float current_unbent_increment_;
    uint32_t increment_;
    uint32_t release_increment_;
    uint32_t slide_frames_;
    uint16_t nominal_frames_;
    uint16_t frame_position_;
    uint16_t bend_ramp_start_;
    bool gate_;
    bool has_pitch_;
    bool bend_ramping_;
};

static_assert(std::is_trivially_copyable<AcidPitch>::value, "explicit Acid pitch lifetime");
}
#endif
