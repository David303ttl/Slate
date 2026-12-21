/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "acid_pitch_test_support.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <initializer_list>

namespace {
using namespace slate;
using namespace acid_pitch_test;

constexpr double independent_core_clock_hz = 168000000.0;
constexpr double independent_frame_cycles = 3997.0;
constexpr double independent_native_rate_hz = independent_core_clock_hz / independent_frame_cycles;
constexpr double independent_reference_pitch_hz = 440.0;
constexpr double independent_octave_ratio = 2.0;
constexpr double independent_keys_per_octave = 12.0;
constexpr double independent_phase_period = 4294967296.0;
constexpr double independent_pitch_reversal_tolerance_semitones = 0.0001;
constexpr float pitch_limit_test_frequency_hz = 20000.0f;

double independent_pitch_hz(uint8_t key) {
    return independent_reference_pitch_hz * std::pow(independent_octave_ratio,
        (static_cast<int>(key) - 69) / independent_keys_per_octave);
}

double independent_increment_hz(uint32_t increment) {
    return static_cast<double>(increment) * independent_native_rate_hz / independent_phase_period;
}

uint32_t fresh_increment(uint8_t key) {
    AcidPitch pitch{};
    Controls controls{};
    pitch.reset();
    assert(pitch.prepare_block(controls.view(), block_frames) == EngineOpStatus::applied);
    EnvelopeActionKind action{};
    assert(pitch.apply_action(note(key), {block_frames, 0, 0}, action) == EngineOpStatus::applied);
    return pitch.increment();
}

SLATE_TEST(t95_settle_and_release) {
    Harness harness;
    harness.controls.slide(0.003f);
    assert(harness.pitch.prepare_block(harness.controls.view(), block_frames) == EngineOpStatus::applied);
    assert(harness.apply(note(60)) == EnvelopeActionKind::trigger);
    (void)harness.next();
    assert(harness.apply(note(72, gate_continuous)) == EnvelopeActionKind::slide);
    const uint32_t target = fresh_increment(72);
    const uint32_t slide_frames = acid_prepared(harness.controls.candidate_sound()).slide_frames;
    const uint32_t independent_frames = static_cast<uint32_t>(
        std::ceil(static_cast<double>(0.003f) * independent_native_rate_hz));
    assert(slide_frames != 0);
    assert(slide_frames == independent_frames);

    harness.consume(slide_frames);
    const uint32_t t95 = harness.pitch.increment();
    const double start_log = std::log2(independent_pitch_hz(60));
    const double target_log = std::log2(independent_pitch_hz(72));
    const double reached_log = std::log2(independent_increment_hz(t95));
    const double residual_semitones = (target_log - reached_log) * independent_keys_per_octave;
    assert(std::fabs(residual_semitones - (target_log - start_log) * independent_keys_per_octave * 0.05) <
           pitch_settle_tolerance_semitones);
    assert(harness.pitch.remaining_frames() == slide_frames * (slide_settle_intervals - 1));

    const uint32_t maximum = slide_frames * slide_settle_intervals;
    harness.consume(maximum - slide_frames);
    assert(harness.pitch.remaining_frames() == 0 && harness.pitch.increment() == target);

    const uint32_t attained = harness.pitch.increment();
    assert(harness.apply(release()) == EnvelopeActionKind::release);
    for (uint32_t frame = 0; frame < block_frames; ++frame) assert(harness.next() == attained);
}

SLATE_TEST(modulated_slide_preserves_its_captured_duration) {
    Harness harness;
    assert(harness.apply(note(60)) == EnvelopeActionKind::trigger);
    (void)harness.next();
    constexpr float duration_seconds = 0.004f;
    const EngineBlockContext boundary{block_frames, harness.position, harness.block_start};
    EnvelopeActionKind kind{};
    assert(harness.pitch.apply_action(note(72, gate_continuous), boundary, kind, duration_seconds) ==
           EngineOpStatus::applied);
    assert(kind == EnvelopeActionKind::slide);
    const auto duration = static_cast<uint32_t>(
        std::ceil(static_cast<double>(duration_seconds) * independent_native_rate_hz));
    const auto captured = duration * slide_settle_intervals;
    assert(harness.pitch.remaining_frames() == captured);
    constexpr float offset_semitones = -0.375f;
    harness.pitch.set_modulation_pitch(offset_semitones, boundary);
    assert(harness.pitch.remaining_frames() == captured);
    harness.consume(captured);
    assert(harness.pitch.remaining_frames() == 0);
    const double bent_hz = independent_pitch_hz(72) * std::exp2(offset_semitones / independent_keys_per_octave);
    assert(std::fabs(independent_increment_hz(harness.pitch.increment()) - bent_hz) < 0.001);
}

void slide_time_endpoint(float seconds, uint8_t from, uint8_t to) {
    Harness harness;
    harness.controls.slide(seconds);
    assert(harness.pitch.prepare_block(harness.controls.view(), block_frames) == EngineOpStatus::applied);
    assert(harness.apply(note(from)) == EnvelopeActionKind::trigger);
    (void)harness.next();
    assert(harness.apply(note(to, gate_continuous)) == EnvelopeActionKind::slide);
    const uint32_t duration = acid_prepared(harness.controls.candidate_sound()).slide_frames;
    assert(duration == static_cast<uint32_t>(std::ceil(static_cast<double>(seconds) * independent_native_rate_hz)));
    const uint32_t destination_increment = fresh_increment(to);
    harness.consume(duration);
    const double start_log = std::log2(independent_pitch_hz(from));
    const double target_log = std::log2(independent_pitch_hz(to));
    const double reached_log = std::log2(independent_increment_hz(harness.pitch.increment()));
    const double residual_semitones = (target_log - reached_log) * independent_keys_per_octave;
    const double expected_residual_semitones =
        (target_log - start_log) * independent_keys_per_octave * 0.05;
    assert(std::fabs(residual_semitones - expected_residual_semitones) <
           pitch_settle_tolerance_semitones);
    harness.consume(duration * (slide_settle_intervals - 1));
    assert(harness.pitch.remaining_frames() == 0 &&
           harness.pitch.increment() == destination_increment);
}

void slide_trajectory_accuracy(float seconds, uint8_t from, uint8_t to) {
    Harness harness;
    harness.controls.slide(seconds);
    assert(harness.pitch.prepare_block(harness.controls.view(), block_frames) ==
           EngineOpStatus::applied);
    assert(harness.apply(note(from)) == EnvelopeActionKind::trigger);
    (void)harness.next();
    assert(harness.apply(note(to, gate_continuous)) == EnvelopeActionKind::slide);

    const uint32_t slide_frames = acid_prepared(harness.controls.candidate_sound()).slide_frames;
    const uint32_t settle_frames = slide_frames * slide_settle_intervals;
    const double decay = 1.0 - acid_prepared(harness.controls.candidate_sound()).slide_response;
    const double start_log = std::log2(independent_pitch_hz(from));
    const double target_log = std::log2(independent_pitch_hz(to));
    double residual = target_log - start_log;
    uint32_t previous_increment = harness.pitch.increment();
    uint32_t elapsed = 0;

    while (elapsed < settle_frames) {
        if (harness.position == block_frames) harness.begin_block();
        const uint16_t count = static_cast<uint16_t>(
            std::min<uint32_t>(settle_frames - elapsed, block_frames - harness.position));
        uint32_t increments[block_frames]{};
        bool constant = false;
        assert(harness.pitch.prepare_span(increments, count,
            {block_frames, harness.position, harness.block_start}, &constant));
        harness.position = static_cast<uint16_t>(harness.position + count);
        if (constant) std::fill(increments + 1, increments + count, increments[0]);
        for (uint16_t index = 0; index < count; ++index) {
            ++elapsed;
            const double previous_residual = residual;
            residual *= decay;
            const double residual_semitones = std::fabs(residual) * independent_keys_per_octave;
            const double settle_step_semitones = std::fabs(previous_residual - residual) *
                independent_keys_per_octave;
            const bool settled = residual_semitones <= pitch_settle_tolerance_semitones ||
                elapsed == settle_frames;
            const double expected_log = settled ? target_log : target_log - residual;
            const double expected_frequency = std::exp2(expected_log);
            const double actual_frequency = independent_increment_hz(increments[index]);
            const double error_semitones = std::fabs(std::log2(actual_frequency / expected_frequency) *
                independent_keys_per_octave);
            const double settle_margin = residual_semitones <=
                pitch_settle_tolerance_semitones + settle_step_semitones
                ? settle_step_semitones : 0;
            assert(error_semitones <= pitch_settle_tolerance_semitones + settle_margin);
            if (to > from && increments[index] < previous_increment) {
                const double reversal = std::log2(static_cast<double>(previous_increment) /
                    increments[index]) * independent_keys_per_octave;
                assert(reversal <= independent_pitch_reversal_tolerance_semitones);
            } else if (to < from && increments[index] > previous_increment) {
                const double reversal = std::log2(static_cast<double>(increments[index]) /
                    previous_increment) * independent_keys_per_octave;
                assert(reversal <= independent_pitch_reversal_tolerance_semitones);
            }
            previous_increment = increments[index];
        }
    }
}

SLATE_TEST(split_invariance_and_retarget) {
    Harness one_span;
    Harness split_spans;
    for (auto* harness : {&one_span, &split_spans}) {
        harness->controls.slide(0.004f);
        assert(harness->pitch.prepare_block(harness->controls.view(), block_frames) == EngineOpStatus::applied);
        assert(harness->apply(note(48)) == EnvelopeActionKind::trigger);
        (void)harness->next();
        assert(harness->apply(note(67, gate_continuous)) == EnvelopeActionKind::slide);
    }

    const uint32_t frames = acid_prepared(split_spans.controls.candidate_sound()).slide_frames;
    uint32_t remaining = frames + block_frames;
    uint32_t whole[block_frames];
    uint32_t pieces[block_frames];
    while (remaining != 0) {
        if (one_span.position == block_frames) one_span.begin_block();
        if (split_spans.position == block_frames) split_spans.begin_block();
        const uint16_t available = static_cast<uint16_t>(block_frames - one_span.position);
        const uint16_t count = static_cast<uint16_t>(remaining < available ? remaining : available);
        one_span.span(whole, count);
        uint16_t generated = 0;
        while (generated < count) {
            const uint16_t piece = static_cast<uint16_t>(count - generated > 17 ? 17 : count - generated);
            split_spans.span(pieces + generated, piece);
            generated = static_cast<uint16_t>(generated + piece);
        }
        for (uint16_t index = 0; index < count; ++index) assert(whole[index] == pieces[index]);
        remaining -= count;
    }

    const uint32_t before_retarget = split_spans.pitch.increment();
    assert(split_spans.apply(note(55, gate_continuous)) == EnvelopeActionKind::slide);
    assert(split_spans.pitch.increment() == before_retarget);
    const uint32_t remaining_before_repeat = split_spans.pitch.remaining_frames();
    assert(split_spans.apply(note(55, gate_continuous)) == EnvelopeActionKind::slide);
    assert(split_spans.pitch.remaining_frames() == remaining_before_repeat);

    split_spans.consume(acid_prepared(split_spans.controls.candidate_sound()).slide_frames * slide_settle_intervals);
    assert(split_spans.pitch.increment() == fresh_increment(55));
}

uint32_t fresh_bent_increment(uint8_t key, float bend) {
    AcidPitch pitch{};
    Controls controls{};
    pitch.reset();
    assert(pitch.prepare_block(controls.view(bend), block_frames) == EngineOpStatus::applied);
    EnvelopeActionKind action{};
    assert(pitch.apply_action(note(key), {block_frames, 0, 0}, action) == EngineOpStatus::applied);
    uint32_t increments[block_frames];
    assert(pitch.prepare_span(increments, block_frames, {block_frames, 0, 0}));
    return pitch.increment();
}

SLATE_TEST(bend_update_preserves_active_slide) {
    Harness centered;
    Harness bent;
    for (auto* harness : {&centered, &bent}) {
        harness->controls.slide(0.1f);
        assert(harness->pitch.prepare_block(harness->controls.view(), block_frames) ==
               EngineOpStatus::applied);
        assert(harness->apply(note(48)) == EnvelopeActionKind::trigger);
        (void)harness->next();
        assert(harness->apply(note(84, gate_continuous)) == EnvelopeActionKind::slide);
        harness->consume(block_frames - 1);
    }

    centered.begin_block();
    bent.begin_block(normalized_pitch_bend_maximum);
    uint32_t centered_increments[block_frames];
    uint32_t bent_increments[block_frames];
    centered.span(centered_increments, block_frames);
    bent.span(bent_increments, block_frames);
    assert(bent_increments[0] > centered_increments[0]);
    assert(centered.pitch.remaining_frames() == bent.pitch.remaining_frames());
    assert(centered.pitch.key_norm() == bent.pitch.key_norm());

    const uint32_t remaining = centered.pitch.remaining_frames();
    centered.consume(remaining);
    bent.consume(remaining);
    assert(centered.pitch.increment() == fresh_increment(84));
    assert(bent.pitch.increment() == fresh_bent_increment(84, normalized_pitch_bend_maximum));
}

SLATE_TEST(active_slide_keeps_captured_response) {
    Harness edited;
    Harness unchanged;
    for (auto* harness : {&edited, &unchanged}) {
        harness->controls.slide(0.1f);
        assert(harness->pitch.prepare_block(harness->controls.view(), block_frames) ==
               EngineOpStatus::applied);
        assert(harness->apply(note(48)) == EnvelopeActionKind::trigger);
        (void)harness->next();
        assert(harness->apply(note(72, gate_continuous)) == EnvelopeActionKind::slide);
        harness->consume(block_frames - 1);
    }

    edited.controls.slide(0);
    edited.begin_block();
    unchanged.begin_block();
    const uint32_t remaining_before_repeat = edited.pitch.remaining_frames();
    assert(remaining_before_repeat == unchanged.pitch.remaining_frames());
    assert(edited.apply(note(72, gate_continuous)) == EnvelopeActionKind::slide);
    assert(unchanged.apply(note(72, gate_continuous)) == EnvelopeActionKind::slide);
    assert(edited.pitch.remaining_frames() == remaining_before_repeat);
    assert(edited.next() == unchanged.next());
    edited.consume(block_frames - 1);
    unchanged.consume(block_frames - 1);
    assert(edited.pitch.increment() == unchanged.pitch.increment());
    assert(edited.pitch.remaining_frames() == unchanged.pitch.remaining_frames());

    assert(edited.apply(note(55, gate_continuous)) == EnvelopeActionKind::connected_note);
    assert(edited.pitch.remaining_frames() == 0);
    assert(edited.pitch.increment() == fresh_increment(55));
}

SLATE_TEST(zero_slide_and_high_bend) {
    Harness harness;
    assert(harness.apply(note(60)) == EnvelopeActionKind::trigger);
    (void)harness.next();
    harness.consume(block_frames - 1);
    harness.controls.slide(0);
    const float high_bend = normalized_pitch_bend_maximum;
    harness.begin_block(high_bend);
    assert(harness.apply(note(127, gate_continuous)) == EnvelopeActionKind::connected_note);
    assert(harness.pitch.remaining_frames() == 0);
    const uint32_t first_bent_sample = harness.next();
    assert(first_bent_sample > 0 && first_bent_sample <= acid_maximum_phase_increment);
    harness.consume(block_frames - 1);
    assert(harness.pitch.increment() == fresh_bent_increment(127, high_bend));

    AcidPitch limited{};
    Controls controls{};
    limited.reset();
    controls.slide(0);
    assert(limited.prepare_block(controls.view(), block_frames) == EngineOpStatus::applied);
    auto excessive = note(127);
    excessive.pitch.reference_hz = pitch_limit_test_frequency_hz;
    EnvelopeActionKind result{};
    assert(limited.apply_action(excessive, {block_frames, 0, 0}, result) == EngineOpStatus::applied);
    assert(limited.increment() == acid_maximum_phase_increment);
}
}

struct SlideCase { float seconds; uint8_t from, to; };

SLATE_TEST(slide_time_endpoints) {
    for (const SlideCase slide : {SlideCase{0.5f, 48, 84}, SlideCase{0.001f, 0, 127}, SlideCase{0.001f, 127, 0}})
        slide_time_endpoint(slide.seconds, slide.from, slide.to);
}

SLATE_TEST(slide_trajectories) {
    for (const float seconds : {0.004f, 0.001f, 0.066f, 0.5f}) {
        slide_trajectory_accuracy(seconds, 0, 127);
        slide_trajectory_accuracy(seconds, 127, 0);
    }
    slide_trajectory_accuracy(0.5f, 0, 1);
    slide_trajectory_accuracy(0.5f, 1, 0);
}
