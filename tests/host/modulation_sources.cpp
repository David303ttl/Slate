/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "modulation_sources.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include "audio_cadence.h"
#include "oscillator_phase.h"

namespace {
using namespace slate;
constexpr float tolerance = 0.00001f;
constexpr uint32_t slow_sync_cycle_seconds = 192;
constexpr uint32_t slow_sync_phase_margin_frames = SLATE_AUDIO_BLOCK_FRAMES;
constexpr float maximum_synced_lfo_rate_hz = 40.0f;
constexpr float sine_reference_pi = 3.14159265358979323846f;
constexpr float sine_reference_two_pi = 2.0f * sine_reference_pi;
constexpr uint32_t sine_reference_samples = 65536;
constexpr uint16_t fast_sync_phase_margin_frames = 2;

ModulationSourceControls controls() {
    ModulationSourceControls result{};
    for (auto& lfo : result.lfos) {
        lfo.shape = ModulationLfoShape::triangle;
        lfo.timebase = ModulationLfoTimebase::hertz;
        lfo.run_mode = ModulationLfoRunMode::free_running;
        lfo.rate_hz = 0.01f;
        lfo.amount = 1.0f;
    }
    result.sequence.amount = 1.0f;
    result.sequence.length = 3;
    result.sequence.step_ticks = grid_ticks_per_quarter_note;
    result.sequence.step_values[0] = -1.0f;
    result.sequence.step_values[1] = 0.0f;
    result.sequence.step_values[2] = 1.0f;
    result.sequence.playback = ModulationSequencePlayback::loop;
    result.sequence.transition = ModulationSequenceTransition::hold;
    return result;
}

SLATE_TEST(lfo_phase_increment_matches_binary32_rate) {
    const float rates[]{0.01f, 20.0f, maximum_synced_lfo_rate_hz};
    for (const float rate : rates) {
        ModulationSourceState state{};
        initialize_modulation_sources(state, 3);
        auto settings = controls();
        settings.lfos[0].rate_hz = rate;
        ModulationClockPoint clock{};
        advance_modulation_sources(state, settings, clock, 1);
        const float expected_increment = rate * static_cast<float>(oscillator_phase_period) *
            static_cast<float>(oscillator_phase_period) / audio_native_rate_hz;
        assert(state.lfos[0].phase_accumulator == static_cast<uint64_t>(expected_increment));
    }
}

SLATE_TEST(sine_waveform_stays_close_to_binary32_reference) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 4);
    auto settings = controls();
    settings.lfos[0].shape = ModulationLfoShape::sine;
    ModulationSourceInputs inputs{};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};
    float maximum_error = 0.0f;
    for (uint32_t index = 0; index < sine_reference_samples; ++index) {
        const float phase = static_cast<float>(index) / static_cast<float>(sine_reference_samples);
        state.lfos[0].phase_accumulator = static_cast<uint64_t>(index) << 48;
        modulation_source_values(state, settings, {}, inputs, values);
        maximum_error = std::max(maximum_error, std::fabs(values[SLATE_MODULATION_SOURCE_LFO_1] -
            std::sin(sine_reference_two_pi * phase)));
    }
    assert(maximum_error <= 0.000002f);
}

void assert_lfo_state_equal(const ModulationLfoState& left, const ModulationLfoState& right) {
    assert(left.phase_accumulator == right.phase_accumulator);
    assert(left.held_random == right.held_random);
    assert(left.next_random == right.next_random);
    assert(left.random_state == right.random_state);
    assert(left.run_mode == right.run_mode);
    assert(left.started == right.started);
    assert(left.finished == right.finished);
}

