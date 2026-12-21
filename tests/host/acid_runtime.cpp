/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "acid_engine.h"
#include "acid_pitch_test_support.h"
#include "acid_square_waveform.h"
#include "oscillator_waveforms.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#if defined(SLATE_TIMING)
extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" uint32_t slate_platform_cycles_now(void) {
    static uint32_t cycle_count;
    return ++cycle_count;
}
#endif

namespace {
using namespace slate;
using namespace acid_pitch_test;

constexpr double independent_filter_cutoff_minimum_hz = 20.0;
constexpr double independent_filter_cutoff_maximum_hz = 18900.0;
constexpr double independent_midi_key_maximum = 127.0;
constexpr double independent_key_norm_scale = 2.0;
constexpr double independent_key_norm_center = 1.0;
constexpr double independent_phase_period = 4294967296.0;
constexpr double independent_native_rate_hz = 168000000.0 / 3997.0;
constexpr double independent_triangle_half_cycle = 0.5;
constexpr double independent_triangle_slope = 4.0;
constexpr double independent_cutoff_relative_tolerance = 0.0001;

struct Fixture {
    Controls controls{};
    AcidTimbre timbre{};
    AcidVoice voice{};
    AcidScratch scratch{};

    Fixture() {
        const auto initial = controls.view();
        assert(AcidEngine::operations.initialize_timbre(&timbre, initial, nullptr) ==
               EngineOpStatus::applied);
        prepare(0);
        assert(AcidEngine::operations.initialize_voice(&voice, &timbre, {1, 1, 0},
            {block_frames, 0, 0}, nullptr) == EngineOpStatus::applied);
    }

    PreparedControls prepare(uint32_t frame_start, float bend = normalized_pitch_bend_center) {
        auto input = controls.view(bend);
        input.block = {block_frames, 0, frame_start};
        assert(AcidEngine::operations.prepare_block(&timbre, input, block_frames, nullptr) ==
               EngineOpStatus::applied);
        controls.commit();
        return input;
    }

    void action(const EngineNoteAction& value, uint16_t offset = 0, uint32_t frame_start = 0) {
        if (value.kind == EngineActionKind::note_on || value.step_kind == StepKind::note)
            AcidEngine::operations.set_accent_latch(&timbre, (value.flags & accent) != 0);
        assert(AcidEngine::operations.apply_note_action(&voice, &timbre, value,
            {block_frames, offset, frame_start}, nullptr) == EngineOpStatus::applied);
    }

    void render(uint32_t frame_start, uint16_t offset = 0, uint16_t count = block_frames) {
        const float* output = render_to(frame_start, offset, count);
        assert(output != nullptr);
        for (uint16_t frame = 0; frame < count; ++frame)
            assert(std::isfinite(output[frame]));
    }

