/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "sub_source_test_support.h"
#include "instrument_limits.h"

namespace {
using namespace sub_source_test;

SLATE_TEST(seed_and_noise_gain_output) {
    Fixture fixture;
    SubSourceControls controls{};
    prepare(controls, fixture);
    SubSource source{};
    assert(source.initialize({1, 1, 0}, controls));
    assert(source.phase_word() == 0 && source.divider() == 0 && source.noise_word() == 0x6D2B79F5);
    uint32_t increments[block_frames]{};
    float output[block_frames];
    fixture.gains(0, 0, 0, 1);
    ++fixture.generation;
    controls.reset();
    prepare(controls, fixture);
    render(source, controls, increments, output, 1);
    assert(source.noise_word() == 0x40AEC71F);
    const float first_noise = expected_noise(0x40AEC71F);
    close(output[0], first_noise / 4);
    position(source, controls, (UINT64_C(1) << 32) + 0x80000000);
    for (uint8_t slot = 0; slot < voice_allocation_timbre_count; ++slot) for (const uint64_t incarnation :
        {UINT64_C(1), UINT64_C(0x100000001), UINT64_C(0xFFFFFFFFFFFFFFFF)}) {
        assert(source.initialize({incarnation, 37, slot}, controls));
        assert(source.phase_word() == 0 && source.divider() == 0);
        const uint32_t seed = 0x6D2B79F5u ^ static_cast<uint32_t>(incarnation) ^ (slot * 0x9E3779B9u) ^ 37u;
        assert(source.noise_word() == (seed == 0 ? 1 : seed));
    }
    assert(source.initialize({1, 0x6D2B79F4, 0}, controls));
    assert(source.noise_word() == 1);
    render(source, controls, increments, output, 1);
    assert(source.noise_word() == 0x42021);
}

SLATE_TEST(phase_divider_and_lane_vectors) {
    for (int32_t shape = 0; shape < 3; ++shape) for (uint8_t divider = 0; divider < 4; ++divider)
    for (const uint32_t phase : {0u, 1u, 2u, 0x0FFFFFFFu, 0x10000000u, 0x10000001u, 0x19999999u,
        0x40000000u, 0x80000000u, 0xE6666666u, 0xEFFFFFFFu, 0xF0000000u, 0xF0000001u, 0xFFFFFFFEu, UINT32_MAX})
    for (const uint32_t increment : {0u, 1u, 2u, 0x10000000u, 858993459u})
    for (const float width : {0.0f, 0.5f, 1.0f}) {
        for (uint8_t lane = 0; lane < 4; ++lane) {
            Fixture fixture;
            fixture.shape(shape);
            fixture.width(width);
            fixture.gains(lane == 0, lane == 1, lane == 2, lane == 3);
            SubSourceControls controls{};
            prepare(controls, fixture);
            SubSource source{};
            assert(source.initialize({1, 1, 0}, controls));
            position(source, controls, (uint64_t(divider) << 32) + phase);
            assert(source.phase_word() == phase && source.divider() == divider);
            const uint32_t noise = source.noise_word();
            uint32_t increments[block_frames] = {increment};
            float actual[block_frames];
            render(source, controls, increments, actual, 1);
            const auto lanes = reference(phase, divider, noise, expected_duty(width), shape);
            const float expected[] = {lanes.saw, lanes.pulse, lanes.sub, lanes.noise};
            close(actual[0], expected[lane] / 4);
            const uint64_t next = uint64_t(phase) + increment;
            assert(source.phase_word() == static_cast<uint32_t>(next));
            assert(source.divider() == (divider + (next >> 32)) % 4);
            assert(source.noise_word() == (lane == 3 ? next_noise(noise) : noise));
            const float bound[] = {1, 1, 1, 1};
            assert(std::fabs(actual[0] * 4) <= bound[lane]);
        }
    }
    // Current phase is emitted before the incoming increment changes it.
    Fixture fixture;
    SubSourceControls controls{};
    prepare(controls, fixture);
    SubSource source{};
    assert(source.initialize({1, 1, 0}, controls));
    position(source, controls, UINT64_C(0x40000000));
    uint32_t increments[block_frames] = {0x10000000, 0};
    float output[block_frames];
    render(source, controls, increments, output, 2);
    close(output[0], static_cast<float>(expected_row_saw(UINT32_C(0x40000000)) / expected_mix_divisor));
    close(output[1], static_cast<float>(expected_row_saw(UINT32_C(0x40000000) + increments[0]) /
                                        expected_mix_divisor));
}

SLATE_TEST(saw_pulse_phase_and_level_balance) {
    Fixture fixture;
    fixture.gains(1, 1, 0, 0);
    fixture.width(0.5f);
    SubSourceControls controls{};
    prepare(controls, fixture);
    for (const uint32_t phase : {0u, 0x40000000u, 0x7FFFFFFFu, 0x80000000u,
        0xC0000000u, UINT32_MAX}) {
        SubSource source{};
        assert(source.initialize({1, 1, 0}, controls));
        position(source, controls, phase);
        const auto pitch = PhaseIncrementSpan::constant(0);
        SubSourceSpan span{};
        assert(controls.prepare_span(pitch, 1, {block_frames, 0}, span));
        float output{};
        assert(source.render(span, pitch, richest_row, &output));
        const auto lanes = reference(phase, 0, 0, expected_duty(0.5f), 0);
        close(output, reference_mix({lanes.saw, lanes.pulse, 0, 0}, {1, 1, 0, 0}));
        assert(std::fabs(output) <= 0.5f);
    }

    fixture.gains(0, 1, 0, 0);
    for (const float width : {0.0f, 1.0f}) {
        fixture.width(width);
        ++fixture.generation;
        prepare(controls, fixture);
        prepare(controls, fixture);
        const auto pitch = PhaseIncrementSpan::constant(0);
        SubSourceSpan span{};
        assert(controls.prepare_span(pitch, 1, {block_frames, 0}, span));
        const uint32_t threshold = span.duty_phase_at(0);
        for (const uint32_t phase : {threshold - 1, threshold, threshold + 1}) {
            SubSource source{};
            assert(source.initialize({1, 1, 0}, controls));
            position(source, controls, phase);
            float output{};
            assert(source.render(span, pitch, richest_row, &output));
            close(output, reference(phase, 0, 0, threshold, 0).pulse / expected_mix_divisor);
        }
    }
}

SLATE_TEST(controls_and_pwm_crossings) {
    Fixture fixture;
    fixture.gains(0, 1, 0, 0);
    fixture.width(0);
    SubSourceControls controls{};
    prepare(controls, fixture);
    const auto zero_pitch = PhaseIncrementSpan::constant(0);
    SubSourceSpan span{};
    assert(controls.prepare_span(zero_pitch, block_frames, {block_frames, 0}, span));
    for (uint16_t i = 0; i < block_frames; ++i) {
        assert(span.frame(zero_pitch, i).gains.pulse == 1 && span.frame(zero_pitch, i).gains.saw == 0);
        assert(span.duty_phase_at(i) == expected_duty_phase(0.05f));
    }
    SubSource source{};
    assert(source.initialize({1, 1, 0}, controls));
    position(source, controls, UINT64_C(0x80000000));
    for (const bool forward : {true, false}) {
        const float start = forward ? 0.0f : 1.0f;
        const float target = forward ? 1.0f : 0.0f;
        fixture.width(target);
        ++fixture.generation;
        prepare(controls, fixture);
        assert(controls.prepare_span(zero_pitch, block_frames, {block_frames, 0}, span));
        float output[block_frames];
        assert(source.render(span, zero_pitch, richest_row, output));
        for (uint16_t i = 0; i < block_frames; ++i) {
            const uint32_t duty_phase = expected_duty_phase(start, target, i);
            assert(span.duty_phase_at(i) == duty_phase);
            const auto lanes = reference(0x80000000, source.divider(), 1, duty_phase, 0);
            close(output[i], lanes.pulse / 4);
        }
    }
    // A moving duty edge uses the current sample's duty.
    fixture.width(0.625f);
    ++fixture.generation;
    prepare(controls, fixture);
    const auto edge_pitch = PhaseIncrementSpan::constant(75497472); // 0.90 * 0.625 / 32 cycles.
    assert(controls.prepare_span(edge_pitch, block_frames, {block_frames, 0}, span));
    assert(source.initialize({1, 1, 0}, controls));
    const auto edge_phase = span.duty_phase_at(0);
    position(source, controls, edge_phase);
    assert(source.phase_word() == span.duty_phase_at(0));
    float output[block_frames];
    assert(source.render(span, edge_pitch, richest_row, output));
    close(output[0], reference(edge_phase, 0, 0, edge_phase, 0).pulse / expected_mix_divisor);
    // All source ramps adopt their first generation directly and then use the
    // same nominal position even if no member rendered the previous block.
    fixture.gains(0.25f, 0.5f, 0.75f, 1);
    fixture.width(0.5f);
    controls.reset();
    prepare(controls, fixture);
    fixture.gains(1, 0.75f, 0.5f, 0.25f);
    fixture.width(1);
    ++fixture.generation;
    prepare(controls, fixture);
    assert(controls.prepare_span(zero_pitch, block_frames, {block_frames, 0}, span));
    for (uint16_t i = 0; i < block_frames; ++i) {
        assert(span.frame(zero_pitch, i).gains.saw == expected_ramp(0.25f, 1, i));
        assert(span.frame(zero_pitch, i).gains.pulse == expected_ramp(0.5f, 0.75f, i));
        assert(span.frame(zero_pitch, i).gains.sub == expected_ramp(0.75f, 0.5f, i));
        assert(span.frame(zero_pitch, i).gains.noise == expected_ramp(1, 0.25f, i));
    }
    prepare(controls, fixture); // Entire silent nominal block elapsed.
    assert(controls.prepare_span(zero_pitch, block_frames, {block_frames, 0}, span));
    for (uint16_t i = 0; i < block_frames; ++i)
        assert(span.frame(zero_pitch, i).gains.saw == 1 && span.duty_phase_at(i) == expected_duty_phase(0.95f));
}

SLATE_TEST(split_rendering_and_muted_history) {
    for (const bool upward : {false, true}) {
        Fixture fixture;
        fixture.gains(0, 0, 0, 0);
        fixture.width(upward ? 0 : 1);
        SubSourceControls controls{};
        prepare(controls, fixture);
        SubSource whole{}, split{}, muted{};
        assert(whole.initialize({1, 1, 0}, controls));
        split = whole;
        muted = whole;
        const SubSourceControls prior_block = controls;
        fixture.width(upward ? 1 : 0);
        ++fixture.generation;
        prepare(controls, fixture);
        uint32_t increments[block_frames];
        for (uint16_t i = 0; i < block_frames; ++i) increments[i] = upward ? (i + 1) * 26030104 : (32 - i) * 26030104;
        float entire[block_frames], segmented[block_frames], silent[block_frames];
        const SubSourceControls active = controls;
        render(muted, controls, increments, silent);
        for (const float value : silent) assert(value == 0 && !std::signbit(value));
        // Ramp gains from zero using independent timbre ownership.
        fixture.gains(1, 0.75f, 0.5f, 0.25f);
        ++fixture.generation;
        SubSourceControls audible = prior_block;
        prepare(audible, fixture);
        render(whole, audible, increments, entire);
        render(split, audible, increments, segmented, 1, 0);
        render(split, audible, increments + 1, segmented + 1, 14, 1);
        render(split, audible, increments + 15, segmented + 15, 16, 15);
        render(split, audible, increments + 31, segmented + 31, 1, 31);
        assert(unchanged(controls, active));
        assert(unchanged(whole, split));
        assert(whole.phase_word() == muted.phase_word() && whole.divider() == muted.divider());
        assert(whole.noise_word() != muted.noise_word());
        assert(std::memcmp(entire, segmented, sizeof(entire)) == 0);
        // Unmuting resumes the saved noise stream at the current periodic phase.
        prepare(audible, fixture);
        render(whole, audible, increments, entire);
        render(muted, audible, increments, segmented);
        assert(std::memcmp(entire, segmented, sizeof(entire)) != 0);
        assert(whole.phase_word() == muted.phase_word() && whole.divider() == muted.divider());
    }
}

SLATE_TEST(zero_gain_lanes_preserve_history) {
    Fixture fixture;
    fixture.gains(0, 0, 0, 0);
    fixture.width(0.5f);
    SubSourceControls controls{};
    prepare(controls, fixture);
    SubSource source{};
    assert(source.initialize({1, 1, 0}, controls));
    uint32_t expected_phase = source.phase_word();
    uint32_t expected_noise_word = source.noise_word();
    uint8_t expected_divider = source.divider();
    uint32_t increments[block_frames];
    for (uint16_t i = 0; i < block_frames; ++i)
        increments[i] = (i % 3u == 0u) ? 0x30000000u : ((i % 3u == 1u) ? 0x10000000u : 0x20000000u);

    const auto render_checked = [&](int32_t shape) {
        float output[block_frames];
        for (uint16_t i = 0; i < block_frames; ++i) {
            const auto pitch = PhaseIncrementSpan::constant(increments[i]);
            SubSourceSpan span{};
            assert(controls.prepare_span(pitch, 1, {block_frames, i}, span));
            assert(source.render(span, pitch, richest_row, output + i));
            const auto prepared = span.frame(pitch, 0);
            const auto lanes = reference(expected_phase, expected_divider, expected_noise_word,
                span.duty_phase_at(0), shape);
            close(output[i], reference_mix(lanes, prepared.gains));
            const uint32_t previous = expected_phase;
            expected_phase += increments[i];
            if (expected_phase < previous) expected_divider = (expected_divider + 1u) & sub_divider_mask;
            if (prepared.gains.noise != 0) expected_noise_word = next_noise(expected_noise_word);
        }
        assert(source.phase_word() == expected_phase);
        assert(source.noise_word() == expected_noise_word);
        assert(source.divider() == expected_divider);
    };

    render_checked(0);
    render_checked(0);

    // Complete a shape change while its lane is silent; its transition history
    // must be ready when the lane becomes audible again.
    fixture.shape(2);
    ++fixture.generation;
    prepare(controls, fixture);
    render_checked(2);
    assert(!source.transitioning());

    fixture.gains(1, 0, 0, 0);
    ++fixture.generation;
    prepare(controls, fixture);
    render_checked(2);
    fixture.gains(0, 0, 0, 0);
    ++fixture.generation;
    prepare(controls, fixture);
    render_checked(2);
    render_checked(2);

    fixture.gains(0, 0, 1, 0);
    ++fixture.generation;
    prepare(controls, fixture);
    render_checked(2);
    fixture.gains(0, 0, 0, 1);
    ++fixture.generation;
    prepare(controls, fixture);
    render_checked(2);
    fixture.gains(0, 1, 0, 0);
    ++fixture.generation;
    prepare(controls, fixture);
    render_checked(2);
}

SLATE_TEST(pulse_pwm_integer_boundaries) {
    struct Vector { float start; float target; uint32_t increment; };
    for (const Vector vector : {Vector{0, 0.625f, 75497536}, {0, 0.625f, 75497408},
        {0, 0.625f, 75497472}, {0.625f, 0, 0}, {0, 0, 1}, {0, 0, 32},
        {0.5f, 0.5f, 256}, {0.5f, 0.5f, 0x10000000},
        {0, 0, 858993459}, {1, 1, 858993459}, {0, 1, 0x10000000},
        {0.125f, 0.125f, 0}, {0.25f, 0.25f, 0}, {0.5f, 0.5f, 0},
        {0.625f, 0.625f, 0}, {0.875f, 0.875f, 0}, {0, 0, 0}, {1, 1, 0}}) {
        Fixture fixture;
        fixture.gains(0, 1, 0, 0);
        fixture.width(vector.start);
        SubSourceControls controls{};
        prepare(controls, fixture);
        fixture.width(vector.target); ++fixture.generation;
        prepare(controls, fixture);
        const auto pitch = PhaseIncrementSpan::constant(vector.increment);
        SubSourceSpan span{};
        assert(controls.prepare_span(pitch, 1, {block_frames, 0}, span));
        const uint32_t threshold = expected_duty_phase(vector.start, vector.target, 0);
        assert(span.duty_phase_at(0) == threshold);
        for (int32_t offset = -2; offset <= 2; ++offset) {
            SubSource source{};
            assert(source.initialize({1, 1, 0}, controls));
            const uint32_t word = static_cast<uint32_t>(static_cast<int64_t>(threshold) + offset);
            position(source, controls, word);
            assert(controls.prepare_span(pitch, 1, {block_frames, 0}, span));
            float output{};
            assert(source.render(span, pitch, richest_row, &output));
            const auto lanes = reference(word, 0, 1, threshold, 0);
            close(output, lanes.pulse / 4);
            const uint64_t next = uint64_t(word) + vector.increment;
            assert(source.phase_word() == static_cast<uint32_t>(next));
            assert(source.divider() == (next >> 32) % sub_divider_period);
        }
    }
}

SLATE_TEST(independent_pitch_gain_and_split_transition) {
    Fixture fixture;
    fixture.gains(0.125f, 0.25f, 0.5f, 0.75f);
    fixture.width(0.125f);
    fixture.shape(0);
    SubSourceControls controls{};
    prepare(controls, fixture);
    SubSource whole{}, split{};
    assert(whole.initialize({1, 1, 0}, controls));
    split = whole;

    fixture.gains(0.875f, 0.75f, 0.25f, 0.375f);
    fixture.width(0.875f);
    fixture.shape(2);
    ++fixture.generation;
    prepare(controls, fixture);

    uint32_t increments[block_frames];
    for (uint16_t frame = 0; frame < block_frames; ++frame)
        increments[frame] = 0x08000000u + (frame % 4u) * 0x08000000u;
    float complete[block_frames], segmented[block_frames];
    PreparedSubSourceFrame prepared_frames[block_frames];
    uint32_t duty_phases[block_frames];
    for (uint16_t frame = 0; frame < block_frames; ++frame) {
        const auto pitch = PhaseIncrementSpan::constant(increments[frame]);
        SubSourceSpan span{};
        assert(controls.prepare_span(pitch, 1, {block_frames, frame}, span));
        assert(whole.render(span, pitch, richest_row, complete + frame));
        prepared_frames[frame] = span.frame(pitch, 0);
        duty_phases[frame] = span.duty_phase_at(0);
    }

    constexpr uint16_t offsets[] = {0, 1, 7, 19};
    constexpr uint16_t lengths[] = {1, 6, 12, 13};
    for (uint16_t segment = 0; segment < 4; ++segment) {
        const uint16_t offset = offsets[segment];
        const uint16_t frames = lengths[segment];
        render(split, controls, increments + offset, segmented + offset, frames, offset);
    }

    uint32_t phase = 0;
    uint32_t noise = 0x6D2B79F5u;
    uint8_t divider = 0;
    uint8_t transition_frame = 0;
    for (uint16_t frame = 0; frame < block_frames; ++frame) {
        const auto& prepared = prepared_frames[frame];
        assert(prepared.increment == increments[frame]);
        assert(prepared.gains.saw == expected_ramp(0.125f, 0.875f, frame));
        assert(prepared.gains.pulse == expected_ramp(0.25f, 0.75f, frame));
        assert(prepared.gains.sub == expected_ramp(0.5f, 0.25f, frame));
        assert(prepared.gains.noise == expected_ramp(0.75f, 0.375f, frame));
        const uint32_t duty_phase = expected_duty_phase(0.125f, 0.875f, frame);
        assert(duty_phases[frame] == duty_phase);

        const auto lanes = reference(phase, divider, noise, duty_phase, 0);
        float sub = lanes.sub;
        if (transition_frame < sub_shape_transition_frames) {
            ++transition_frame;
            const float target = expected_sub(2, divider, phase);
            sub = transition_frame == sub_shape_transition_frames ? target :
                sub + (target - sub) * (static_cast<float>(transition_frame) / sub_shape_transition_frames);
        }
        const float expected = reference_mix({lanes.saw, lanes.pulse, sub, lanes.noise}, prepared.gains);
        close(complete[frame], expected);

        noise = next_noise(noise);
        const uint32_t previous = phase;
        phase += increments[frame];
        if (phase < previous) divider = static_cast<uint8_t>((divider + 1u) & sub_divider_mask);
    }
    assert(std::memcmp(complete, segmented, sizeof(complete)) == 0);
    assert(unchanged(whole, split));
}

SLATE_TEST(shape_transition_and_coalescing) {
    Fixture fixture;
    fixture.gains(0, 0, 1, 0);
    SubSourceControls controls{};
    prepare(controls, fixture);
    SubSource source{};
    assert(source.initialize({1, 1, 0}, controls));
    position(source, controls, (UINT64_C(1) << 32) + 0x80000000);
    const uint32_t phase = source.phase_word();
    uint32_t noise = source.noise_word();
    fixture.shape(1);
    ++fixture.generation;
    prepare(controls, fixture);
    uint32_t increments[block_frames]{};
    float output[block_frames];
    float held[expected_narrow_2oct + 1];
    for (int32_t shape = 0; shape <= expected_narrow_2oct; ++shape)
        held[shape] = reference(phase, source.divider(), 0, 0.5f, shape).sub;
    const auto faded = [](float from, float to, uint16_t frame) {
        return (from + (to - from) * (static_cast<float>(frame) / sub_shape_transition_frames)) /
            expected_mix_divisor;
    };
    render(source, controls, increments, output, 8);
    for (uint16_t i = 0; i < 8; ++i) close(output[i], faded(held[0], held[1], i + 1));
    // Edits during a fade replace the pending selector, never a queue or history.
    fixture.shape(2); ++fixture.generation; prepare(controls, fixture);
    render(source, controls, increments, output, 8);
    for (uint16_t i = 0; i < 8; ++i) close(output[i], faded(held[0], held[1], i + 9));
    fixture.shape(0); ++fixture.generation; prepare(controls, fixture);
    fixture.shape(2); ++fixture.generation; prepare(controls, fixture);
    render(source, controls, increments, output, 16);
    for (uint16_t i = 0; i < 16; ++i) close(output[i], faded(held[0], held[1], i + 17));
    render(source, controls, increments, output);
    for (uint16_t i = 0; i < 32; ++i) close(output[i], faded(held[1], held[2], i + 1));
    assert(source.phase_word() == phase && source.divider() == 1);
    assert(source.noise_word() == noise);
    // Same-phase old/target seam lanes, split spans and all selector pairs.
    for (int from = 0; from < 3; ++from) for (int to = 0; to < 3; ++to) {
        fixture.shape(from); controls.reset(); prepare(controls, fixture);
        assert(source.initialize({1, 1, 0}, controls));
        SubSource split = source;
        fixture.shape(to); ++fixture.generation; prepare(controls, fixture);
        for (auto& increment : increments) increment = 858993459;
        float expected[block_frames], segmented[block_frames];
        uint32_t word = 0;
        uint8_t divider = 0;
        for (uint16_t i = 0; i < 32; ++i) {
            const auto old = reference(word, divider, 1, 0.5f, from).sub;
            const auto target = reference(word, divider, 1, 0.5f, to).sub;
            expected[i] = expected_ramp(old, target, i) / 4;
            const uint64_t next = uint64_t(word) + increments[i];
            word = static_cast<uint32_t>(next); divider = (divider + (next >> 32)) % 4;
        }
        render(source, controls, increments, output);
        render(split, controls, increments, segmented, 7, 0);
        render(split, controls, increments + 7, segmented + 7, 25, 7);
        assert(unchanged(source, split) && std::memcmp(output, segmented, sizeof(output)) == 0);
        for (uint16_t i = 0; i < 32; ++i) close(output[i], expected[i]);
    }
}

SLATE_TEST(rejected_preparation_and_isolation) {
    Fixture fixture;
    SubSourceControls controls{};
    prepare(controls, fixture);
    const auto active = controls;
    const uint16_t indices[] = {SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SAW_LEVEL,
        SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_LEVEL, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_SUB_LEVEL,
        SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_NOISE_LEVEL, SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_WIDTH};
    for (const auto index : indices) for (const float invalid : {-1.0f, 1.0001f, NAN, INFINITY, -INFINITY}) {
        Fixture bad = fixture;
        bad.values[index].continuous = invalid;
        ++bad.generation;
        assert(!controls.prepare_block(bad.view(), block_frames) && unchanged(controls, active));
    }
    Fixture bad = fixture;
    bad.shape(5); ++bad.generation;
    assert(!controls.prepare_block(bad.view(), block_frames) && unchanged(controls, active));
    for (const uint16_t frames : {uint16_t(0), uint16_t(1), uint16_t(16), uint16_t(33)}) {
        Fixture changed = fixture;
        changed.gains(1, 0.5f, 0.25f, 0.125f);
        changed.width(0.625f); ++changed.generation;
        assert(!controls.prepare_block(changed.view(), frames) && unchanged(controls, active));
        SubSourceControls fresh{};
        const auto empty = fresh;
        assert(!fresh.prepare_block(changed.view(), frames) && unchanged(fresh, empty));
    }
    auto view = fixture.view();
    view.generation = 0; assert(!controls.prepare_block(view, block_frames));
    view = fixture.view(); view.values = nullptr; assert(!controls.prepare_block(view, block_frames));
    view = fixture.view(); --view.value_count; assert(!controls.prepare_block(view, block_frames));
    view = fixture.view(); view.modulation = nullptr; assert(!controls.prepare_block(view, block_frames));
    auto incompatible = fixture.modulation;
    incompatible.route_count = 1;
    view = fixture.view(); view.modulation = &incompatible; assert(!controls.prepare_block(view, block_frames));
    incompatible = fixture.modulation; incompatible.engine_id = EngineId::acid;
    assert(!controls.prepare_block(view, block_frames));
    view = fixture.view(NAN); assert(!controls.prepare_block(view, block_frames));
    assert(unchanged(controls, active));
    SubSource source{}, other{};
    assert(source.initialize({1, 1, 0}, controls));
    assert(other.initialize({1, 1, 1}, controls));
    position(source, controls, (UINT64_C(3) << 32) + 0x80000000);
    const SubSource before = source;
    const SubSource companion = other;
    for (const VoiceInitializationContext invalid : {VoiceInitializationContext{0, 1, 0},
        {1, 0, 0}, {1, 1, 4}}) assert(!source.initialize(invalid, controls) && unchanged(source, before));
    SubSourceControls empty{};
    assert(!source.initialize({1, 1, 0}, empty) && unchanged(source, before));
    const auto zero_pitch = PhaseIncrementSpan::constant(0);
    SubSourceSpan scratch{};
    float output[block_frames];
    for (uint16_t invalid = 0; invalid < 32; ++invalid) {
        const auto invalid_pitch = PhaseIncrementSpan::constant(858993460);
        assert(!controls.prepare_span(invalid_pitch, block_frames, {block_frames, 0}, scratch));
        assert(scratch.frames() == 0 && !source.render(scratch, invalid_pitch, richest_row, output));
        assert(unchanged(source, before) && unchanged(controls, active) && unchanged(other, companion));
    }
    assert(!controls.prepare_span(zero_pitch, 0, {block_frames, 0}, scratch));
    assert(!controls.prepare_span(zero_pitch, 2, {block_frames, 31}, scratch));
    assert(!controls.prepare_span(zero_pitch, 1, {0, 0}, scratch));
    assert(!controls.prepare_span(zero_pitch, 1, {16, 0}, scratch));
    assert(controls.prepare_span(zero_pitch, 1, {block_frames, 0}, scratch));
    assert(!source.render(scratch, zero_pitch, richest_row, nullptr) && unchanged(source, before));
    assert(source.render(scratch, zero_pitch, richest_row, output) && unchanged(other, companion));
    assert(source.noise_word() != other.noise_word());
    // Target FTZ applies before guards, including signed subnormal controls.
    fixture.width(-std::numeric_limits<float>::denorm_min()); ++fixture.generation;
    assert(controls.prepare_block(fixture.view(), block_frames));
    assert(controls.prepare_span(zero_pitch, block_frames, {block_frames, 0}, scratch));
    assert(scratch.duty_phase_at(31) == expected_duty_phase(0.05f));
    const auto retained_controls = controls;
    auto stale = fixture.view();
    --stale.generation;
    assert(!controls.prepare_block(stale, block_frames) && unchanged(controls, retained_controls));
    // Rejection also preserves an in-flight timbre control ramp.
    Fixture ramp_fixture;
    ramp_fixture.gains(0.125f, 0.25f, 0.5f, 0.75f);
    ramp_fixture.width(1);
    ramp_fixture.generation = fixture.generation + 1;
    prepare(controls, ramp_fixture);
    const auto ramp_controls = controls;
    ramp_fixture.width(NAN); ++ramp_fixture.generation;
    assert(!controls.prepare_block(ramp_fixture.view(), block_frames) && unchanged(controls, ramp_controls));
    assert(controls.prepare_span(zero_pitch, 1, {block_frames, 1}, scratch));
    assert(scratch.duty_phase_at(0) == expected_duty_phase(0, 1, 1));
}

SLATE_TEST(mixed_bounds_and_changing_pwm) {
    for (const bool forward : {false, true}) for (int shape = 0; shape < 3; ++shape) {
        Fixture fixture;
        fixture.gains(1, 1, 1, 1);
        fixture.width(forward ? 0 : 1);
        fixture.shape(shape);
        SubSourceControls controls{};
        prepare(controls, fixture);
        SubSource source{};
        assert(source.initialize({1, 1, 0}, controls));
        for (uint16_t block = 0; block < 64; ++block) {
            const float start = fixture.values[SLATE_ENGINE_PARAMETER_SUB_ENGINE_SUB_OSC_PULSE_WIDTH].continuous;
            const float target = (block % 2 == 0) == forward ? 1.0f : 0.0f;
            fixture.width(target); ++fixture.generation; prepare(controls, fixture);
            uint32_t increments[block_frames];
            for (uint16_t i = 0; i < 32; ++i) increments[i] = (((block + i) / 2) % 3 == 0) ? 0 :
                ((((block + i) / 2) % 3 == 1) ? 858993459 : 33554432);
            uint32_t word = source.phase_word(), noise = source.noise_word();
            uint8_t divider = source.divider();
            float expected[block_frames];
            for (uint16_t i = 0; i < 32; ++i) {
                const auto duty_phase = expected_duty_phase(start, target, i);
                const auto lanes = reference(word, divider, noise, duty_phase, shape);
                expected[i] = reference_mix(lanes, {1, 1, 1, 1});
                const uint64_t next = uint64_t(word) + increments[i];
                word = static_cast<uint32_t>(next); divider = (divider + (next >> 32)) % 4;
                noise = next_noise(noise);
            }
            float output[block_frames];
            render(source, controls, increments, output);
            for (uint16_t i = 0; i < 32; ++i) { close(output[i], expected[i]); assert(std::fabs(output[i]) <= 1); }
            assert(source.phase_word() == word && source.noise_word() == noise && source.divider() == divider);
        }
    }
}

SLATE_TEST(constant_span_equivalence) {
    for (const float previous : {0.0f, -0.0f}) {
        Fixture fixture;
        fixture.gains(previous, previous, previous, previous);
        SubSourceControls controls{};
        prepare(controls, fixture);
        fixture.gains(-0.0f, -0.0f, -0.0f, -0.0f);
        ++fixture.generation;
        prepare(controls, fixture);
        const auto zero_pitch = PhaseIncrementSpan::constant(0);
        SubSourceSpan span{};
        assert(controls.prepare_span(zero_pitch, block_frames, {block_frames, 0}, span));
        for (uint16_t frame = 0; frame < block_frames; ++frame) {
            // Source control preparation normalizes either zero sign to +0.
            const float expected = 0.0f;
            const auto& gains = span.frame(zero_pitch, frame).gains;
            for (const float gain : {gains.saw, gains.pulse, gains.sub, gains.noise})
                assert(gain == expected && std::signbit(gain) == std::signbit(expected));
        }
    }
    for (const uint32_t increment : {0u, 1u, 33554432u, 858993459u}) {
        Fixture fixture;
        fixture.gains(0.125f, 0.25f, 0.5f, 0.75f);
        fixture.width(0.25f);
        SubSourceControls controls{};
        prepare(controls, fixture);
        for (uint16_t offset = 0; offset < block_frames; ++offset) {
            SubSource whole{}, split{};
            assert(whole.initialize({1, 1, 0}, controls));
            split = whole;
            const auto frames = static_cast<uint16_t>(block_frames - offset);
            const auto pitch = PhaseIncrementSpan::constant(increment);
            SubSourceSpan span{};
            assert(controls.prepare_span(pitch, frames, {block_frames, offset}, span));
            float output[block_frames];
            assert(whole.render(span, pitch, richest_row, output));
            for (uint16_t i = 0; i < frames; ++i) {
                SubSourceSpan single{};
                assert(controls.prepare_span(pitch, 1,
                    {block_frames, static_cast<uint16_t>(offset + i)}, single));
                float sample{};
                assert(split.render(single, pitch, richest_row, &sample));
                assert(sample == output[i]);
                assert(span.frame(pitch, i).increment == single.frame(pitch, 0).increment);
                assert(span.duty_phase_at(i) == single.duty_phase_at(0));
            }
            assert(whole.phase_word() == split.phase_word());
            assert(whole.noise_word() == split.noise_word());
            assert(whole.divider() == split.divider());
        }
    }
}

SLATE_TEST(repeated_increment_preparation) {
    Fixture fixture;
    fixture.gains(0.125f, 0.25f, 0.5f, 0.75f);
    fixture.width(0.25f);
    SubSourceControls controls{};
    prepare(controls, fixture);
    fixture.gains(0.875f, 0.75f, 0.25f, 0.125f);
    fixture.width(1.0f);
    ++fixture.generation;
    prepare(controls, fixture);

    uint32_t increments[block_frames];
    for (uint16_t i = 0; i < block_frames; ++i)
        increments[i] = ((i / 4u) % 2u == 0u) ? 0x20000000u : 0x30000000u;
    SubSourceSpan span{};
    constexpr uint16_t frame_offset = 4;
    constexpr uint16_t frame_count = block_frames - frame_offset;
    for (uint16_t i = 0; i < frame_count; ++i) {
        const uint16_t position = static_cast<uint16_t>(frame_offset + i);
        const auto pitch = PhaseIncrementSpan::constant(increments[i]);
        assert(controls.prepare_span(pitch, 1, {block_frames, position}, span));
        const auto frame = span.frame(pitch, 0);
        assert(frame.increment == increments[i]);
        assert(span.duty_phase_at(0) == expected_duty_phase(0.25f, 1.0f, position));
        assert(frame.gains.saw == expected_ramp(0.125f, 0.875f, position));
        assert(frame.gains.pulse == expected_ramp(0.25f, 0.75f, position));
        assert(frame.gains.sub == expected_ramp(0.5f, 0.25f, position));
        assert(frame.gains.noise == expected_ramp(0.75f, 0.125f, position));
    }
}

SLATE_TEST(direct_modulation_targets_preserve_ramps) {
    Fixture fixture;
    fixture.gains(0.25f, 0.5f, 0.75f, 1.0f);
    fixture.width(0.25f);
    SubSourceControls base{};
    prepare(base, fixture);
    SubSourceControls active = base;
    const float targets[sub_source_lane_count]{0.875f, 0.125f, 0.625f, 0.375f};
    constexpr uint16_t retarget_frame = 8;
    assert(active.modulate_levels(base, targets, retarget_frame));
    assert(active.modulate_width(base, 0.75f, retarget_frame));

    const auto pitch = PhaseIncrementSpan::constant(0);
    SubSourceSpan span{};
    assert(active.prepare_span(pitch, block_frames - retarget_frame,
        {block_frames, retarget_frame}, span));
    assert(span.frame(pitch, 0).gains.saw == 0.25f);
    assert(span.frame(pitch, 0).gains.pulse == 0.5f);
    assert(span.frame(pitch, 0).gains.sub == 0.75f);
    assert(span.frame(pitch, 0).gains.noise == 1.0f);
    const auto endpoint = span.frame(pitch, block_frames - retarget_frame - 1).gains;
    assert(endpoint.saw == targets[0] && endpoint.pulse == targets[1] &&
          endpoint.sub == targets[2] && endpoint.noise == targets[3]);
    assert(span.duty_phase_at(block_frames - retarget_frame - 1) == expected_duty_phase(0.05f + 0.90f * 0.75f));

    const auto in_flight = active;
    assert(active.modulate_levels(base, targets, 16));
    assert(active.modulate_width(base, 0.75f, 16));
    assert(unchanged(active, in_flight));

    const float invalid_targets[sub_source_lane_count]{targets[0], targets[1], 1.1f, targets[3]};
    assert(!active.modulate_levels(base, invalid_targets, 16) && unchanged(active, in_flight));
    assert(!active.modulate_width(base, -0.1f, 16) && unchanged(active, in_flight));
}
}