SLATE_TEST(lfo_waveforms_use_their_normalized_domain) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 1);
    auto settings = controls();
    auto& lfo = state.lfos[0];
    lfo.phase_accumulator = UINT64_C(1) << 62;
    lfo.held_random = -0.25f;
    lfo.next_random = 0.75f;

    ModulationClockPoint clock{};
    ModulationSourceInputs inputs{0.25f, 0.5f, 0.75f, -0.5f, 0.25f, {}};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};

    settings.lfos[0].shape = ModulationLfoShape::sine;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_LFO_1] - 1.0f) < tolerance);
    settings.lfos[0].shape = ModulationLfoShape::triangle;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_LFO_1]) < tolerance);
    settings.lfos[0].shape = ModulationLfoShape::rising_ramp;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_LFO_1] + 0.5f) < tolerance);
    settings.lfos[0].shape = ModulationLfoShape::falling_ramp;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_LFO_1] - 0.5f) < tolerance);
    settings.lfos[0].shape = ModulationLfoShape::square;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == 1.0f);
    settings.lfos[0].shape = ModulationLfoShape::sample_and_hold;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == -0.25f);
    settings.lfos[0].shape = ModulationLfoShape::smooth_random;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == 0.0f);
    settings.lfos[0].shape = ModulationLfoShape::curved_rise;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_LFO_1] + 0.875f) < tolerance);
    settings.lfos[0].shape = ModulationLfoShape::curved_fall;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_LFO_1] - 0.125f) < tolerance);

    assert(values[SLATE_MODULATION_SOURCE_AMP_ENV] == 0.25f);
    assert(values[SLATE_MODULATION_SOURCE_FILTER_ENV] == 0.5f);
    assert(values[SLATE_MODULATION_SOURCE_VELOCITY] == 0.75f);
    assert(values[SLATE_MODULATION_SOURCE_KEY_TRACKING] == -0.5f);
    assert(values[SLATE_MODULATION_SOURCE_PITCH_BEND] == 0.25f);
    assert(values[SLATE_MODULATION_SOURCE_NOTE_RANDOM] == 0.0f);

    state.lfos[0].finished = true;
    settings.lfos[0].shape = ModulationLfoShape::sine;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == 0.0f);
    settings.lfos[0].shape = ModulationLfoShape::curved_fall;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == -1.0f);
}

SLATE_TEST(one_shot_holds_its_terminal_value_and_free_mode_resumes) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 4);
    auto settings = controls();
    settings.lfos[0].shape = ModulationLfoShape::rising_ramp;
    settings.lfos[0].run_mode = ModulationLfoRunMode::one_shot;
    settings.lfos[0].rate_hz = 20.0f;
    ModulationClockPoint clock{};
    clock.ticks_per_sample = 0.0f;
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    advance_modulation_sources(state, settings, clock, 2401);

    ModulationSourceInputs inputs{};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == 1.0f);
    advance_modulation_sources(state, settings, clock, 32);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == 1.0f);

    settings.lfos[0].run_mode = ModulationLfoRunMode::free_running;
    advance_modulation_sources(state, settings, clock, 32);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] < 1.0f);

    settings.lfos[0].run_mode = ModulationLfoRunMode::one_shot;
    settings.lfos[0].shape = ModulationLfoShape::sine;
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    advance_modulation_sources(state, settings, clock, 2401);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(state.lfos[0].finished && values[SLATE_MODULATION_SOURCE_LFO_1] == 0.0f);

    settings.lfos[0].shape = ModulationLfoShape::sample_and_hold;
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    const float captured = state.lfos[0].held_random;
    advance_modulation_sources(state, settings, clock, 2401);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(state.lfos[0].finished && values[SLATE_MODULATION_SOURCE_LFO_1] == captured);

    settings.lfos[0].shape = ModulationLfoShape::smooth_random;
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    const float terminal = state.lfos[0].next_random;
    advance_modulation_sources(state, settings, clock, 2401);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(state.lfos[0].finished && values[SLATE_MODULATION_SOURCE_LFO_1] == terminal);
}