    const float* render_to(uint32_t frame_start, uint16_t offset, uint16_t count) {
        const float* output = AcidEngine::operations.render_voice_block(&voice, &timbre, count,
            {block_frames, offset, frame_start}, &scratch);
        assert(!voice.faulted);
        return output;
    }
};

EngineNoteAction native_note(uint8_t key, uint8_t flags = 0) {
    return {1, EngineActionKind::step, StepKind::note,
            SharedPitchService::from_key(key), NoteVelocity(100), flags, 0};
}

EngineNoteAction native_rest() {
    return {1, EngineActionKind::step, StepKind::rest, {}, NoteVelocity{}, 0, 0};
}

EngineNoteAction native_tie() {
    return {1, EngineActionKind::step, StepKind::tie, {}, NoteVelocity{}, 0, 0};
}

double independent_key_norm(uint8_t key) {
    return independent_key_norm_scale * static_cast<double>(key) /
        independent_midi_key_maximum - independent_key_norm_center;
}

double independent_triangle_value(double phase) {
    return 1.0 - independent_triangle_slope * std::fabs(phase - independent_triangle_half_cycle);
}

double independent_contour_cutoff_hz(double authored_cutoff, double track, uint8_t key,
    double filter_amount, double filter_envelope, bool accented, double accent_amount,
    double lfo_depth, double lfo_phase) {
    double composition = authored_cutoff + track * independent_key_norm(key) +
        filter_amount * filter_envelope + lfo_depth * independent_triangle_value(lfo_phase);
    if (accented) composition += accent_amount * filter_envelope;
    if (composition < 0) composition = 0;
    if (composition > 1) composition = 1;
    return independent_filter_cutoff_minimum_hz *
        std::pow(independent_filter_cutoff_maximum_hz / independent_filter_cutoff_minimum_hz,
                 composition);
}

uint16_t acid_parameter_slot(uint32_t parameter) {
    const auto* layout = generated_parameter_layout_for_engine(EngineId::acid);
    for (uint16_t slot = 0; slot < layout->count; ++slot) {
        if (layout->parameters[slot] == &slate_parameters[parameter]) return slot;
    }
    assert(false);
    return layout->count;
}

bool same_envelope(const EnvelopeState& left, const EnvelopeState& right) {
    return left.value == right.value && left.start == right.start && left.target == right.target &&
        left.timing.samples == right.timing.samples && left.timing.reciprocal == right.timing.reciprocal &&
        left.elapsed == right.elapsed && left.stage == right.stage;
}

SLATE_TEST(accent_retarget_and_release_ramp) {
    Fixture fixture;
    fixture.action(note(60));
    assert(!fixture.timbre.accented);
    fixture.render(0);

    auto input = fixture.prepare(block_frames);
    fixture.action(note(64, gate_continuous | accent), 0, block_frames);
    assert(fixture.timbre.accented);
    assert(input.sound->accent_gain > 1);
    assert(fixture.timbre.amp_gain.ramp.target == acid_amp_unity_gain * input.sound->accent_gain);
    fixture.render(block_frames);
    assert(fixture.timbre.amp_gain.remaining == 0);

    fixture.prepare(block_frames * 2);
    fixture.action(note(67, gate_continuous), 0, block_frames * 2);
    assert(!fixture.timbre.accented);
    assert(fixture.timbre.amp_gain.ramp.previous ==
        acid_amp_unity_gain * fixture.controls.active_sound().accent_gain);
    assert(fixture.timbre.amp_gain.ramp.target == acid_amp_unity_gain);
    assert(fixture.timbre.amp_gain.remaining == block_frames);
    fixture.render(block_frames * 2);
    assert(fixture.timbre.amp_gain.ramp.target == acid_amp_unity_gain);
    assert(fixture.timbre.amp_gain.remaining == 0);

    Fixture neutral;
    neutral.controls.values[SLATE_ENGINE_PARAMETER_ACID_ACCENT_LEVEL].continuous = 0;
    ++neutral.controls.generation;
    neutral.prepare(block_frames);
    neutral.action(note(60, accent), 0, block_frames);
    assert(neutral.timbre.accented);
    assert(neutral.timbre.amp_gain.ramp.previous == acid_amp_unity_gain);
    assert(neutral.timbre.amp_gain.ramp.target == acid_amp_unity_gain);
    neutral.render(block_frames);

    neutral.prepare(block_frames * 2);
    neutral.action(release(), 0, block_frames * 2);
    neutral.render(block_frames * 2);
    neutral.controls.values[SLATE_ENGINE_PARAMETER_ACID_ACCENT_LEVEL].continuous = 12;
    ++neutral.controls.generation;
    neutral.prepare(block_frames * 3);
    assert(!neutral.timbre.pitch.gate() && neutral.timbre.accented);
    assert(neutral.timbre.amp_gain.ramp.previous == acid_amp_unity_gain);
    assert(neutral.controls.active_sound().accent_gain > 3.98f && neutral.controls.active_sound().accent_gain < 3.99f);
    assert(neutral.timbre.amp_gain.ramp.target ==
        acid_amp_unity_gain * neutral.controls.active_sound().accent_gain);
    assert(neutral.timbre.amp_gain.remaining == block_frames);
}

SLATE_TEST(accent_retarget_preserves_attained_gain) {
    Fixture fixture;
    constexpr uint16_t accent_frame = 9;
    constexpr uint16_t accent_frames = block_frames - accent_frame;
    fixture.action(note(60, 0, 99));
    fixture.render(0, 0, accent_frame);

    fixture.action(note(64, gate_continuous | accent), accent_frame, 0);
    const float accented_gain = acid_amp_unity_gain * fixture.controls.active_sound().accent_gain;
    assert(fixture.timbre.amp_gain.remaining == block_frames);
    assert(fixture.timbre.amp_gain.ramp.previous == acid_amp_unity_gain);
    assert(fixture.timbre.amp_gain.ramp.target == accented_gain);

    fixture.render(0, accent_frame, accent_frames);
    assert(fixture.timbre.amp_gain.remaining == accent_frame);
    const float attained_gain = fixture.timbre.amp_gain.ramp.value(accent_frames - 1, block_frames);
    fixture.prepare(block_frames);
    fixture.action(note(67, gate_continuous, 99), 0, block_frames);
    assert(!fixture.timbre.accented);
    assert(fixture.timbre.amp_gain.ramp.previous == attained_gain);
    assert(fixture.timbre.amp_gain.ramp.target == acid_amp_unity_gain);
    assert(fixture.timbre.amp_gain.remaining == block_frames);
}

float native_accent_filter_cutoff(float amount) {
    Fixture fixture;
    const auto set = [&](uint32_t parameter, float value) {
        fixture.controls.values[acid_parameter_slot(parameter)].continuous = value;
    };
    set(SLATE_PARAMETER_ACCENT_FILTER, amount);
    set(SLATE_PARAMETER_ENV_FILTER_ATTACK_DURATION, 0);
    set(SLATE_PARAMETER_ENV_FILTER_DECAY_DURATION, 0);
    set(SLATE_PARAMETER_ENV_FILTER_SUSTAIN_RAMP_TARGET, 1);
    set(SLATE_PARAMETER_ENV_FILTER_AMOUNT, 0);
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, .25f);
    set(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, 0);
    ++fixture.controls.generation;
    (void)fixture.prepare(0);
    fixture.action(native_note(60, accent));
    assert(fixture.timbre.accented);
    assert(fixture.timbre.amp_gain.ramp.target == acid_amp_unity_gain * fixture.controls.active_sound().accent_gain);
    fixture.render(0);
    assert(fixture.timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER].value == 1);
    return fixture.timbre.lowpass.cutoff_hz();
}

