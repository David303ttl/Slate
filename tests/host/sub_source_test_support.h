/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SUB_SOURCE_TEST_SUPPORT_H
#define SLATE_SUB_SOURCE_TEST_SUPPORT_H
#include "sub_source.h"
#include "sub_pitch_test_support.h"
#include "float32_test_support.h"
#include "builtin_saw_row_reference.h"
#include <cstdio>
#include <cstring>
#include <limits>

namespace sub_source_test {
using namespace slate;
using namespace sub_pitch_test;
using namespace float32_test;
struct SubSourceLanes { float saw; float pulse; float sub; float noise; };
constexpr double source_absolute_tolerance = builtin_saw_row_reference::tolerance;
constexpr double source_relative_tolerance = 0x1p-16;
constexpr uint16_t expected_ramp_frames = 32;
constexpr float expected_pwm_minimum_duty = 0.05f;
constexpr float expected_pwm_duty_span = 0.90f;
constexpr uint32_t expected_binding_seed = 0x6D2B79F5;
constexpr uint32_t expected_slot_seed_multiplier = 0x9E3779B9;
constexpr float expected_mix_divisor = 4;
constexpr uint64_t expected_left_shift_first_factor = 8192;
constexpr uint64_t expected_right_shift_divisor = 131072;
constexpr uint64_t expected_left_shift_last_factor = 32;
constexpr uint8_t expected_phase_bits = 32;
constexpr uint8_t expected_one_octave_bits = 1;
constexpr uint8_t expected_two_octave_bits = 2;
constexpr int32_t expected_square_1oct = 0;
constexpr int32_t expected_narrow_2oct = 2;

inline void close(float actual, float expected, int line = __builtin_LINE()) {
    const double error = std::fabs(static_cast<double>(actual) - expected);
    const double tolerance = source_absolute_tolerance + source_relative_tolerance * std::fabs(static_cast<double>(expected));
    if (!(std::isfinite(actual) && std::isfinite(expected) && error <= tolerance)) {
        std::fprintf(stderr, "source comparison at line %d: %.9g != %.9g (error %.9g, bound %.9g)\n",
            line, actual, expected, error, tolerance);
        assert(false);
    }
}
template<class T> inline bool unchanged(const T& a, const T& b) { return std::memcmp(&a, &b, sizeof(T)) == 0; }

struct Fixture : ControlsFixture {
    void gains(float saw, float pulse, float sub, float noise) {
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL].continuous = saw;
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_LEVEL].continuous = pulse;
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SUB_LEVEL].continuous = sub;
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_NOISE_LEVEL].continuous = noise;
    }
    void width(float value) { values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_WIDTH].continuous = value; }
    void shape(int32_t value) { values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SUB_SHAPE].discrete = value; }
    void direct(bool on) {
        values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SUB_DIRECT].discrete = on ?
            SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_DIRECT_ON : SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_DIRECT_OFF;
    }
};

inline uint32_t next_noise(uint32_t value) {
    // Independent unsigned-word fixture, with explicit modulo after each shift.
    uint64_t word = value;
    word ^= (word * expected_left_shift_first_factor) & UINT32_MAX;
    word ^= word / expected_right_shift_divisor;
    word ^= (word * expected_left_shift_last_factor) & UINT32_MAX;
    return static_cast<uint32_t>(word);
}
inline float expected_noise(uint32_t post_update) {
    const int64_t centered = static_cast<int64_t>(post_update) - INT64_C(0x80000000);
    return static_cast<float>(static_cast<double>(centered) / (expected_phase_period * 0.5));
}
inline uint32_t expected_duty_phase(float duty) {
    return static_cast<uint32_t>(static_cast<double>(duty) * expected_phase_period);
}
inline float expected_ramp(float previous, float target, uint16_t frame) {
    return frame + 1 == expected_ramp_frames ? target : add(previous,
        multiply(subtract(target, previous), divide(frame + 1.0f, expected_ramp_frames)));
}
inline float expected_duty(float width) { return add(expected_pwm_minimum_duty, multiply(expected_pwm_duty_span, width)); }
inline uint32_t expected_duty_phase(float width, float target_width, uint16_t frame) {
    const int64_t previous = expected_duty_phase(expected_duty(width));
    const int64_t target = expected_duty_phase(expected_duty(target_width));
    const int64_t step = (target - previous) / expected_ramp_frames;
    return static_cast<uint32_t>(target - step * (expected_ramp_frames - frame - 1));
}