/* The sine sub shapes follow the main cycle at one and two octaves down, phase-locked to the divider. */
SLATE_TEST(sine_shapes_follow_the_divided_phase) {
    constexpr double two_pi = 6.283185307179586;
    for (const int shape : {SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SINE_1OCT,
                            SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SINE_2OCT}) {
        const double divisor = shape == SLATE_PARAMETER_ENGINE_SUB_OSC_SUB_SHAPE_SINE_1OCT ? 2.0 : 4.0;
        Fixture fixture;
        fixture.gains(0, 0, 1, 0);
        fixture.shape(shape);
        SubSourceControls controls{};
        prepare(controls, fixture);
        SubSource source{};
        assert(source.initialize({1, 1, 0}, controls));
        uint32_t increments[block_frames];
        for (auto& increment : increments) increment = 0x01234567u;
        double cycles = 0;
        for (uint16_t block = 0; block < 12; ++block) {
            float output[block_frames];
            render(source, controls, increments, output);
            for (uint16_t frame = 0; frame < block_frames; ++frame) {
                const double angle = two_pi * std::fmod(cycles, divisor) / divisor;
                close(output[frame], static_cast<float>(std::sin(angle) / expected_mix_divisor));
                cycles += 0x01234567u / expected_phase_period;
            }
        }
    }
}