SLATE_TEST(synced_lfo_uses_transport_rate_and_keeps_phase_across_tempo_changes) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 8);
    auto settings = controls();
    settings.lfos[0].shape = ModulationLfoShape::rising_ramp;
    settings.lfos[0].timebase = ModulationLfoTimebase::sync;
    settings.lfos[0].run_mode = ModulationLfoRunMode::one_shot;
    settings.lfos[0].division_ticks = grid_ticks_per_whole_note * 16;
    ModulationClockPoint clock{};
    clock.ticks_per_sample = 20.0f * grid_ticks_per_quarter_note /
        (60.0f * audio_native_rate_hz);
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    uint32_t slow_cycle_remaining = static_cast<uint32_t>(std::ceil(
        static_cast<float>(slow_sync_cycle_seconds) * audio_native_rate_hz)) +
        slow_sync_phase_margin_frames;
    while (slow_cycle_remaining != 0) {
        const auto span = static_cast<uint16_t>(std::min<uint32_t>(slow_cycle_remaining, UINT16_MAX));
        advance_modulation_sources(state, settings, clock, span);
        slow_cycle_remaining -= span;
    }
    assert(state.lfos[0].finished);

    settings.lfos[0].division_ticks = grid_ticks_per_whole_note / 32;
    clock.ticks_per_sample = 300.0f * grid_ticks_per_quarter_note /
        (60.0f * audio_native_rate_hz);
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    const uint16_t fast_cycle_frames = static_cast<uint16_t>(std::ceil(
        audio_native_rate_hz / maximum_synced_lfo_rate_hz));
    advance_modulation_sources(state, settings, clock,
        static_cast<uint16_t>(fast_cycle_frames - fast_sync_phase_margin_frames));
    assert(!state.lfos[0].finished);
    advance_modulation_sources(state, settings, clock, fast_sync_phase_margin_frames + 1);
    assert(state.lfos[0].finished);
}

SLATE_TEST(lfo_phase_is_identical_across_render_splits) {
    ModulationSourceState whole{};
    ModulationSourceState split{};
    initialize_modulation_sources(whole, 10);
    initialize_modulation_sources(split, 10);
    auto settings = controls();
    settings.lfos[0].rate_hz = 20.0f;
    ModulationClockPoint clock{};
    constexpr uint16_t total_frames = 60000;
    constexpr uint16_t partitions[]{1, 7, 63, 511, 4093};
    for (const auto shape : {ModulationLfoShape::sample_and_hold,
                             ModulationLfoShape::smooth_random}) {
        settings.lfos[0].shape = shape;
        initialize_modulation_sources(whole, 10);
        initialize_modulation_sources(split, 10);
        advance_modulation_sources(whole, settings, clock, total_frames);
        uint16_t remaining = total_frames;
        uint8_t partition = 0;
        while (remaining != 0) {
            const uint16_t span = std::min<uint16_t>(remaining, partitions[partition]);
            advance_modulation_sources(split, settings, clock, span);
            remaining = static_cast<uint16_t>(remaining - span);
            partition = static_cast<uint8_t>((partition + 1) %
                (sizeof(partitions) / sizeof(partitions[0])));
        }
        assert_lfo_state_equal(whole.lfos[0], split.lfos[0]);
    }
}

SLATE_TEST(lfo_triggers_are_identical_at_frame_zero_and_inside_a_render_split) {
    ModulationClockPoint clock{};
    constexpr ModulationLfoShape random_shapes[]{
        ModulationLfoShape::sample_and_hold, ModulationLfoShape::smooth_random};
    constexpr ModulationLfoRunMode triggered_modes[]{
        ModulationLfoRunMode::retrigger, ModulationLfoRunMode::one_shot};
    for (const auto shape : random_shapes) {
        for (const auto run_mode : triggered_modes) {
            auto settings = controls();
            settings.lfos[0].shape = shape;
            settings.lfos[0].run_mode = run_mode;
            settings.lfos[0].rate_hz = 20.0f;

            ModulationSourceState frame_zero_whole{};
            ModulationSourceState frame_zero_split{};
            initialize_modulation_sources(frame_zero_whole, 20);
            initialize_modulation_sources(frame_zero_split, 20);
            apply_modulation_action(frame_zero_whole, settings, EnvelopeActionKind::trigger, clock);
            apply_modulation_action(frame_zero_split, settings, EnvelopeActionKind::trigger, clock);
            advance_modulation_sources(frame_zero_whole, settings, clock, SLATE_AUDIO_BLOCK_FRAMES);
            advance_modulation_sources(frame_zero_split, settings, clock, 9);
            advance_modulation_sources(frame_zero_split, settings, clock,
                SLATE_AUDIO_BLOCK_FRAMES - 9);
            assert_lfo_state_equal(frame_zero_whole.lfos[0], frame_zero_split.lfos[0]);

            ModulationSourceState inside_whole{};
            ModulationSourceState inside_split{};
            initialize_modulation_sources(inside_whole, 21);
            initialize_modulation_sources(inside_split, 21);
            advance_modulation_sources(inside_whole, settings, clock, 7);
            advance_modulation_sources(inside_split, settings, clock, 3);
            advance_modulation_sources(inside_split, settings, clock, 4);
            apply_modulation_action(inside_whole, settings, EnvelopeActionKind::trigger, clock);
            apply_modulation_action(inside_split, settings, EnvelopeActionKind::trigger, clock);
            advance_modulation_sources(inside_whole, settings, clock, 25);
            advance_modulation_sources(inside_split, settings, clock, 5);
            advance_modulation_sources(inside_split, settings, clock, 20);
            assert_lfo_state_equal(inside_whole.lfos[0], inside_split.lfos[0]);
        }
    }
}