SLATE_TEST(native_acid_semantics_accent_and_slide) {
    const float neutral_cutoff = native_accent_filter_cutoff(0);
    const float accented_cutoff = native_accent_filter_cutoff(1);
    assert(accented_cutoff > neutral_cutoff);
    assert(accented_cutoff == independent_filter_cutoff_maximum_hz);

    Fixture fixture;
    fixture.controls.values[acid_parameter_slot(SLATE_PARAMETER_ACCENT_FILTER)].continuous = 1;
    fixture.controls.values[acid_parameter_slot(SLATE_PARAMETER_ENV_FILTER_ATTACK_DURATION)].continuous = 0;
    fixture.controls.values[acid_parameter_slot(SLATE_PARAMETER_ENV_FILTER_DECAY_DURATION)].continuous = 0;
    fixture.controls.values[acid_parameter_slot(SLATE_PARAMETER_ENV_FILTER_SUSTAIN_RAMP_TARGET)].continuous = 1;
    fixture.controls.values[acid_parameter_slot(SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME)].continuous = .1f;
    ++fixture.controls.generation;
    (void)fixture.prepare(0);
    fixture.action(native_note(60, accent));
    fixture.render(0);
    assert(fixture.timbre.accented && fixture.timbre.pitch.gate());

    (void)fixture.prepare(block_frames);
    const auto filter_envelope = fixture.timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER];
    fixture.action(native_tie(), 0, block_frames);
    assert(fixture.timbre.accented && fixture.timbre.pitch.gate());
    assert(same_envelope(filter_envelope, fixture.timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER]));
    fixture.render(block_frames);

    (void)fixture.prepare(block_frames * 2);
    fixture.action(native_rest(), 0, block_frames * 2);
    assert(fixture.timbre.accented && !fixture.timbre.pitch.gate());
    assert(fixture.timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP].stage == EnvelopeStage::release);
    fixture.render(block_frames * 2);
    assert(AcidEngine::operations.reset_voice(&fixture.voice, &fixture.timbre, nullptr) ==
           EngineOpStatus::applied);
    assert(!fixture.timbre.accented &&
           fixture.timbre.amp_gain.ramp.target == acid_amp_unity_gain);

    Fixture trace;
    trace.controls.values[acid_parameter_slot(SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME)].continuous = .1f;
    ++trace.controls.generation;
    (void)trace.prepare(0);
    trace.action(native_note(60));
    trace.render(0);

    (void)trace.prepare(block_frames);
    trace.action(native_note(72, gate_continuous), 0, block_frames);
    assert(trace.timbre.pitch.key_norm() == SharedPitchService::from_key(72).key_norm &&
           !trace.timbre.pitch.sliding());
    trace.render(block_frames);

    (void)trace.prepare(block_frames * 2);
    trace.action(native_note(84, static_cast<uint8_t>(gate_continuous | slide)), 0, block_frames * 2);
    assert(trace.timbre.pitch.sliding());
    trace.render(block_frames * 2, 0, 8);
    const auto remaining = trace.timbre.pitch.remaining_frames();
    trace.action(native_note(84, static_cast<uint8_t>(gate_continuous | slide)), 8,
                   block_frames * 2);
    assert(trace.timbre.pitch.remaining_frames() == remaining);
    trace.action(native_tie(), 8, block_frames * 2);
    assert(trace.timbre.pitch.gate() && trace.timbre.pitch.sliding() &&
           trace.timbre.pitch.remaining_frames() == remaining);
    trace.render(block_frames * 2, 8, static_cast<uint16_t>(block_frames - 8));
    (void)trace.prepare(block_frames * 3);
    trace.action(native_note(60, gate_continuous), 0, block_frames * 3);
    assert(!trace.timbre.pitch.sliding() &&
           trace.timbre.pitch.key_norm() == SharedPitchService::from_key(60).key_norm);
}