/* Direct routing leaves the main sum unchanged apart from the sub lane and crossfades over one block. */
SLATE_TEST(direct_route_crossfades_without_discontinuity) {
    uint32_t increments[block_frames];
    for (uint16_t frame = 0; frame < block_frames; ++frame) increments[frame] = 0x03000000u + frame * 0x1000u;
    Fixture fixture;
    fixture.gains(0.5f, 0.25f, 1, 0.125f);
    SubSourceControls controls{};
    prepare(controls, fixture);
    SubSource plain{}, routed{}, split{};
    assert(plain.initialize({1, 1, 0}, controls));
    assert(routed.initialize({1, 1, 0}, controls));
    assert(split.initialize({1, 1, 0}, controls));
    float reference[block_frames], output[block_frames], direct[block_frames];
    float split_output[block_frames], split_direct[block_frames];
    render(plain, controls, increments, reference);
    // Direct OFF with no weight leaves the lane inactive and the output untouched.
    render_routed(routed, controls, increments, output, direct);
    assert(std::memcmp(output, reference, sizeof(output)) == 0);
    for (const float sample : direct) assert(sample == 0);
    render_routed(split, controls, increments, split_output, split_direct);

    // Turning Direct ON crossfades the sub from the filtered lane to the Direct lane within one block.
    fixture.direct(true); ++fixture.generation;
    prepare(controls, fixture);
    render(plain, controls, increments, reference);
    render_routed(routed, controls, increments, output, direct);
    render_routed(split, controls, increments, split_output, split_direct, 7);
    render_routed(split, controls, increments + 7, split_output + 7, split_direct + 7, block_frames - 7, 7);
    assert(std::memcmp(output, split_output, sizeof(output)) == 0 &&
          std::memcmp(direct, split_direct, sizeof(direct)) == 0);
    for (uint16_t frame = 0; frame < block_frames; ++frame) close(output[frame] + direct[frame], reference[frame]);
    assert(direct[0] != 0);

    // Once crossfaded, the Direct lane carries the whole sub and the filtered lane the rest.
    float settled[block_frames], settled_direct[block_frames];
    render_routed(routed, controls, increments, settled, settled_direct);
    render(plain, controls, increments, reference);
    Fixture solo_fixture;
    solo_fixture.gains(0, 0, 1, 0);
    SubSourceControls solo_controls{};
    prepare(solo_controls, solo_fixture);
    SubSource solo{};
    assert(solo.initialize({1, 1, 0}, solo_controls));
    float sub_only[block_frames];
    for (uint8_t block = 0; block < 3; ++block) render(solo, solo_controls, increments, sub_only);
    for (uint16_t frame = 0; frame < block_frames; ++frame) {
        close(settled_direct[frame], sub_only[frame]);
        close(settled[frame], reference[frame] - sub_only[frame]);
    }
}