SLATE_TEST(synced_lfo_waits_for_acquisition_and_keeps_phase_through_loss_and_tempo_change) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 11);
    auto settings = controls();
    settings.lfos[0].shape = ModulationLfoShape::rising_ramp;
    settings.lfos[0].timebase = ModulationLfoTimebase::sync;
    settings.lfos[0].run_mode = ModulationLfoRunMode::one_shot;
    settings.lfos[0].division_ticks = grid_ticks_per_quarter_note;
    ModulationClockPoint clock{};
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    advance_modulation_sources(state, settings, clock, 30000);
    assert(state.lfos[0].phase_accumulator == 0 && !state.lfos[0].finished);

    clock.running = true;
    clock.ticks_per_sample = 120.0f * grid_ticks_per_quarter_note /
        (60.0f * audio_native_rate_hz);
    advance_modulation_sources(state, settings, clock, 3000);
    const auto acquired_phase = state.lfos[0].phase_accumulator;
    assert(acquired_phase != 0 && !state.lfos[0].finished);

    // External clock loss keeps the last acquired tempo while transport position freezes.
    advance_modulation_sources(state, settings, clock, 3000);
    const auto lost_phase = state.lfos[0].phase_accumulator;
    assert(lost_phase > acquired_phase && !state.lfos[0].finished);

    // Reacquisition at a new tempo changes speed without reanchoring LFO phase.
    clock.ticks_per_sample = 240.0f * grid_ticks_per_quarter_note /
        (60.0f * audio_native_rate_hz);
    advance_modulation_sources(state, settings, clock, 3000);
    assert(state.lfos[0].phase_accumulator > lost_phase && !state.lfos[0].finished);
}

SLATE_TEST(sequence_tracks_transport_and_has_an_independent_retrigger_origin) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 12);
    auto settings = controls();
    ModulationClockPoint clock{};
    clock.running = true;
    constexpr uint16_t quarter_note_frames = 12000;
    clock.ticks_per_sample =
        static_cast<float>(grid_ticks_per_quarter_note) / static_cast<float>(quarter_note_frames);
    ModulationSourceInputs inputs{};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == -1.0f);

    clock.position.tick = grid_ticks_per_quarter_note;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 0.0f);

    settings.sequence.transition = ModulationSequenceTransition::glide;
    clock.position.tick += grid_ticks_per_quarter_note / 2;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] - 0.5f) < tolerance);

    settings.sequence.playback = ModulationSequencePlayback::one_shot;
    settings.sequence.transition = ModulationSequenceTransition::hold;
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == -1.0f);

    settings.sequence.transition = ModulationSequenceTransition::glide;
    advance_modulation_sources(state, settings, clock, quarter_note_frames * 2);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 1.0f);
    advance_modulation_sources(state, settings, clock, quarter_note_frames);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 1.0f);

    // Transport discontinuities do not reset or reposition triggered playback.
    ++clock.position_revision;
    clock.position.tick = 120;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 1.0f);

    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == -1.0f);
}

