/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SUB_PITCH_TEST_SUPPORT_H
#define SLATE_SUB_PITCH_TEST_SUPPORT_H
#include "articulated_pitch.h"
#include "control_test_support.h"
#include "modulation_program.h"
#include "shared_pitch.h"
#include <cassert>
#include <cmath>
namespace sub_pitch_test {
using namespace slate;
constexpr uint16_t block_frames = SLATE_AUDIO_BLOCK_FRAMES;
// Independent numerical fixtures for the target cadence and pitch law.
constexpr double expected_core_clock_hz = 168000000.0;
constexpr double expected_frame_cycles = 3997.0;
constexpr double expected_rate = expected_core_clock_hz / expected_frame_cycles;
constexpr double expected_reference_hz = 440.0;
constexpr int expected_reference_key = 69;
constexpr double expected_keys_per_octave = 12.0;
constexpr double expected_octave_ratio = 2.0;
constexpr double expected_phase_period = 4294967296.0;
constexpr double expected_frequency_fraction_limit = 0.20;
constexpr uint32_t expected_phase_increment_limit = 858993459;
constexpr float maximum_portamento_seconds = 5.0f;
constexpr uint32_t maximum_portamento_frames = 210158;
constexpr double duration_rounding_margin_frames = 0.25;

struct ControlsFixture {
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
    ModulationProgram modulation{EngineId::subtractive,
        generated_parameter_layout_for_engine(EngineId::subtractive), 0};
    uint64_t generation = 1;
    mutable PreparedSoundControls prepared{};

    ControlsFixture() {
        const auto* layout = modulation.layout;
        for (uint16_t i = 0; i < layout->count; ++i) {
            const auto id = static_cast<uint32_t>(layout->parameters[i] - slate_parameters);
            assert(slate_parameter_default(id, SLATE_CONTEXT_SUB_NEUTRAL, &values[i]));
        }
    }
    PreparedControls view(float bend = normalized_pitch_bend_center) const {
        PreparedControls result{generation, values, SLATE_ENGINE_PARAMETER_SUB_COUNT, &modulation, bend};
        if (prepare_sound_controls(result, &prepared, prepare_sub_controls, prepared)) result.sound = &prepared;
        return result;
    }
    void time_frames(uint32_t frames) {
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_PORTAMENTO_TIME].continuous =
            frames == 0 ? 0 : static_cast<float>((frames - duration_rounding_margin_frames) / expected_rate);
    }
    void ordinary(uint8_t mode,
        uint8_t transition = SLATE_PARAMETER_ENGINE_SUB_ARTICULATION_TRANSITION_RETRIGGER) {
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_PORTAMENTO_MODE].discrete = mode;
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_ARTICULATION_TRANSITION].discrete = transition;
    }
    void reg(int32_t value) {
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_REGISTER].discrete = value;
    }
    void range(int32_t value) {
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_PITCH_BEND_RANGE].discrete = value;
    }
};

inline EngineNoteAction note(uint8_t key, bool acid = false, uint8_t flags = 0) {
    return {1, acid ? EngineActionKind::step : EngineActionKind::note_on,
        acid ? StepKind::note : StepKind::none, SharedPitchService::from_key(key), 100, flags, 0};
}
inline EngineNoteAction release(bool rest = false) {
    return {1, rest ? EngineActionKind::step : EngineActionKind::note_off,
        rest ? StepKind::rest : StepKind::none, {}, 0, 0, 0};
}
inline EngineNoteAction tie() {
    return {1, EngineActionKind::step, StepKind::tie, {}, 0, gate_continuous, 0};
}

inline uint32_t expected_increment(uint8_t key, int reg, float bend, int range) {
    // The supplied common reference is binary32; the octave law is independent.
    const float reference = static_cast<float>(expected_reference_hz * std::pow(expected_octave_ratio,
        (static_cast<int>(key) - expected_reference_key) / expected_keys_per_octave));
    const double frequency = reference * std::pow(expected_octave_ratio, reg - 1.0) *
        std::pow(expected_octave_ratio, bend * range / expected_keys_per_octave);
    const double fraction = std::fmin(expected_frequency_fraction_limit, frequency / expected_rate);
    return static_cast<uint32_t>(std::floor(fraction * expected_phase_period));
}
inline uint32_t expected_line(uint32_t from, uint32_t to, uint32_t sample, uint32_t duration) {
    assert(duration != 0 && sample <= duration);
    const uint64_t distance = to >= from ? to - from : from - to;
    const auto travelled = static_cast<uint32_t>((distance * sample) / duration);
    return to >= from ? from + travelled : from - travelled;
}

}
#endif