/* The hint selects the saw row: adoption takes the safe row, a stationary pitch keeps it, a rising
 * decision fades over 32 frames independently of render splits, and full-gain lanes stay within ±1. */
SLATE_TEST(row_hint_selection_and_split_fades) {
    constexpr uint8_t start_row = 4;
    const uint32_t rising = builtin_saw_row_upper_increment[start_row];
    const uint32_t steady = rising / row_down_denominator * row_down_numerator;
    Fixture fixture;
    fixture.gains(1, 1, 1, 0);
    fixture.width(0.5f);
    SubSourceControls controls{};
    prepare(controls, fixture);
    const auto pitch = PhaseIncrementSpan::constant(steady);
    SubSourceSpan span{};
    assert(controls.prepare_span(pitch, block_frames, {block_frames, 0}, span));
    float whole[block_frames];
    for (const uint16_t first : {block_frames, uint16_t{1}, uint16_t{16}, uint16_t{31}}) {
        SubSource source{};
        assert(source.initialize({1, 1, 0}, controls));
        float output[block_frames];
        assert(source.render(span, pitch, {steady, true}, output));
        assert(source.rows().current == start_row && !source.rows().fading());
        assert(source.render(span, pitch, {steady, true}, output));
        assert(source.rows().current == start_row && !source.rows().fading());
        SubSourceSpan head{}, tail{};
        assert(controls.prepare_span(pitch, first, {block_frames, 0}, head));
        assert(source.render(head, pitch, {rising, true}, output));
        assert(source.rows().current == start_row + 1 &&
              source.rows().fading() == (first < block_frames));
        if (first < block_frames) {
            assert(controls.prepare_span(pitch, block_frames - first, {block_frames, first}, tail));
            assert(source.render(tail, pitch, {rising, false}, output + first));
        }
        assert(!source.rows().fading());
        if (first == block_frames) std::memcpy(whole, output, sizeof(whole));
        else assert(std::memcmp(whole, output, sizeof(whole)) == 0);
        for (const float sample : output) assert(std::fabs(sample) <= oscillator_bipolar_positive);
    }
}

const bool target_float_mode_set = slate::test::set_host_test_setup(sub_source_test::target_float_mode);
