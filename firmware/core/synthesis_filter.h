/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SYNTHESIS_FILTER_H
#define SLATE_SYNTHESIS_FILTER_H
#include "engine_controls.h"
#include "state_variable_filter.h"
#include "character_filter.h"
#include "drive_saturator.h"
#include "filter_frequency.h"

namespace slate {
/* Asymmetric Drive types add even-order DC; a one-pole high-pass after Drive removes it below the audio band. */
constexpr float drive_dc_block_hz = 10.0f;
constexpr float drive_dc_block_pole = 1.0f - 2.0f * filter_pi * drive_dc_block_hz / audio_native_rate_hz;

/* The blocker stops once the component it removes falls below this; stopping earlier would step. */
constexpr float drive_dc_block_release = 1.0e-5f;

struct DriveDcBlocker {
    float input = 0;
    float output = 0;
    bool active() const { return __builtin_fabsf(input - output) >= drive_dc_block_release; }
    void render(float* samples, uint16_t frames) {
        float previous_input = input, previous_output = output;
        for (uint16_t frame = 0; frame < frames; ++frame) {
            const float sample = samples[frame];
            previous_output = sample - previous_input + drive_dc_block_pole * previous_output;
            previous_input = sample;
            samples[frame] = previous_output;
        }
        input = previous_input;
        output = previous_output;
    }
};

struct SynthesisFilterRequest {
    float cutoff;
    float resonance;
    CharacterFilterType type = CharacterFilterType::clean12;
    bool bass_compensation = false;
};
struct SynthesisFilterControls {
    SynthesisFilterRequest authored;
    float track;
    float envelope_amount;
    float drive_amount = -1;
    DriveType drive_type = DriveType::soft;
    DriveSaturator drive;
};
constexpr float synthesis_filter_minimum_damping = 0.125f;
/* Common quadratic storage P has diagonal 1 and off-diagonal 1/16.
 * Its dissipation is at least 7/64 times identity over the damping range.
 * The bound includes arbitrary retained-coefficient changes and Utility's
 * guarded output; the factor two covers binary32 recurrence error. */
constexpr float synthesis_storage_coupling = 1.0f / 16;
constexpr float synthesis_storage_maximum = 1 + synthesis_storage_coupling;
constexpr float synthesis_storage_minimum = 1 - synthesis_storage_coupling;
constexpr float synthesis_dissipation_minimum = 7.0f / 64;
constexpr float synthesis_cayley_input_bound_factor = 8.0f;
constexpr float synthesis_filter_state_limit = filter_roundoff_margin * synthesis_cayley_input_bound_factor *
    synthesis_storage_maximum / (synthesis_dissipation_minimum * synthesis_storage_minimum) *
    utility_lowpass_state_limit * (filter_bilinear_g(filter_qualified_ceiling_hz) + 1);
class SynthesisFilterPrepared {
public:
    bool prepare(const SynthesisFilterRequest&);
    bool prepare_resolved(const SynthesisFilterRequest&, float cutoff_hz);
    bool prepare_controls(const PreparedControls&, SynthesisFilterControls&);
    bool matches(const SynthesisFilterRequest& request) const {
        return ready_ && cutoff_ == request.cutoff && resonance_ == request.resonance &&
            type_ == request.type && bass_compensation_ == request.bass_compensation;
    }
    bool ready() const { return ready_; }
    const FilterCoefficients& coefficients() const { return coefficients_; }
    CharacterFilterType type() const { return type_; }
    const LadderCoefficients& ladder() const { return ladder_; }
    const Ms20Coefficients& ms20() const { return ms20_; }
    const DiodeCoefficients& diode() const { return diode_; }
    float cutoff_hz() const { return cutoff_hz_; }
private:
    bool prepare_cutoff_hz(const SynthesisFilterRequest&, float cutoff_hz);
    FilterCoefficients coefficients_{};
    LadderCoefficients ladder_{};
    Ms20Coefficients ms20_{};
    DiodeCoefficients diode_{};
    float cutoff_ = 0;
    float resonance_ = 0;
    float cutoff_hz_ = 0;
    CharacterFilterType type_ = CharacterFilterType::clean12;
    bool bass_compensation_ = false;
    bool ready_ = false;
};

class SynthesisFilter {
public:
    bool initialize(const SynthesisFilterPrepared&);
    bool begin_block(const SynthesisFilterPrepared&, uint16_t ramp_frames = 0);
    bool begin_block(const SynthesisFilterControls&, const SynthesisFilterPrepared& neutral,
                     SynthesisFilterPrepared& resolved, float key_norm, float filter_envelope,
                     float cutoff_modulation, uint16_t ramp_frames = 0);
    bool render(const float* input, float* output, uint16_t frames);
    bool quiet(float limit) const {
        if (fade_remaining_) return false;
        switch (type_) {
        case CharacterFilterType::clean12: return history_.within_bounds(limit);
        case CharacterFilterType::ladder24: return ladder_history_.within_bounds(limit);
        case CharacterFilterType::ms20: return ms20_history_.within_bounds(limit);
        case CharacterFilterType::diode18: return diode_history_.within_bounds(limit);
        }
        return false;
    }
    uint32_t faults() const { return faults_; }
private:
    friend struct SynthesisFilterTestAccess;
    template<bool ramping> void render_span(const float*, float*, uint16_t);
    void render_type(CharacterFilterType, const float*, float*, uint16_t);
    void render_character(CharacterFilterType, const float*, float*, uint16_t);
    void clear_history(CharacterFilterType);
    void set_drive(const DriveSaturator&);
    FilterHistory history_{};
    LadderHistory ladder_history_{};
    Ms20History ms20_history_{};
    DiodeHistory diode_history_{};
    LadderCoefficients ladder_{};
    Ms20Coefficients ms20_{};
    DiodeCoefficients diode_{};
    CharacterFilterType type_ = CharacterFilterType::clean12;
    CharacterFilterType fading_type_ = CharacterFilterType::clean12;
    uint16_t fade_remaining_ = 0;
    FilterCoefficients target_{};
    FilterCoefficients slope_{};
    uint16_t remaining_ = 0;
    uint32_t faults_ = 0;
    DriveSaturator drive_{};
    DriveSaturator drive_start_{};
    DriveSaturator drive_target_{};
    uint16_t drive_ramp_remaining_ = 0;
    DriveDcBlocker drive_dc_blocker_{};
    bool drive_ready_ = false;
    bool ready_ = false;
    bool bounded_input_ = false;
};
}
#endif