SLATE_TEST(sequence_freezes_on_stop_and_resumes_after_clock_pause) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 13);
    auto settings = controls();
    settings.sequence.length = 2;
    settings.sequence.step_values[0] = -1.0f;
    settings.sequence.step_values[1] = 1.0f;
    settings.sequence.playback = ModulationSequencePlayback::loop;
    settings.sequence.transition = ModulationSequenceTransition::glide;
    ModulationClockPoint clock{};
    clock.running = false;
    constexpr uint16_t quarter_note_frames = 12000;
    ModulationSourceInputs inputs{};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};

    // Loop mode follows the shared transport grid and freezes on STOP or clock loss.
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == -1.0f);

    clock.running = true;
    clock.position.tick = grid_ticks_per_quarter_note / 2;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER]) < tolerance);

    clock.running = false;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER]) < tolerance);
    clock.running = true;
    clock.position.tick = grid_ticks_per_quarter_note;
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 1.0f);

    clock.position.tick = grid_ticks_per_quarter_note * 2;
    modulation_source_values(state, settings, clock, inputs, values);
    const float before_loss = values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER];
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == before_loss);

    // Triggered modes wait for a valid tempo, then advance even while transport is stopped.
    settings.sequence.playback = ModulationSequencePlayback::retrigger;
    clock.running = false;
    clock.ticks_per_sample = 0.0f;
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    advance_modulation_sources(state, settings, clock, quarter_note_frames);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == -1.0f);

    clock.ticks_per_sample =
        static_cast<float>(grid_ticks_per_quarter_note) / static_cast<float>(quarter_note_frames);
    advance_modulation_sources(state, settings, clock, quarter_note_frames / 2);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER]) < tolerance);

    advance_modulation_sources(state, settings, clock, quarter_note_frames / 2);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 1.0f);

    advance_modulation_sources(state, settings, clock, quarter_note_frames);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == -1.0f);

    settings.sequence.playback = ModulationSequencePlayback::one_shot;
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    advance_modulation_sources(state, settings, clock, quarter_note_frames * 2);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 1.0f);
}

SLATE_TEST(sequence_playback_changes_discard_old_triggered_origins) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 14);
    auto settings = controls();
    settings.sequence.playback = ModulationSequencePlayback::one_shot;
    ModulationClockPoint clock{};
    clock.running = false;
    constexpr uint16_t quarter_note_frames = 12000;
    clock.ticks_per_sample =
        static_cast<float>(grid_ticks_per_quarter_note) / static_cast<float>(quarter_note_frames);
    ModulationSourceInputs inputs{};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);

    advance_modulation_sources(state, settings, clock,
        static_cast<uint16_t>(quarter_note_frames * settings.sequence.length));
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 1.0f);

    settings.sequence.playback = ModulationSequencePlayback::loop;
    advance_modulation_sources(state, settings, clock, 0);
    settings.sequence.playback = ModulationSequencePlayback::one_shot;
    advance_modulation_sources(state, settings, clock, 0);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 0.0f);

    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == -1.0f);
}

uint32_t source_bit(uint8_t source) {
    return uint32_t{1} << source;
}

/* Timing and rates that make every stateful source move within a few spans. */
ModulationSourceControls active_controls() {
    auto settings = controls();
    settings.lfos[0].rate_hz = 20.0f;
    settings.lfos[1].rate_hz = 20.0f;
    settings.lfos[2].rate_hz = 20.0f;
    settings.sequence.playback = ModulationSequencePlayback::retrigger;
    for (auto& envelope : settings.envelopes) {
        envelope.attack = prepare_envelope_timing(0.01f);
        envelope.decay = prepare_envelope_timing(0.02f);
        envelope.release = prepare_envelope_timing(0.05f);
        envelope.sustain = 0.5f;
    }
    return settings;
}

ModulationClockPoint free_clock() {
    ModulationClockPoint clock{};
    clock.ticks_per_sample = 0.01f;
    return clock;
}

void assert_sequence_state_equal(const ModulationSequenceState& left, const ModulationSequenceState& right) {
    assert(left.elapsed.tick == right.elapsed.tick && left.elapsed.sub_tick == right.elapsed.sub_tick);
    assert(left.started == right.started && left.playback == right.playback);
}