float factory_peak(uint8_t key, uint8_t velocity) {
    Fixture fixture;
    fixture.action(note(key, 0, velocity));
    assert(fixture.controls.active_sound().timbre_level.amplitude == 1.0f);
    float peak = 0;
    for (uint32_t block = 0; block < 64; ++block) {
        if (block != 0) (void)fixture.prepare(block * block_frames);
        const float* output = AcidEngine::operations.render_voice_block(&fixture.voice, &fixture.timbre,
            block_frames, {block_frames, 0, block * block_frames}, &fixture.scratch);
        assert(output != nullptr);
        for (uint16_t frame = 0; frame < block_frames; ++frame) {
            assert(std::isfinite(output[frame]));
            const float scaled = std::fabs(output[frame] * fixture.controls.active_sound().timbre_level.amplitude);
            if (scaled > peak) peak = scaled;
        }
    }
    return peak;
}

SLATE_TEST(factory_peak_bound) {
    float peak = 0;
    for (const uint8_t key : {36, 60, 84, 108}) {
        for (const uint8_t velocity : {99, 100, 127}) {
            const float measured = factory_peak(key, velocity);
            if (measured > peak) peak = measured;
        }
    }
    std::fprintf(stderr, "Acid factory peak %.6f at source calibration gain %.2f\n",
                 peak, acid_source_calibration_gain);
    assert(peak <= 0.5f);
}

