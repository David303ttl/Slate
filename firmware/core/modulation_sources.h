/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MODULATION_SOURCES_H
#define SLATE_MODULATION_SOURCES_H

#include <cstdint>
#include <limits>
#include "envelope.h"
#include "modulation_clock.h"
#include "modulation_controllers.h"
#include "parameters.h"

namespace slate {
constexpr uint8_t modulation_lfo_count =
    SLATE_MODULATION_SOURCE_MOD_ENV_1 - SLATE_MODULATION_SOURCE_LFO_1;
constexpr uint8_t modulation_envelope_count =
    SLATE_MODULATION_SOURCE_AMP_ENV - SLATE_MODULATION_SOURCE_MOD_ENV_1;
constexpr uint8_t modulation_sequence_step_count = SLATE_MODULATION_SEQUENCE_STEP_COUNT;
constexpr uint32_t modulation_source_mask_width = std::numeric_limits<uint32_t>::digits;
static_assert(SLATE_MODULATION_SOURCE_COUNT > 0u &&
              SLATE_MODULATION_SOURCE_COUNT <= modulation_source_mask_width);
constexpr uint32_t all_modulation_sources_mask =
    std::numeric_limits<uint32_t>::max() >>
    (modulation_source_mask_width - SLATE_MODULATION_SOURCE_COUNT);

enum class ModulationLfoShape : uint8_t {
    sine = SLATE_PARAMETER_MOD_LFO_1_SHAPE_SINE,
    triangle = SLATE_PARAMETER_MOD_LFO_1_SHAPE_TRIANGLE,
    rising_ramp = SLATE_PARAMETER_MOD_LFO_1_SHAPE_RISING_RAMP,
    falling_ramp = SLATE_PARAMETER_MOD_LFO_1_SHAPE_FALLING_RAMP,
    square = SLATE_PARAMETER_MOD_LFO_1_SHAPE_SQUARE,
    sample_and_hold = SLATE_PARAMETER_MOD_LFO_1_SHAPE_SAMPLE_AND_HOLD,
    smooth_random = SLATE_PARAMETER_MOD_LFO_1_SHAPE_SMOOTH_RANDOM,
    curved_rise = SLATE_PARAMETER_MOD_LFO_1_SHAPE_CURVED_RISE,
    curved_fall = SLATE_PARAMETER_MOD_LFO_1_SHAPE_CURVED_FALL
};

enum class ModulationLfoTimebase : uint8_t {
    hertz = SLATE_PARAMETER_MOD_LFO_1_TIMEBASE_HZ,
    sync = SLATE_PARAMETER_MOD_LFO_1_TIMEBASE_SYNC
};

enum class ModulationLfoRunMode : uint8_t {
    free_running = SLATE_PARAMETER_MOD_LFO_1_RUN_MODE_FREE,
    retrigger = SLATE_PARAMETER_MOD_LFO_1_RUN_MODE_RETRIGGER,
    one_shot = SLATE_PARAMETER_MOD_LFO_1_RUN_MODE_ONE_SHOT
};

enum class ModulationSequencePlayback : uint8_t {
    loop = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_LOOP,
    retrigger = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_RETRIGGER,
    one_shot = SLATE_PARAMETER_MOD_SEQUENCE_PLAYBACK_ONE_SHOT
};

enum class ModulationSequenceTransition : uint8_t {
    hold = SLATE_PARAMETER_MOD_SEQUENCE_TRANSITION_HOLD,
    glide = SLATE_PARAMETER_MOD_SEQUENCE_TRANSITION_GLIDE
};

struct ModulationLfoControls {
    ModulationLfoShape shape;
    ModulationLfoTimebase timebase;
    ModulationLfoRunMode run_mode;
    float rate_hz;
    uint32_t division_ticks;
    float amount;
    float cached_rate_hz;
    uint64_t cached_increment_q64;
};

struct ModulationSequenceControls {
    uint8_t length;
    uint32_t step_ticks;
    float step_values[modulation_sequence_step_count];
    ModulationSequencePlayback playback;
    ModulationSequenceTransition transition;
    float amount;
};

struct ModulationSourceControls {
    ModulationLfoControls lfos[modulation_lfo_count];
    EnvelopeControls envelopes[modulation_envelope_count];
    ModulationSequenceControls sequence;
    uint32_t active_source_mask{all_modulation_sources_mask};
};

constexpr float modulation_amount_unmodulated = -1.0f;

struct ModulationLfoState {
    uint64_t phase_accumulator;
    uint64_t modulated_increment_q64;
    float modulated_rate_hz;
    float modulated_amount{modulation_amount_unmodulated};
    float held_random;
    float next_random;
    uint32_t random_state;
    ModulationLfoRunMode run_mode;
    bool started;
    bool finished;
};

struct ModulationSequenceState {
    GridPosition elapsed;
    ModulationSequencePlayback playback;
    bool playback_initialized;
    bool started;
};

struct ModulationSourceState {
    ModulationLfoState lfos[modulation_lfo_count];
    EnvelopeState envelopes[modulation_envelope_count];
    ModulationSequenceState sequence;
    uint32_t note_random_state;
    float note_random;
    float modulated_sequence_amount{modulation_amount_unmodulated};
    uint8_t source_target_mask;
    uint32_t applied_source_mask{all_modulation_sources_mask};
};

constexpr uint16_t modulation_source_target_parameters[] = {
    SLATE_PARAMETER_MOD_LFO_1_RATE, SLATE_PARAMETER_MOD_LFO_2_RATE, SLATE_PARAMETER_MOD_LFO_3_RATE,
    SLATE_PARAMETER_MOD_LFO_1_AMOUNT, SLATE_PARAMETER_MOD_LFO_2_AMOUNT, SLATE_PARAMETER_MOD_LFO_3_AMOUNT,
    SLATE_PARAMETER_MOD_SEQUENCE_AMOUNT};
constexpr uint8_t modulation_source_target_count =
    sizeof(modulation_source_target_parameters) / sizeof(modulation_source_target_parameters[0]);
constexpr uint8_t modulation_source_target_first_amount = modulation_lfo_count;
static_assert(modulation_source_target_count == modulation_source_target_first_amount + modulation_lfo_count + 1);

struct ModulationSourceInputs {
    float amp_envelope;
    float filter_envelope;
    float velocity;
    float key_tracking;
    float pitch_bend;
    ModulationControllers controllers;
};

struct PreparedControls;

struct ParameterDelta {
    static constexpr uint8_t capacity = 3;
    uint8_t count{};
    uint16_t parameters[capacity]{};
    bool contains(uint32_t parameter) const {
        for (uint8_t index = 0; index < count; ++index)
            if (parameters[index] == parameter) return true;
        return false;
    }
};

bool modulation_source_input(uint32_t parameter);
bool prepare_modulation_source_controls(const PreparedControls& input,
                                        const PreparedEnvelopeControls& envelopes,
                                        ModulationSourceControls& output,
                                        const ModulationSourceControls* cached_sources = nullptr,
                                        const ParameterDelta* delta = nullptr);
/* Bit n of present selects values[n] for modulation_source_target_parameters[n]; clear bits restore the authored
 * control. A modulated LFO rate applies in the Hz timebase. */
void set_modulation_source_targets(ModulationSourceState& state, uint8_t present,
                                   const float values[modulation_source_target_count]);
void initialize_modulation_sources(ModulationSourceState& state, uint32_t seed);
/* Restarts the time base of each source that entered the active mask since the previous pass: LFO phase zero with
 * new held random values, a MOD ADSR stage from its current value, a sequence from step 1. Triggers and releases
 * reach every source; the restart happens at the activation block, not at the edit. */
void restart_entering_modulation_sources(ModulationSourceState& state, const ModulationSourceControls& controls);
void apply_modulation_action(ModulationSourceState& state, const ModulationSourceControls& controls,
                             EnvelopeActionKind action, const ModulationClockPoint& clock);
void advance_modulation_sources(ModulationSourceState& state,
                                const ModulationSourceControls& controls,
                                const ModulationClockPoint& clock, uint16_t frames,
                                uint32_t source_mask = all_modulation_sources_mask);
void modulation_source_values(ModulationSourceState& state,
                              const ModulationSourceControls& controls,
                              const ModulationClockPoint& clock,
                              const ModulationSourceInputs& inputs,
                              float values[SLATE_MODULATION_SOURCE_COUNT],
                              uint32_t source_mask = all_modulation_sources_mask);
}
#endif
