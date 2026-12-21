/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_ARTICULATED_PITCH_H
#define SLATE_ARTICULATED_PITCH_H

#include <limits>
#include "engine_controls.h"
#include "envelope.h"
#include "oscillator_phase.h"

namespace slate {
constexpr uint32_t sub_synthesis_frequency_divisor = 5;
constexpr uint64_t sub_phase_period = oscillator_phase_period;
constexpr uint32_t sub_maximum_phase_increment =
    static_cast<uint32_t>(sub_phase_period / sub_synthesis_frequency_divisor);
constexpr size_t articulated_pitch_state_bytes = 88;
// Keep the entire bent WT key range in the common trajectory before oscillator tuning.
constexpr float wavetable_pitch_scale = 0.125f;

struct PhaseIncrementCursor {
    uint32_t increment;
    uint32_t error;
};

/* A bounded linear phase-increment trajectory. The cursor starts before the
 * first moving sample and advances in render order. */
class PhaseIncrementSpan {
public:
    constexpr PhaseIncrementSpan() : PhaseIncrementSpan(0) {}
    static constexpr PhaseIncrementSpan constant(uint32_t increment) {
        return PhaseIncrementSpan(increment);
    }
    bool moving() const { return moving_frames_ != 0; }
    uint32_t target() const { return target_; }
    PhaseIncrementCursor cursor() const { return {start_, error_}; }

    uint32_t next(uint16_t frame, PhaseIncrementCursor& cursor) const {
        if (frame >= moving_frames_) return target_;
        cursor.increment += static_cast<uint32_t>(signed_step_);
        cursor.error += remainder_;
        if (cursor.error >= denominator_) {
            cursor.error -= denominator_;
            cursor.increment += static_cast<uint32_t>(signed_correction_);
        }
        return cursor.increment;
    }

private:
    friend class ArticulatedPitch;
    friend class SubSourceControls;
    constexpr explicit PhaseIncrementSpan(uint32_t increment)
        : start_(increment), remainder_(0), error_(0), denominator_(0), target_(increment),
          signed_step_(0), signed_correction_(0), moving_frames_(0) {}

    uint32_t start_;
    uint32_t remainder_;
    uint32_t error_;
    uint32_t denominator_;
    uint32_t target_;
    int32_t signed_step_;
    int32_t signed_correction_;
    uint16_t moving_frames_;
};

struct ArticulatedPitchConfiguration;
enum class PortamentoMode : uint8_t;
constexpr uint16_t no_register_parameter = std::numeric_limits<uint16_t>::max();
struct ArticulatedPitchFields {
    uint16_t bend_range;
    uint16_t transition;
    uint16_t mode;
    uint16_t time;
    uint16_t register_value;
    int32_t legato;
    int32_t portamento_on;
    int32_t portamento_automatic;
};
bool prepare_articulated_pitch_configuration(const PreparedControls&, const ArticulatedPitchFields&,
                                             ArticulatedPitchConfiguration&,
                                             const PreparedControls* cached = nullptr);

class ArticulatedPitch {
public:
    void reset();
    void reset_articulation();
    EngineOpStatus prepare_block(const PreparedControls& controls, uint16_t frames);
    /* Offset-zero cleanup after a consumed block needs no new preparation.
     * Keep that completed position until prepare_block starts the next block. */
    bool admits(const EngineNoteAction& action, const EngineBlockContext& block) const;
    bool admits_validated(const EngineNoteAction& action, const EngineBlockContext& block) const;
    EngineOpStatus apply_action(const EngineNoteAction& action, const EngineBlockContext& block,
                                EnvelopeActionKind& envelope_action, float transition_seconds = -1);
    EngineOpStatus apply_admitted_action(const EngineNoteAction& action, const EngineBlockContext& block,
                                         EnvelopeActionKind& envelope_action, float transition_seconds = -1);
    void set_modulation_pitch(float semitones, const EngineBlockContext& block);
    void stage_modulation_pitch(float semitones);
    void retarget_modulation_pitch(const EngineBlockContext& block);
    /* Consume exactly this span before its oscillator recurrence. A moving
     * trajectory emits its first step for the action's first output sample. */
    bool prepare_span(PhaseIncrementSpan& increments, uint16_t frames,
                      const EngineBlockContext& block);

    uint32_t block_peak_increment() const;

    const ResolvedPitch& resolved_pitch() const { return pitch_; }
    uint32_t increment() const { return current_; }
    uint32_t target_increment() const { return target_; }
    uint32_t remaining_frames() const { return remaining_; }
    uint32_t portamento_frames() const { return controls_.portamento_frames; }
    bool gate() const { return gate_; }

private:
    struct Controls {
        uint64_t generation;
        const PreparedSoundControls* sound_owner;
        float register_multiplier;
        float bend_multiplier;
        float bend_semitones;
        float modulation_semitones;
        uint32_t portamento_frames;
        bool legato;
        PortamentoMode portamento_mode;
        uint8_t bend_range;
        EngineId owner;
    };
    static uint32_t phase_increment(const ResolvedPitch& pitch, const Controls& controls);
    void retarget(uint32_t target, uint32_t frames, bool semantic);
    bool valid_boundary(const EngineBlockContext& block) const;
    bool boundary_release(const EngineNoteAction& action, const EngineBlockContext& block) const;

    Controls controls_;
    ResolvedPitch pitch_;
    uint32_t current_;
    uint32_t target_;
    uint32_t quotient_;
    uint32_t remainder_;
    uint32_t error_;
    uint32_t denominator_;
    uint32_t remaining_;
    uint16_t nominal_frames_;
    uint16_t frame_position_;
    bool gate_;
    bool has_pitch_;
    bool semantic_motion_;
};
static_assert(sizeof(ArticulatedPitch) == articulated_pitch_state_bytes, "bounded articulated pitch state");
static_assert(std::is_trivially_copyable<ArticulatedPitch>::value, "explicit articulated pitch lifetime");
}
#endif