SLATE_TEST(silent_phase_reentry) {
    Fixture fixture;
    assert(AcidEngine::operations.reset_voice(&fixture.voice, &fixture.timbre, nullptr) ==
           EngineOpStatus::applied);
    const uint64_t first_block_start = UINT32_MAX - block_frames / 2;
    (void)fixture.prepare(static_cast<uint32_t>(first_block_start));
    assert(AcidEngine::operations.initialize_voice(&fixture.voice, &fixture.timbre, {2, 1, 0},
        {block_frames, 0, static_cast<uint32_t>(first_block_start)}, nullptr) == EngineOpStatus::applied);
    fixture.action(note(60, 0, 99));
    fixture.render(static_cast<uint32_t>(first_block_start));

    const uint32_t increment = fixture.timbre.phase_increment;
    const uint32_t phase_at_retire = fixture.timbre.phase;
    assert(AcidEngine::operations.reset_voice(&fixture.voice, &fixture.timbre, nullptr) ==
           EngineOpStatus::applied);
    const uint64_t last_audio_frame = first_block_start + block_frames;
    const uint64_t silent_frames = UINT32_MAX / 2 + block_frames * 4;
    const uint64_t reentry_start = last_audio_frame + silent_frames;
    auto prepared = fixture.prepare(static_cast<uint32_t>(reentry_start));
    const uint16_t offset = 17;
    assert(AcidEngine::operations.initialize_voice(&fixture.voice, &fixture.timbre, {2, 1, 0},
        {block_frames, offset, static_cast<uint32_t>(reentry_start)}, nullptr) == EngineOpStatus::applied);
    const uint32_t expected_phase = static_cast<uint32_t>(static_cast<uint64_t>(phase_at_retire) +
        static_cast<uint64_t>(increment) * (silent_frames + offset));
    assert(fixture.timbre.phase == expected_phase);
    assert(AcidEngine::operations.apply_note_action(&fixture.voice, &fixture.timbre, note(67),
        {block_frames, offset, static_cast<uint32_t>(reentry_start)}, nullptr) == EngineOpStatus::applied);
    const uint16_t rendered = static_cast<uint16_t>(block_frames - offset);
    const float* output = AcidEngine::operations.render_voice_block(&fixture.voice, &fixture.timbre, rendered,
        {block_frames, offset, static_cast<uint32_t>(reentry_start)}, &fixture.scratch);
    assert(!fixture.voice.faulted);
    assert(output != nullptr);
    assert(fixture.timbre.phase == expected_phase + fixture.timbre.pitch.increment() * rendered);
    assert(prepared.sound == fixture.timbre.sound);
}