SLATE_TEST(routed_sources_match_always_advance_across_spans) {
    ModulationSourceState always{}, routed{};
    initialize_modulation_sources(always, 15);
    initialize_modulation_sources(routed, 15);
    const auto settings = active_controls();
    auto used = settings;
    used.active_source_mask = source_bit(SLATE_MODULATION_SOURCE_LFO_1) |
        source_bit(SLATE_MODULATION_SOURCE_MOD_ENV_1) | source_bit(SLATE_MODULATION_SOURCE_MOD_SEQUENCER);
    const auto clock = free_clock();
    const ModulationSourceInputs inputs{};
    float expected[SLATE_MODULATION_SOURCE_COUNT]{};
    float observed[SLATE_MODULATION_SOURCE_COUNT]{};
    constexpr uint16_t span_frames[] = {32, 9, 23, 32, 1, 31};
    constexpr uint32_t span_count = 240;
    constexpr uint32_t retrigger_span = 120;
    float largest_observed = 0.0f;

    apply_modulation_action(always, settings, EnvelopeActionKind::trigger, clock);
    apply_modulation_action(routed, used, EnvelopeActionKind::trigger, clock);
    for (uint32_t span = 0; span < span_count; ++span) {
        if (span == retrigger_span) {
            apply_modulation_action(always, settings, EnvelopeActionKind::trigger, clock);
            apply_modulation_action(routed, used, EnvelopeActionKind::trigger, clock);
        }
        const uint16_t frames = span_frames[span % (sizeof(span_frames) / sizeof(span_frames[0]))];
        advance_modulation_sources(always, settings, clock, frames);
        advance_modulation_sources(routed, used, clock, frames);
        modulation_source_values(always, settings, clock, inputs, expected);
        modulation_source_values(routed, used, clock, inputs, observed);
        for (uint8_t source = 0; source < SLATE_MODULATION_SOURCE_COUNT; ++source) {
            if ((used.active_source_mask & source_bit(source)) != 0) {
                assert(observed[source] == expected[source]);
                largest_observed = std::max(largest_observed, std::fabs(observed[source]));
            } else {
                assert(observed[source] == 0.0f);
            }
        }
        assert_lfo_state_equal(always.lfos[0], routed.lfos[0]);
        assert(always.envelopes[0].value == routed.envelopes[0].value &&
               always.envelopes[0].stage == routed.envelopes[0].stage);
        assert_sequence_state_equal(always.sequence, routed.sequence);
    }
    assert(largest_observed > 0.0f);
}

SLATE_TEST(unused_sources_hold_their_state) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 15);
    auto settings = active_controls();
    settings.active_source_mask = 0;
    const auto clock = free_clock();
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    const auto before = state;
    ModulationSourceInputs inputs{};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};

    advance_modulation_sources(state, settings, clock, 6000);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(state.lfos[0].phase_accumulator == before.lfos[0].phase_accumulator);
    assert(state.envelopes[0].value == before.envelopes[0].value &&
           state.envelopes[0].elapsed == before.envelopes[0].elapsed);
    assert_sequence_state_equal(state.sequence, before.sequence);
    for (uint8_t source = 0; source < SLATE_MODULATION_SOURCE_COUNT; ++source)
        assert(values[source] == 0.0f);
}

SLATE_TEST(entering_sources_restart_their_time_base_at_the_block_start) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 15);
    auto settings = active_controls();
    const auto clock = free_clock();
    ModulationSourceInputs inputs{};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};
    const uint32_t lfo_one = source_bit(SLATE_MODULATION_SOURCE_LFO_1);
    const uint32_t lfo_two = source_bit(SLATE_MODULATION_SOURCE_LFO_2);
    const uint32_t envelope_one = source_bit(SLATE_MODULATION_SOURCE_MOD_ENV_1);
    const uint32_t sequencer = source_bit(SLATE_MODULATION_SOURCE_MOD_SEQUENCER);

    settings.active_source_mask = lfo_one | envelope_one | sequencer;
    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    advance_modulation_sources(state, settings, clock, 300);
    const EnvelopeState frozen_envelope = state.envelopes[0];
    const ModulationSequenceState frozen_sequence = state.sequence;
    assert(frozen_envelope.value > 0.0f && frozen_envelope.value < 1.0f);
    assert(frozen_sequence.elapsed.tick > 0);

    /* Unrouted envelope and sequence freeze while the routed LFO keeps its phase. */
    const uint64_t lfo_phase = state.lfos[0].phase_accumulator;
    settings.active_source_mask = lfo_one;
    advance_modulation_sources(state, settings, clock, 1000);
    assert(state.envelopes[0].value == frozen_envelope.value && state.envelopes[0].elapsed == frozen_envelope.elapsed);
    assert_sequence_state_equal(state.sequence, frozen_sequence);
    assert(state.lfos[0].phase_accumulator != lfo_phase);
    assert(state.lfos[1].phase_accumulator == 0);

    /* Entering sources restart at the pass, before any value is read. */
    settings.active_source_mask = lfo_one | lfo_two | envelope_one | sequencer;
    restart_entering_modulation_sources(state, settings);
    assert(state.applied_source_mask == settings.active_source_mask);
    assert(state.lfos[1].phase_accumulator == 0 && state.lfos[1].run_mode == ModulationLfoRunMode::free_running);
    assert(state.envelopes[0].start == frozen_envelope.value && state.envelopes[0].elapsed == 0);
    assert(state.sequence.elapsed.tick == 0 && state.sequence.elapsed.sub_tick == 0);
    assert(state.lfos[0].phase_accumulator != 0);

    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_2] == -1.0f);

    ModulationSourceState reference{};
    initialize_modulation_sources(reference, 15);
    advance_modulation_sources(reference, settings, clock, 7);
    advance_modulation_sources(state, settings, clock, 7);
    assert(state.lfos[1].phase_accumulator == reference.lfos[1].phase_accumulator);
    assert(state.envelopes[0].elapsed == 7);
    const float expected_value = frozen_envelope.value + (1.0f - frozen_envelope.value) *
        (7.0f * prepare_envelope_timing(0.01f).reciprocal);
    assert(std::fabs(state.envelopes[0].value - expected_value) < tolerance);
}