/* A zero row hint selects the richest built-in saw row. */
inline double expected_row_saw(uint32_t phase_word) { return builtin_saw_row_reference::saw(phase_word); }
/* Square subs read the main row at the divided phase: 1 octave, 2 octaves, or 2 octaves at 25 % duty. */
inline float expected_sub(int32_t shape, uint8_t divider, uint32_t phase_word) {
    const uint8_t bits = shape == expected_square_1oct ? expected_one_octave_bits : expected_two_octave_bits;
    const uint32_t divided = (static_cast<uint32_t>(divider & ((1u << bits) - 1)) << (expected_phase_bits - bits)) |
        (phase_word >> bits);
    using namespace builtin_saw_row_reference;
    return static_cast<float>(bounded(pulse(divided,
        shape == expected_narrow_2oct ? quarter_cycle_word : half_cycle_word)));
}
inline SubSourceLanes reference(uint32_t phase_word, uint8_t divider, uint32_t noise,
    uint32_t duty_phase, int32_t shape) {
    const auto saw = static_cast<float>(expected_row_saw(phase_word));
    const auto pulse = static_cast<float>(-builtin_saw_row_reference::pulse(phase_word, duty_phase));
    return {saw, pulse, expected_sub(shape, divider, phase_word), expected_noise(next_noise(noise))};
}
inline SubSourceLanes reference(uint32_t phase_word, uint8_t divider, uint32_t noise,
    float duty, int32_t shape) {
    return reference(phase_word, divider, noise, expected_duty_phase(duty), shape);
}
inline float reference_mix(SubSourceLanes lanes, SubSourceGains gains) {
    return divide(add(add(add(multiply(gains.saw, lanes.saw), multiply(gains.pulse, lanes.pulse)),
                          multiply(gains.sub, lanes.sub)), multiply(gains.noise, lanes.noise)), expected_mix_divisor);
}

/* Zero magnitude without a decision keeps the richest row that the row reference reads. */
constexpr RowHint richest_row{0, false};

inline void prepare(SubSourceControls& controls, const Fixture& fixture) {
    assert(controls.prepare_block(fixture.view(), block_frames));
}
inline void render(SubSource& source, const SubSourceControls& controls, const uint32_t* increments,
                   float* output, uint16_t frames = block_frames, uint16_t offset = 0) {
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const auto pitch = PhaseIncrementSpan::constant(increments[frame]);
        SubSourceSpan scratch{};
        assert(controls.prepare_span(pitch, 1, {block_frames, static_cast<uint16_t>(offset + frame)}, scratch));
        assert(source.render(scratch, pitch, richest_row, output + frame));
    }
}
/* One frame per call, as render(); the Direct lane sample of each frame is stored in `direct`. */
inline void render_routed(SubSource& source, const SubSourceControls& controls, const uint32_t* increments,
                          float* output, float* direct, uint16_t frames = block_frames, uint16_t offset = 0) {
    for (uint16_t frame = 0; frame < frames; ++frame) {
        const auto pitch = PhaseIncrementSpan::constant(increments[frame]);
        SubSourceSpan scratch{};
        DirectLane lane{};
        assert(controls.prepare_span(pitch, 1, {block_frames, static_cast<uint16_t>(offset + frame)}, scratch));
        assert(source.render(scratch, pitch, richest_row, output + frame, &lane));
        direct[frame] = lane.active ? lane.samples[0] : 0;
    }
}
inline void position(SubSource& source, const SubSourceControls& controls, uint64_t units) {
    uint32_t increments[block_frames]{};
    uint16_t count = 0;
    while (units != 0) {
        const auto step = static_cast<uint32_t>(units > expected_phase_increment_limit ? expected_phase_increment_limit : units);
        increments[count++] = step;
        units -= step;
    }
    if (count != 0) {
        float discarded[block_frames];
        render(source, controls, increments, discarded, count);
    }
}
}
#endif