SLATE_TEST(connected_note_preserves_envelopes_and_contour) {
    Fixture fixture;
    const float authored_cutoff = 0.45f;
    const float track = 0.4f;
    const float filter_amount = 0.3f;
    const float accent_amount = 0.55f;
    const float lfo_depth = 0.2f;
    const float slow_attack_seconds = 0.5f;
    const float lfo_rate_hz = 8.0f;
    constexpr uint8_t first_key = 100;
    constexpr uint8_t connected_key = 108;
    const auto set_continuous = [&](uint32_t parameter, float value) {
        fixture.controls.values[acid_parameter_slot(parameter)].continuous = value;
    };
    const auto set_discrete = [&](uint32_t parameter, int32_t value) {
        fixture.controls.values[acid_parameter_slot(parameter)].discrete = value;
    };
    set_continuous(SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME, 0);
    set_continuous(SLATE_PARAMETER_ACCENT_FILTER, accent_amount);
    set_discrete(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE, SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_L1);
    set_discrete(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION, SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_LP_CUTOFF);
    set_continuous(SLATE_PARAMETER_MOD_ROUTE_01_DEPTH, lfo_depth);
    set_continuous(SLATE_PARAMETER_MOD_LFO_1_RATE, lfo_rate_hz);
    set_continuous(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION, slow_attack_seconds);
    set_continuous(SLATE_PARAMETER_ENV_FILTER_ATTACK_DURATION, slow_attack_seconds);
    set_continuous(SLATE_PARAMETER_ENV_FILTER_AMOUNT, filter_amount);
    set_continuous(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_CUTOFF, authored_cutoff);
    set_continuous(SLATE_PARAMETER_FILTER_SYNTHESIS_LOWPASS_TRACK, track);
    assert(compile_modulation_program(EngineId::acid, fixture.controls.modulation.layout,
                                      fixture.controls.values, fixture.controls.modulation));
    ++fixture.controls.generation;

    (void)fixture.prepare(0);
    fixture.action(note(first_key));
    const float first_filter_envelope = fixture.timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER].value;
    fixture.render(0);
    assert(fixture.timbre.lowpass.ready());
    const double first_expected = independent_contour_cutoff_hz(authored_cutoff, track, first_key,
        filter_amount, first_filter_envelope, false, accent_amount, lfo_depth, 0);
    assert(std::fabs(fixture.timbre.lowpass.cutoff_hz() - first_expected) <=
        independent_cutoff_relative_tolerance * first_expected);

    auto& amp = fixture.timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP];
    auto& filter = fixture.timbre.envelopes[SLATE_ENVELOPE_ROLE_FILTER];
    assert(amp.stage == EnvelopeStage::attack && filter.stage == EnvelopeStage::attack);
    const EnvelopeState amp_before = amp;
    const EnvelopeState filter_before = filter;
    const float filter_value = filter.value;
    (void)fixture.prepare(block_frames);
    fixture.action(note(connected_key, gate_continuous | accent), 0, block_frames);
    assert(same_envelope(amp, amp_before));
    assert(same_envelope(filter, filter_before));
    fixture.render(block_frames);
    const double connected_expected = independent_contour_cutoff_hz(authored_cutoff, track,
        connected_key, filter_amount, filter_value, true, accent_amount, lfo_depth,
        lfo_rate_hz * static_cast<double>(block_frames) / independent_native_rate_hz);
    assert(std::fabs(fixture.timbre.lowpass.cutoff_hz() - connected_expected) <=
        independent_cutoff_relative_tolerance * connected_expected);
}

SLATE_TEST(late_note_captures_attack_from_incoming_velocity) {
    Fixture fixture;
    auto& controls = fixture.controls;
    constexpr float base_seconds = 0.01f;
    constexpr float depth = 0.02f;
    constexpr float attack_range_seconds = 16;
    controls.values[acid_parameter_slot(SLATE_PARAMETER_ENV_AMP_ATTACK_DURATION)].continuous = base_seconds;
    controls.values[acid_parameter_slot(SLATE_PARAMETER_MOD_ROUTE_01_SOURCE)].discrete =
        SLATE_PARAMETER_MOD_ROUTE_01_SOURCE_VEL;
    controls.values[acid_parameter_slot(SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION)].discrete =
        SLATE_PARAMETER_MOD_ROUTE_01_DESTINATION_AMP_ATK;
    controls.values[acid_parameter_slot(SLATE_PARAMETER_MOD_ROUTE_01_DEPTH)].continuous = depth;
    assert(compile_modulation_program(EngineId::acid, controls.modulation.layout,
                                      controls.values, controls.modulation));
    ++controls.generation;
    fixture.prepare(0);
    constexpr uint16_t onset = 9;
    fixture.render(0, 0, onset);
    fixture.action(note(60, 0, 127), onset);
    const auto& amp = fixture.timbre.envelopes[SLATE_ENVELOPE_ROLE_AMP];
    const auto expected = static_cast<uint32_t>(
        std::ceil(static_cast<double>(base_seconds + depth * attack_range_seconds) * independent_native_rate_hz));
    assert(amp.stage == EnvelopeStage::attack && amp.elapsed == 0 && amp.timing.samples == expected);
    fixture.render(0, onset, block_frames - onset);
    assert(amp.timing.samples == expected);
}