SLATE_TEST(restart_is_independent_of_render_splits) {
    const auto settings = active_controls();
    auto entering = settings;
    entering.active_source_mask = source_bit(SLATE_MODULATION_SOURCE_LFO_1);
    const auto clock = free_clock();
    ModulationSourceState whole{}, split{};
    initialize_modulation_sources(whole, 15);
    initialize_modulation_sources(split, 15);
    apply_modulation_action(whole, entering, EnvelopeActionKind::trigger, clock);
    apply_modulation_action(split, entering, EnvelopeActionKind::trigger, clock);
    advance_modulation_sources(whole, entering, clock, 1000);
    advance_modulation_sources(split, entering, clock, 1000);

    auto routed = settings;
    routed.active_source_mask = entering.active_source_mask | source_bit(SLATE_MODULATION_SOURCE_LFO_2) |
        source_bit(SLATE_MODULATION_SOURCE_MOD_ENV_1) | source_bit(SLATE_MODULATION_SOURCE_MOD_SEQUENCER);
    restart_entering_modulation_sources(whole, routed);
    advance_modulation_sources(whole, routed, clock, 32);
    restart_entering_modulation_sources(split, routed);
    advance_modulation_sources(split, routed, clock, 16);
    advance_modulation_sources(split, routed, clock, 16);
    assert_lfo_state_equal(whole.lfos[1], split.lfos[1]);
    assert_lfo_state_equal(whole.lfos[0], split.lfos[0]);
    assert(whole.envelopes[0].value == split.envelopes[0].value && whole.envelopes[0].elapsed == split.envelopes[0].elapsed);
    assert_sequence_state_equal(whole.sequence, split.sequence);
}

SLATE_TEST(controller_sources_are_unipolar_and_respect_the_source_mask) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 1);
    const auto settings = controls();
    ModulationSourceInputs inputs{};
    for (uint8_t index = 0; index < modulation_controller_count; ++index)
        inputs.controllers.values[index] = static_cast<float>(index + 1) / 16.0f;
    inputs.controllers.values[modulation_controller_index(SLATE_MODULATION_SOURCE_BREATH)] = 2.0f;
    inputs.controllers.values[modulation_controller_index(SLATE_MODULATION_SOURCE_EXPRESSION)] = -1.0f;
    inputs.controllers.values[modulation_controller_index(SLATE_MODULATION_SOURCE_ASSIGNED_CC_D)] = NAN;
    float values[SLATE_MODULATION_SOURCE_COUNT]{};
    modulation_source_values(state, settings, {}, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_WHEEL] == 1.0f / 16.0f);
    assert(values[SLATE_MODULATION_SOURCE_CHANNEL_PRESSURE] == 2.0f / 16.0f);
    assert(values[SLATE_MODULATION_SOURCE_BREATH] == 1.0f);
    assert(values[SLATE_MODULATION_SOURCE_EXPRESSION] == 0.0f);
    assert(values[SLATE_MODULATION_SOURCE_ASSIGNED_CC_A] == 5.0f / 16.0f);
    assert(values[SLATE_MODULATION_SOURCE_ASSIGNED_CC_C] == 7.0f / 16.0f);
    assert(values[SLATE_MODULATION_SOURCE_ASSIGNED_CC_D] == 0.0f);

    modulation_source_values(state, settings, {}, inputs, values,
                             uint32_t{1} << SLATE_MODULATION_SOURCE_ASSIGNED_CC_B);
    for (uint8_t source = 0; source < SLATE_MODULATION_SOURCE_COUNT; ++source)
        assert(values[source] == (source == SLATE_MODULATION_SOURCE_ASSIGNED_CC_B ? 6.0f / 16.0f : 0.0f));
}