SLATE_TEST(raw_waveforms_and_split_render) {
    assert(raw_bipolar_saw(0.0f) == -1.0f);
    assert(raw_bipolar_saw(0.25f) == -0.5f);
    assert(raw_bipolar_saw(0.5f) == 0.0f);
    assert(raw_bipolar_saw(1.0f) == 1.0f);

    const auto low_shape = acid_saw_square_shape(acid_square_low_anchor_hz);
    const auto mid_shape = acid_saw_square_shape(acid_square_mid_anchor_hz);
    const auto high_shape = acid_saw_square_shape(acid_square_high_anchor_hz);
    assert(std::fabs(low_shape.threshold - acid_square_low_threshold) < 1.0e-6f);
    assert(std::fabs(mid_shape.threshold) < 1.0e-6f);
    assert(std::fabs(high_shape.threshold - acid_square_high_threshold) < 1.0e-6f);
    assert(std::fabs(low_shape.reciprocal_transition_width -
        acid_square_low_reciprocal_transition_width) < 1.0e-6f);
    assert(std::fabs(mid_shape.reciprocal_transition_width -
        acid_square_mid_reciprocal_transition_width) < 1.0e-6f);
    assert(std::fabs(high_shape.reciprocal_transition_width -
        acid_square_high_reciprocal_transition_width) < 1.0e-6f);

    const float zero_saw = raw_bipolar_saw(0.5f);
    assert(std::fabs(raw_acid_saw_derived_square(zero_saw, low_shape) - 0.6f) < 1.0e-6f);
    assert(std::fabs(raw_acid_saw_derived_square(zero_saw, mid_shape)) < 1.0e-6f);
    assert(std::fabs(raw_acid_saw_derived_square(zero_saw, high_shape) + 0.5f) < 1.0e-6f);

    constexpr uint32_t independent_waveform_samples = 4096;
    constexpr double independent_waveform_mean_tolerance = 0.001;
    const AcidSawSquareShape shapes[] = {low_shape, mid_shape, high_shape};
    float peaks[3]{};
    double rms[3]{};
    for (uint8_t shape_index = 0; shape_index < 3; ++shape_index) {
        const auto& shape = shapes[shape_index];
        double mean = 0;
        float maximum = oscillator_bipolar_negative;
        double square_sum = 0;
        for (uint32_t index = 0; index < independent_waveform_samples; ++index) {
            const auto phase = static_cast<uint32_t>(
                static_cast<uint64_t>(index) * oscillator_phase_period /
                independent_waveform_samples);
            const float saw = raw_bipolar_saw(static_cast<float>(phase) * oscillator_phase_to_cycles);
            const float sample = raw_acid_saw_derived_square(saw, shape);
            mean += sample;
            square_sum += static_cast<double>(sample) * sample;
            if (sample > maximum) maximum = sample;
        }
        mean /= independent_waveform_samples;
        rms[shape_index] = std::sqrt(square_sum / independent_waveform_samples);
        peaks[shape_index] = maximum;
        assert(std::fabs(mean) < independent_waveform_mean_tolerance);
        assert(std::isfinite(rms[shape_index]) && std::isfinite(maximum));
    }
    assert(peaks[0] < peaks[1] && peaks[1] < peaks[2]);
    assert(rms[0] < rms[1] && rms[2] < rms[1]);

    const auto before_mid = acid_saw_square_shape(acid_square_mid_anchor_hz - 0.1f);
    const auto after_mid = acid_saw_square_shape(acid_square_mid_anchor_hz + 0.1f);
    assert(std::fabs(before_mid.threshold - after_mid.threshold) < 0.001f);
    assert(std::fabs(before_mid.reciprocal_transition_width -
        after_mid.reciprocal_transition_width) < 0.001f);

    Fixture whole;
    Fixture split;
    for (auto* fixture : {&whole, &split}) fixture->action(note(60, 0, 99));
    const float* whole_output = whole.render_to(0, 0, block_frames);
    constexpr uint16_t first_span = 17;
    float split_output[block_frames]{};
    const float* first = split.render_to(0, 0, first_span);
    std::copy(first, first + first_span, split_output);
    const float* second = split.render_to(0, first_span,
        static_cast<uint16_t>(block_frames - first_span));
    std::copy(second, second + block_frames - first_span, split_output + first_span);
    for (uint16_t frame = 0; frame < block_frames; ++frame)
        assert(std::fabs(whole_output[frame] - split_output[frame]) < 1.0e-6f);

    Fixture transition;
    transition.action(note(60, 0, 99));
    transition.render(0);
    transition.controls.values[SLATE_ENGINE_PARAMETER_ACID_ENGINE_ACID_OSC_WAVEFORM].discrete =
        SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SQUARE;
    ++transition.controls.generation;
    transition.prepare(block_frames);
    assert(transition.timbre.waveform_transition);
    transition.render(block_frames);
}

/* A Slide across many built-in row bounds: every span's row covers the current and target increments
 * and splitting each block leaves both the output and the row state unchanged. */
SLATE_TEST(saw_rows_follow_slide_and_split) {
    constexpr uint8_t low_key = 36;
    constexpr uint8_t high_key = 96;
    constexpr float slide_seconds = 0.05f;
    constexpr uint32_t slide_blocks = 120;
    constexpr uint16_t first_span = 17;
    constexpr uint8_t minimum_rows_crossed = 6;
    constexpr uint8_t rows_for_upward_slide = 2;
    for (const bool square : {false, true}) {
        for (const bool upward : {true, false}) {
            Fixture whole;
            Fixture split;
            for (auto* fixture : {&whole, &split}) {
                const auto slot = acid_parameter_slot(SLATE_PARAMETER_ENGINE_ACID_SLIDE_TIME);
                fixture->controls.values[slot].continuous = slide_seconds;
                if (square)
                    fixture->controls.values[SLATE_ENGINE_PARAMETER_ACID_ENGINE_ACID_OSC_WAVEFORM].discrete =
                        SLATE_PARAMETER_ENGINE_ACID_OSC_WAVEFORM_SQUARE;
                ++fixture->controls.generation;
                (void)fixture->prepare(0);
                fixture->action(native_note(upward ? low_key : high_key));
            }
            bool seen[builtin_saw_row_count]{};
            bool faded = false;
            for (uint32_t block = 0; block < slide_blocks; ++block) {
                const uint32_t start = block * block_frames;
                if (block != 0)
                    for (auto* fixture : {&whole, &split}) (void)fixture->prepare(start);
                if (block == 1)
                    for (auto* fixture : {&whole, &split})
                        fixture->action(native_note(upward ? high_key : low_key,
                                                      static_cast<uint8_t>(gate_continuous | slide)), 0, start);
                const float* whole_output = whole.render_to(start, 0, block_frames);
                float split_output[block_frames]{};
                const float* first = split.render_to(start, 0, first_span);
                std::copy(first, first + first_span, split_output);
                const RowLevel& mid = split.timbre.saw_rows;
                if (mid.fading()) {
                    assert(builtin_saw_row_upper_increment[mid.retiring] >= split.timbre.pitch.increment());
                    faded = true;
                }
                const float* second = split.render_to(start, first_span,
                                                      static_cast<uint16_t>(block_frames - first_span));
                std::copy(second, second + block_frames - first_span, split_output + first_span);
                for (uint16_t frame = 0; frame < block_frames; ++frame)
                    assert(std::fabs(whole_output[frame] - split_output[frame]) < 1.0e-6f);
                const RowLevel& rows = whole.timbre.saw_rows;
                assert(std::memcmp(&rows, &split.timbre.saw_rows, sizeof(RowLevel)) == 0);
                assert(rows.current < builtin_saw_row_count);
                assert(builtin_saw_row_upper_increment[rows.current] >= whole.timbre.pitch.increment());
                assert(builtin_saw_row_upper_increment[rows.current] >= whole.timbre.pitch.target_increment());
                seen[rows.current] = true;
            }
            uint8_t crossed = 0;
            for (const bool row_seen : seen) crossed += row_seen;
            /* Upward, the target bounds the whole slide: one drop to its safe row, no fade. Downward,
             * richer rows return one fade at a time. */
            if (upward) assert(crossed == rows_for_upward_slide && !faded);
            else assert(crossed >= minimum_rows_crossed && faded);
        }
    }
}
}