SLATE_TEST(modulation_envelopes_follow_articulation_and_advance_across_splits) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 16);
    auto settings = controls();
    settings.envelopes[0] = {{2, 0.5f}, {2, 0.5f}, {2, 0.5f}, 0.25f};
    settings.envelopes[1] = {{1, 1.0f}, {1, 1.0f}, {1, 1.0f}, 0.75f};
    ModulationClockPoint clock{};
    ModulationSourceInputs inputs{};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};

    apply_modulation_action(state, settings, EnvelopeActionKind::trigger, clock);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_ENV_1] == 0.0f);
    advance_modulation_sources(state, settings, clock, 1);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_ENV_1] == 0.5f);
    advance_modulation_sources(state, settings, clock, 1);
    advance_modulation_sources(state, settings, clock, 2);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_MOD_ENV_1] == 0.25f);
    assert(values[SLATE_MODULATION_SOURCE_MOD_ENV_2] == 0.75f);

    apply_modulation_action(state, settings, EnvelopeActionKind::release, clock);
    assert(state.envelopes[0].stage == EnvelopeStage::release);
    advance_modulation_sources(state, settings, clock, 2);
    assert(state.envelopes[0].stage == EnvelopeStage::inactive);
}
SLATE_TEST(source_targets_scale_amounts_and_override_the_hz_rate) {
    ModulationSourceState state{};
    initialize_modulation_sources(state, 17);
    auto settings = controls();
    settings.lfos[0].shape = ModulationLfoShape::square;
    settings.lfos[0].amount = 0.5f;
    settings.sequence.amount = 0.25f;
    ModulationClockPoint clock{};
    ModulationSourceInputs inputs{};
    float values[SLATE_MODULATION_SOURCE_COUNT]{};
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == 0.5f);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == -0.25f);

    constexpr float modulated_rate_hz = 20.0f;
    float targets[modulation_source_target_count]{};
    targets[0] = modulated_rate_hz;
    targets[modulation_source_target_first_amount] = 0.75f;
    targets[modulation_source_target_count - 1] = 0.0f;
    const uint8_t present = 1u | 1u << modulation_source_target_first_amount |
        1u << (modulation_source_target_count - 1);
    set_modulation_source_targets(state, present, targets);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == 0.75f);
    assert(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER] == 0.0f);

    ModulationSourceState reference{};
    initialize_modulation_sources(reference, 17);
    auto fast = settings;
    fast.lfos[0].rate_hz = modulated_rate_hz;
    fast.lfos[0].cached_rate_hz = modulated_rate_hz;
    fast.lfos[0].cached_increment_q64 = state.lfos[0].modulated_increment_q64;
    advance_modulation_sources(state, settings, clock, SLATE_AUDIO_BLOCK_FRAMES);
    advance_modulation_sources(reference, fast, clock, SLATE_AUDIO_BLOCK_FRAMES);
    assert(state.lfos[0].phase_accumulator == reference.lfos[0].phase_accumulator);

    settings.lfos[0].timebase = ModulationLfoTimebase::sync;
    const uint64_t held = state.lfos[0].phase_accumulator;
    advance_modulation_sources(state, settings, clock, SLATE_AUDIO_BLOCK_FRAMES);
    assert(state.lfos[0].phase_accumulator == held);

    set_modulation_source_targets(state, 0, targets);
    assert(state.lfos[0].modulated_increment_q64 == 0);
    modulation_source_values(state, settings, clock, inputs, values);
    assert(values[SLATE_MODULATION_SOURCE_LFO_1] == 0.5f || values[SLATE_MODULATION_SOURCE_LFO_1] == -0.5f);
    assert(std::fabs(values[SLATE_MODULATION_SOURCE_MOD_SEQUENCER]) == 0.25f);
}
}
