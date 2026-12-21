/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <utility>
#include "acid_square_waveform.h"
#include "fm_source.h"
#include "noise_generator.h"
#include "operator_envelope.h"
#include "oscillator_waveforms.h"
#include "parameters.h"

namespace {
using namespace slate;

constexpr float sine_tolerance = 1.0e-5f;
constexpr uint32_t sine_probe_count = 4096;
constexpr float two_pi = 6.28318531f;
constexpr float level_tolerance = 1.0e-6f;
constexpr uint16_t block = SLATE_AUDIO_BLOCK_FRAMES;
constexpr uint8_t serial_algorithm = SLATE_PARAMETER_ENGINE_FM_ALGORITHM_SERIAL;
constexpr uint8_t additive_algorithm = SLATE_PARAMETER_ENGINE_FM_ALGORITHM_ADDITIVE;
constexpr uint8_t inner_loop_algorithm = SLATE_PARAMETER_ENGINE_FM_ALGORITHM_INNER_LOOP;
constexpr uint8_t full_loop_algorithm = SLATE_PARAMETER_ENGINE_FM_ALGORITHM_FULL_LOOP;
constexpr uint8_t split_algorithms[] = {
    serial_algorithm, SLATE_PARAMETER_ENGINE_FM_ALGORITHM_MUTUAL, inner_loop_algorithm, full_loop_algorithm,
    SLATE_PARAMETER_ENGINE_FM_ALGORITHM_DUAL_MUTUAL, SLATE_PARAMETER_ENGINE_FM_ALGORITHM_CASCADE,
    SLATE_PARAMETER_ENGINE_FM_ALGORITHM_LOOP_FORK, SLATE_PARAMETER_ENGINE_FM_ALGORITHM_LOOP_MERGE,
    SLATE_PARAMETER_ENGINE_FM_ALGORITHM_TRIO_DRIVE};

constexpr std::pair<uint8_t, uint8_t> twins[] = {
    {SLATE_PARAMETER_ENGINE_FM_ALGORITHM_MUTUAL, serial_algorithm},
    {inner_loop_algorithm, serial_algorithm},
    {full_loop_algorithm, serial_algorithm},
    {SLATE_PARAMETER_ENGINE_FM_ALGORITHM_DUAL_MUTUAL, SLATE_PARAMETER_ENGINE_FM_ALGORITHM_PAIRS},
    {SLATE_PARAMETER_ENGINE_FM_ALGORITHM_CASCADE, serial_algorithm},
    {SLATE_PARAMETER_ENGINE_FM_ALGORITHM_LOOP_FORK, SLATE_PARAMETER_ENGINE_FM_ALGORITHM_SECOND_FORK},
    {SLATE_PARAMETER_ENGINE_FM_ALGORITHM_LOOP_MERGE, SLATE_PARAMETER_ENGINE_FM_ALGORITHM_SHORTCUT},
    {SLATE_PARAMETER_ENGINE_FM_ALGORITHM_TRIO_DRIVE, SLATE_PARAMETER_ENGINE_FM_ALGORITHM_MULTI_BYPASS},
};

void set_returns(FmSourceValues& values, float depth) {
    for (const auto& route : fm_route_fields)
        if (fm_algorithms[values.algorithm].delayed[route.source] & (1u << route.destination))
            values.routes[route.source][route.destination] = depth;
}
constexpr uint8_t carrier = fm_operator_count - 1;
/* A 440 Hz increment in unscaled phase-word units. */
constexpr float root_increment = 440.0f / audio_native_rate_hz * static_cast<float>(oscillator_phase_period);
constexpr uint32_t long_run_blocks = 2000;
constexpr float pulse_half = 0.5f;
/* Frames per cycle of the waveform probes; a power of two so every probe phase is exact. */
constexpr uint32_t probe_cycle_frames = 256;
constexpr float probe_mean_tolerance = 2.0e-3f;

float distance(uint32_t a, uint32_t b) {
    return static_cast<float>(static_cast<int32_t>(a - b));
}

SLATE_TEST(sine_matches_reference) {
    float worst = 0;
    for (uint32_t step = 0; step < sine_probe_count; ++step) {
        const uint32_t word = static_cast<uint32_t>(static_cast<uint64_t>(step) * oscillator_phase_period /
                                                    sine_probe_count);
        const float expected = std::sin(two_pi * static_cast<float>(step) / static_cast<float>(sine_probe_count));
        worst = std::fmax(worst, std::fabs(oscillator_sine_word(word) - expected));
    }
    assert(worst < sine_tolerance);
}

OperatorEnvelopeControls envelope_controls() {
    OperatorEnvelopeControls controls{};
    controls.samples[operator_envelope_attack] = 100;
    controls.samples[operator_envelope_decay] = 50;
    controls.samples[operator_envelope_sustain] = 0;
    controls.samples[operator_envelope_release] = 200;
    controls.levels[operator_envelope_attack] = 1.0f;
    controls.levels[operator_envelope_decay] = 0.5f;
    controls.levels[operator_envelope_sustain] = 0.25f;
    controls.levels[operator_envelope_release] = 0;
    return controls;
}

SLATE_TEST(envelope_follows_breakpoints) {
    const auto controls = envelope_controls();
    OperatorEnvelope envelope{};
    assert(envelope.advance(controls, block) == 0 && envelope.stage() == OperatorEnvelope::Stage::idle);
    envelope.trigger();
    assert(std::fabs(envelope.advance(controls, 50) - 0.5f) < level_tolerance);
    assert(std::fabs(envelope.advance(controls, 50) - 1.0f) < level_tolerance);
    assert(std::fabs(envelope.advance(controls, 25) - 0.75f) < level_tolerance);
    assert(std::fabs(envelope.advance(controls, 25) - 0.25f) < level_tolerance);
    assert(envelope.stage() == OperatorEnvelope::Stage::hold);
    auto modified = controls;
    modified.levels[operator_envelope_sustain] = 0.4f;
    assert(envelope.advance(modified, block) == 0.4f);
    envelope.release();
    assert(std::fabs(envelope.advance(modified, 100) - 0.2f) < level_tolerance);
    envelope.trigger();
    assert(envelope.stage() == OperatorEnvelope::Stage::quick_release);
    assert(envelope.advance(modified, operator_envelope_quick_release_samples) == 0);
    assert(envelope.stage() == OperatorEnvelope::Stage::attack);
    assert(envelope.advance(modified, 1000) == 0.4f);
    envelope.release();
    assert(envelope.advance(modified, 1000) == 0 && envelope.stage() == OperatorEnvelope::Stage::idle);
}

SLATE_TEST(shapes_span_unit_progress) {
    for (uint8_t shape = 0; shape < envelope_shape_count; ++shape) {
        assert(envelope_shape_value(shape, 0) == 0);
        assert(std::fabs(envelope_shape_value(shape, 1) - 1) < level_tolerance);
        assert(std::fabs(envelope_shape_value(shape, 2) - 1) < level_tolerance);
    }
    assert(std::fabs(envelope_shape_value(0, 0.3f) - 0.3f) < level_tolerance);
}

FmSourceValues sine_values(uint8_t algorithm) {
    FmSourceValues values{};
    values.algorithm = algorithm;
    for (auto& op : values.operators) op = {1.0f, 0, pulse_half, static_cast<uint8_t>(FmWaveform::sine)};
    values.operators[carrier].level = 1.0f;
    return values;
}

struct Render {
    FmSource source{};
    FmSourceScratch scratch{};
    float root[block]{};
    float output[block]{};
    FmOperatorSpan envelopes[fm_operator_count]{};
    /* Every operator reads the shared root lane unless a test points it elsewhere. */
    const float* roots[fm_operator_count]{};
    bool decide = true;
    Render() {
        for (auto& value : root) value = root_increment;
        for (auto& envelope : envelopes) envelope = {1.0f, 1.0f, static_cast<uint32_t>(root_increment), nullptr};
        for (auto& lane : roots) lane = root;
    }
    Render(const Render& other) : source(other.source), scratch(other.scratch) {
        for (uint16_t frame = 0; frame < block; ++frame) {
            root[frame] = other.root[frame];
            output[frame] = other.output[frame];
        }
        for (uint8_t op = 0; op < fm_operator_count; ++op) {
            envelopes[op] = other.envelopes[op];
            roots[op] = other.roots[op] == other.root ? root : other.roots[op];
        }
    }
    bool run(const FmSourceValues& values, uint16_t frames = block) {
        return source.render(values, envelopes, roots, decide, frames, output, scratch);
    }
};

SLATE_TEST(carrier_alone_is_a_sine) {
    Render render;
    assert(render.run(sine_values(serial_algorithm)));
    uint32_t phase = 0;
    for (uint16_t frame = 0; frame < block; ++frame) {
        phase += static_cast<uint32_t>(root_increment);
        assert(std::fabs(render.output[frame] - oscillator_sine_word(phase)) < sine_tolerance);
    }
}

SLATE_TEST(modulation_reverses_phase) {
    Render render;
    auto values = sine_values(serial_algorithm);
    values.routes[carrier - 1][carrier] = fm_maximum_index;
    bool backward = false;
    for (uint32_t step = 0; step < block * block; ++step) {
        const uint32_t before = render.source.phase(carrier);
        assert(render.run(values, 1));
        const float moved = distance(render.source.phase(carrier), before);
        assert(std::fabs(moved) <= static_cast<float>(oscillator_maximum_signed_increment));
        backward = backward || moved < 0;
    }
    assert(backward);
}

SLATE_TEST(silent_modulator_still_modulates) {
    Render plain;
    Render modulated;
    auto values = sine_values(serial_algorithm);
    assert(plain.run(values));
    values.routes[carrier - 1][carrier] = 1.0f;
    assert(values.operators[carrier - 1].level == 0);
    modulated.run(values);
    assert(modulated.run(values) && plain.run(sine_values(serial_algorithm)));
    float difference = 0;
    for (uint16_t frame = 0; frame < block; ++frame)
        difference += std::fabs(plain.output[frame] - modulated.output[frame]);
    assert(difference > level_tolerance);
}

SLATE_TEST(feedback_stays_finite) {
    for (float feedback : {fm_maximum_index, -fm_maximum_index}) {
        Render render;
        auto values = sine_values(additive_algorithm);
        values.operators[values.feedback_operator].level = 1.0f;
        values.feedback = feedback;
        for (uint32_t step = 0; step < long_run_blocks; ++step) {
            assert(render.run(values));
            for (float sample : render.output) assert(std::isfinite(sample) && std::fabs(sample) <= fm_operator_count);
        }
    }
}

SLATE_TEST(silent_envelopes_skip_operators) {
    Render render;
    for (auto& envelope : render.envelopes) envelope.envelope_from = envelope.envelope_to = 0;
    auto values = sine_values(serial_algorithm);
    assert(render.run(values));
    for (float sample : render.output) assert(sample == 0);
    for (uint8_t op = 0; op < fm_operator_count; ++op) assert(render.source.phase(op) == 0);
}

SLATE_TEST(invalid_values_are_rejected) {
    Render render;
    auto values = sine_values(serial_algorithm);
    assert(valid_fm_source_values(values));
    values.algorithm = fm_algorithm_count;
    assert(!valid_fm_source_values(values));
    values = sine_values(serial_algorithm);
    values.routes[0][1] = fm_maximum_index * 2;
    assert(!valid_fm_source_values(values));
    values = sine_values(serial_algorithm);
    values.operators[0].waveform = fm_waveform_count;
    assert(!valid_fm_source_values(values));
    values = sine_values(serial_algorithm);
    values.feedback_operator = fm_operator_count;
    assert(!valid_fm_source_values(values));
    assert(!render.run(sine_values(serial_algorithm), 0));
}

/* The ACID square offsets its level by the threshold and its duty by the same amount, so the
 * tap stays zero-mean and a modulator carries no DC into the destination frequency. */
SLATE_TEST(acid_square_is_zero_mean) {
    constexpr uint32_t points = 1u << 16;
    constexpr float tolerance = 2.0e-3f;
    for (float hz : {20.0f, 85.0f, 220.0f, 1000.0f, 4000.0f}) {
        const auto shape = acid_saw_square_shape(hz);
        float sum = 0;
        for (uint32_t step = 0; step < points; ++step) {
            const uint32_t phase = static_cast<uint32_t>(static_cast<uint64_t>(step) * oscillator_phase_period / points);
            sum += raw_acid_saw_derived_square(oscillator_bipolar_word(phase) * oscillator_bipolar_span *
                                               oscillator_phase_to_cycles, shape);
        }
        assert(std::fabs(sum / points) < tolerance);
    }
}

/* Without DC on the modulation path the carrier's long-run frequency stays at its nominal value. */
SLATE_TEST(modulated_carrier_keeps_pitch) {
    constexpr uint32_t blocks = 3000;
    constexpr float relative_tolerance = 5.0e-3f;
    for (uint8_t wave = 0; wave < fm_waveform_count; ++wave) {
        Render render;
        auto values = sine_values(serial_algorithm);
        values.operators[carrier - 1].waveform = wave;
        values.routes[carrier - 1][carrier] = 6.0f;
        values.operators[carrier - 1].ratio = 1.5f;
        uint64_t unwrapped = 0;
        for (uint32_t step = 0; step < blocks * block; ++step) {
            const uint32_t before = render.source.phase(carrier);
            assert(render.run(values, 1));
            unwrapped += static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(
                render.source.phase(carrier) - before)) + static_cast<int64_t>(oscillator_phase_period)) -
                oscillator_phase_period;
        }
        const float average = static_cast<float>(unwrapped) / static_cast<float>(blocks * block);
        assert(std::fabs(average / root_increment - 1.0f) < relative_tolerance);
    }
}

struct CycleStatistics {
    float mean;
    float maximum;
    float minimum;
};

/* One carrier cycle of `wave`: the root lane advances a whole cycle over probe_cycle_frames frames. */
CycleStatistics carrier_cycle(FmWaveform wave, float width) {
    Render render;
    for (auto& value : render.root) value = static_cast<float>(oscillator_phase_period / probe_cycle_frames);
    auto values = sine_values(additive_algorithm);
    values.operators[carrier].waveform = static_cast<uint8_t>(wave);
    values.operators[carrier].pulse_width = width;
    CycleStatistics statistics{0, -2.0f, 2.0f};
    for (uint32_t done = 0; done < probe_cycle_frames; done += block) {
        assert(render.run(values));
        for (uint16_t frame = 0; frame < block; ++frame) {
            statistics.mean += render.output[frame] / static_cast<float>(probe_cycle_frames);
            statistics.maximum = std::fmax(statistics.maximum, render.output[frame]);
            statistics.minimum = std::fmin(statistics.minimum, render.output[frame]);
        }
    }
    return statistics;
}

/* Rectified and quantized sines are zero-mean with a unit peak; the pulse stays zero-mean at any width. */
SLATE_TEST(shaped_waveforms_are_zero_mean) {
    for (const auto wave : {FmWaveform::half_sine, FmWaveform::abs_sine, FmWaveform::quant_sine}) {
        const auto cycle = carrier_cycle(wave, pulse_half);
        assert(std::fabs(cycle.mean) < probe_mean_tolerance);
        assert(cycle.maximum <= 1.0f + sine_tolerance && cycle.minimum >= -1.0f - sine_tolerance);
        assert(std::fmax(cycle.maximum, -cycle.minimum) > 1.0f - probe_mean_tolerance);
    }
    /* Widths on the probe's phase grid so the sampled duty equals the requested duty. The band-limited
     * pulse is the Fejér saw difference: zero-mean and within unit peak up to PCM rounding. */
    constexpr float pcm_bound_tolerance = 4.0f / 32767.0f;
    for (const uint32_t high_frames : {16u, 64u, 128u, 192u, 240u}) {
        const auto cycle = carrier_cycle(FmWaveform::pulse, static_cast<float>(high_frames) / probe_cycle_frames);
        assert(std::fabs(cycle.mean) < probe_mean_tolerance);
        assert(std::fmax(cycle.maximum, -cycle.minimum) <= 1.0f + pcm_bound_tolerance);
    }
    /* The default width is a symmetric square approaching unit height. */
    constexpr float square_settle = 0.97f;
    const auto square = carrier_cycle(FmWaveform::pulse, pulse_half);
    assert(square.maximum > square_settle && square.maximum <= 1.0f + pcm_bound_tolerance);
    assert(std::fabs(square.maximum + square.minimum) < probe_mean_tolerance);
    /* The quantized sine visits only multiples of its step. */
    Render render;
    auto values = sine_values(additive_algorithm);
    values.operators[carrier].waveform = static_cast<uint8_t>(FmWaveform::quant_sine);
    for (uint32_t step = 0; step < 16; ++step) {
        assert(render.run(values));
        for (uint16_t frame = 0; frame < block; ++frame) {
            const float scaled = render.output[frame] * 4.0f;
            assert(std::fabs(scaled - std::round(scaled)) < level_tolerance);
        }
    }
}

/* Each operator advances at its own root lane, so a fixed or swept operator leaves the played pitch. */
SLATE_TEST(operators_follow_their_own_root_lane) {
    Render render;
    float doubled[block];
    for (auto& value : doubled) value = root_increment * 2.0f;
    render.roots[2] = doubled;
    auto values = sine_values(additive_algorithm);
    values.operators[2].level = 1.0f;
    assert(render.run(values));
    assert(render.source.phase(carrier) * 2u == render.source.phase(2));
    values.operators[2].ratio = 0.5f;
    Render third;
    third.roots[2] = doubled;
    assert(third.run(values));
    assert(third.source.phase(2) == third.source.phase(carrier));
    Render missing;
    missing.roots[1] = nullptr;
    assert(!missing.run(sine_values(additive_algorithm)));
}

/* Resident cycle holding every stored row; row r is filled with the code row_code(r). */
constexpr uint32_t bank_samples = wavetable_stored_samples(0);
constexpr int32_t row_code(uint8_t row) { return 1000 * (row + 1); }
constexpr float pcm16_scale = 1.0f / 32768;

struct RowBank {
    int16_t pcm[bank_samples];
    WavetableBank bank;
    RowBank() : pcm{}, bank{} {
        bank.frames = bank.source_frame = bank.source_frames = 1;
        bank.kind = wavetable_format::single_kind;
        bank.resolved = true;
        bank.pcm = reinterpret_cast<const uint8_t*>(pcm);
        for (uint8_t row = 0; row < wavetable_format::row_count; ++row)
            for (uint32_t sample = 0; sample < wavetable_format::row_samples[row]; ++sample)
                pcm[wavetable_stored_samples(0, row) + sample] = static_cast<int16_t>(row_code(row));
    }
};

Render wavetable_render(const RowBank& rows, uint32_t increment) {
    Render render;
    render.envelopes[carrier].bank = &rows.bank;
    render.envelopes[carrier].row_increment = increment;
    return render;
}

FmSourceValues wavetable_values() {
    auto values = sine_values(serial_algorithm);
    values.operators[carrier].waveform = static_cast<uint8_t>(FmWaveform::wavetable);
    return values;
}

void assert_row(const Render& render, uint8_t row) {
    for (float sample : render.output) assert(sample == static_cast<float>(row_code(row)) * pcm16_scale);
}

/* A WT operator without a bank is silent. With a bank it reads the first stored row whose inclusive
 * upper increment covers the nominal magnitude, through the interpolated shared reader. */
SLATE_TEST(wavetable_operator_reads_its_frame) {
    const auto values = wavetable_values();
    Render silent;
    assert(silent.run(values));
    for (float sample : silent.output) assert(sample == 0);
    assert(silent.source.phase(carrier) == 0);

    static RowBank rows;
    const uint32_t* uppers = wavetable_format::row_upper_increment;
    for (uint8_t row = 0; row < wavetable_format::row_count; ++row) {
        auto at_bound = wavetable_render(rows, uppers[row]);
        assert(at_bound.run(values));
        assert_row(at_bound, row);
        if (row + 1u < wavetable_format::row_count) {
            auto above = wavetable_render(rows, uppers[row] + 1u);
            assert(above.run(values));
            assert_row(above, static_cast<uint8_t>(row + 1u));
        }
    }
    auto zero = wavetable_render(rows, 0);
    assert(zero.run(values));
    assert_row(zero, 0);

    /* Interpolation to the wrapped successor within two PCM codes of a binary32 reference. */
    static RowBank ramp;
    const uint32_t samples = wavetable_format::row_samples[0];
    for (uint32_t sample = 0; sample < samples; ++sample)
        ramp.pcm[sample] = static_cast<int16_t>(static_cast<int32_t>(sample * 256u) - 32768);
    auto interpolated = wavetable_render(ramp, 0);
    assert(interpolated.run(values));
    uint32_t phase = 0;
    for (uint16_t frame = 0; frame < block; ++frame) {
        phase += static_cast<uint32_t>(root_increment);
        const float position = static_cast<float>(phase) / 4294967296.0f * static_cast<float>(samples);
        const auto index = static_cast<uint32_t>(position);
        const float first = ramp.pcm[index];
        const float next = ramp.pcm[(index + 1u) % samples];
        const float expected = first + (position - static_cast<float>(index)) * (next - first);
        assert(std::fabs(interpolated.output[frame] / pcm16_scale - expected) <= 2.0f);
    }
}

/* A gradual rise starts a 32-frame fade at 7/8 of the upper bound with weights 0/31..31/31; a split
 * render reproduces it; an unsafe jump and a retrigger adopt the safe row directly. */
SLATE_TEST(wavetable_rows_fade_and_adopt) {
    static RowBank rows;
    const auto values = wavetable_values();
    const uint32_t* uppers = wavetable_format::row_upper_increment;
    const uint32_t steady = uppers[2] / 2u + 1u;
    const uint32_t rising = uppers[2] / 8u * 7u + 1u;
    const float from = static_cast<float>(row_code(2)) * pcm16_scale;
    const float to = static_cast<float>(row_code(3)) * pcm16_scale;

    float whole[block];
    for (const uint16_t first : {block, uint16_t{1}, uint16_t{16}, uint16_t{31}}) {
        auto render = wavetable_render(rows, steady);
        assert(render.run(values));
        assert_row(render, 2);
        render.envelopes[carrier].row_increment = rising;
        float output[block];
        render.decide = true;
        assert(render.run(values, first));
        for (uint16_t frame = 0; frame < first; ++frame) output[frame] = render.output[frame];
        if (first < block) {
            render.decide = false;
            assert(render.run(values, static_cast<uint16_t>(block - first)));
            for (uint16_t frame = first; frame < block; ++frame) output[frame] = render.output[frame - first];
        }
        for (uint16_t frame = 0; frame < block; ++frame) {
            const float weight = static_cast<float>(frame) / 31.0f;
            assert(std::fabs(output[frame] - (from + weight * (to - from))) < level_tolerance);
        }
        if (first == block) for (uint16_t frame = 0; frame < block; ++frame) whole[frame] = output[frame];
        for (uint16_t frame = 0; frame < block; ++frame) assert(output[frame] == whole[frame]);
        render.decide = true;
        assert(render.run(values));
        assert_row(render, 3);
        /* Falling just below 3/4 of a richer row's bound restores it over a fade. */
        render.envelopes[carrier].row_increment = uppers[2] / 4u * 3u - 1u;
        assert(render.run(values));
        assert(render.output[0] == to && render.output[block - 1] == from);
    }

    /* A stationary magnitude inside the upward band keeps its adopted row. */
    auto stationary = wavetable_render(rows, rising);
    for (uint8_t step = 0; step < 4; ++step) {
        assert(stationary.run(values));
        assert_row(stationary, 2);
    }

    auto jump = wavetable_render(rows, steady);
    assert(jump.run(values));
    jump.envelopes[carrier].row_increment = uppers[4];
    assert(jump.run(values));
    assert_row(jump, 4);
    /* An unrelated split drops an unsafe row at once without a fade. */
    jump.decide = false;
    jump.envelopes[carrier].row_increment = uppers[5];
    assert(jump.run(values, 1));
    assert(jump.output[0] == static_cast<float>(row_code(5)) * pcm16_scale);

    auto retrigger = wavetable_render(rows, uppers[4]);
    assert(retrigger.run(values));
    retrigger.envelopes[carrier].row_increment = steady;
    retrigger.source.restart_phase(fm_all_operators);
    assert(retrigger.run(values));
    assert_row(retrigger, 2);
}

SLATE_TEST(every_waveform_renders_bounded) {
    for (uint8_t wave = 0; wave < fm_waveform_count; ++wave) {
        Render render;
        auto values = sine_values(serial_algorithm);
        for (uint8_t op = 0; op < fm_operator_count; ++op) {
            values.operators[op].waveform = wave;
            if (op + 1u < fm_operator_count) values.routes[op][op + 1u] = 1.0f;
        }
        for (uint32_t step = 0; step < block; ++step) {
            assert(render.run(values));
            for (float sample : render.output) assert(std::isfinite(sample) && std::fabs(sample) <= 2.0f);
        }
    }
}

/* Every operator audible and modulating, with feedback on a group member. */
FmSourceValues dense_values(uint8_t algorithm, float index = 3.0f) {
    constexpr float ratios[fm_operator_count] = {1.0f, 2.0f, 3.5f, 0.5f};
    FmSourceValues values{};
    values.algorithm = algorithm;
    values.feedback = 2.0f;
    values.feedback_operator = 1;
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        values.operators[op] = {ratios[op], 0.5f, pulse_half, static_cast<uint8_t>(FmWaveform::sine)};
        for (uint8_t destination = 0; destination < fm_operator_count; ++destination)
            values.routes[op][destination] = destination == op ? 0 : index;
    }
    return values;
}

bool same(const float* a, const float* b, uint16_t frames) {
    for (uint16_t frame = 0; frame < frames; ++frame)
        if (a[frame] != b[frame]) return false;
    return true;
}

/* Each route has its own depth: in FAN OUT, OP1 can modulate OP4 while leaving OP3 a clean sine. */
SLATE_TEST(route_depths_are_independent) {
    constexpr uint8_t fan_out = SLATE_PARAMETER_ENGINE_FM_ALGORITHM_FAN_OUT;
    constexpr uint8_t clean = 2;
    auto values = sine_values(fan_out);
    values.operators[carrier].level = 0;
    values.operators[clean].level = 1.0f;
    values.routes[0][carrier] = fm_maximum_index;
    Render isolated;
    assert(isolated.run(values));
    uint32_t phase = 0;
    for (uint16_t frame = 0; frame < block; ++frame) {
        phase += static_cast<uint32_t>(root_increment);
        assert(std::fabs(isolated.output[frame] - oscillator_sine_word(phase)) < sine_tolerance);
    }
    values.routes[0][clean] = fm_maximum_index;
    Render modulated;
    assert(modulated.run(values));
    assert(!same(isolated.output, modulated.output, block));
}

/* Constant controls render identically whatever the span partition. */
SLATE_TEST(block_split_is_invariant) {
    constexpr uint16_t half = block / 2;
    constexpr uint32_t blocks = 64;
    for (const uint8_t algorithm : split_algorithms) {
        const auto values = dense_values(algorithm);
        Render whole, halves, edge;
        for (uint32_t step = 0; step < blocks; ++step) {
            assert(whole.run(values));
            float split[block];
            assert(halves.run(values, half));
            for (uint16_t frame = 0; frame < half; ++frame) split[frame] = halves.output[frame];
            assert(halves.run(values, half));
            for (uint16_t frame = 0; frame < half; ++frame) split[half + frame] = halves.output[frame];
            assert(same(whole.output, split, block));
            assert(edge.run(values, 1));
            split[0] = edge.output[0];
            assert(edge.run(values, block - 1));
            for (uint16_t frame = 1; frame < block; ++frame) split[frame] = edge.output[frame - 1];
            assert(same(whole.output, split, block));
        }
    }
}

/* A delayed route whose source index is zero contributes nothing: the cyclic row reproduces its
 * immediate-only twin bit-exactly. */
SLATE_TEST(silent_loop_matches_twin) {
    auto cyclic = dense_values(full_loop_algorithm);
    cyclic.routes[carrier][0] = 0;
    auto twin = cyclic;
    twin.algorithm = serial_algorithm;
    Render a, b;
    for (uint32_t step = 0; step < long_run_blocks; ++step) {
        assert(a.run(cyclic) && b.run(twin));
        assert(same(a.output, b.output, block));
    }
}

/* Specialized all-row (WT and saw) rings match their feed-forward twins bit-exactly when delayed
 * routes are zero, and stay split-invariant with active delayed routes and feedback. */
SLATE_TEST(row_rings_match_twins_and_splits) {
    static RowBank rows;
    const uint32_t samples = wavetable_format::row_samples[0];
    for (uint32_t sample = 0; sample < samples; ++sample)
        rows.pcm[sample] = static_cast<int16_t>(static_cast<int32_t>(sample * 256u) - 32768);
    constexpr uint32_t blocks = 32;
    for (const FmWaveform wave : {FmWaveform::wavetable, FmWaveform::saw}) {
        const auto bind = [&](Render& render) {
            if (wave != FmWaveform::wavetable) return;
            for (auto& env : render.envelopes) env.bank = &rows.bank;
        };
        for (const auto& pair : twins) {
            auto cyclic = dense_values(pair.first);
            for (auto& op : cyclic.operators) op.waveform = static_cast<uint8_t>(wave);
            set_returns(cyclic, 0);
            auto twin = cyclic;
            twin.algorithm = pair.second;
            Render a, b;
            bind(a);
            bind(b);
            for (uint32_t step = 0; step < blocks; ++step) {
                assert(a.run(cyclic) && b.run(twin));
                assert(same(a.output, b.output, block));
            }
        }
        for (const uint8_t algorithm : split_algorithms) {
            auto values = dense_values(algorithm);
            for (auto& op : values.operators) op.waveform = static_cast<uint8_t>(wave);
            Render whole, halves, edge;
            bind(whole);
            bind(halves);
            bind(edge);
            for (uint32_t step = 0; step < blocks; ++step) {
                assert(whole.run(values));
                float split[block];
                constexpr uint16_t half = block / 2;
                assert(halves.run(values, half));
                for (uint16_t frame = 0; frame < half; ++frame) split[frame] = halves.output[frame];
                assert(halves.run(values, half));
                for (uint16_t frame = 0; frame < half; ++frame) split[half + frame] = halves.output[frame];
                assert(same(whole.output, split, block));
                assert(edge.run(values, 1));
                split[0] = edge.output[0];
                assert(edge.run(values, block - 1));
                for (uint16_t frame = 1; frame < block; ++frame) split[frame] = edge.output[frame - 1];
                assert(same(whole.output, split, block));
            }
        }
    }
}

/* OP4 drives OP1 only through the delayed route: the first frame is unmodulated and the second is
 * not. OP4 is silent (LEVEL 0) yet still modulates; OP1 with INDEX 0 stays audible. */
SLATE_TEST(delayed_route_has_one_sample_latency) {
    auto values = sine_values(full_loop_algorithm);
    values.operators[carrier].level = 0;
    values.operators[0].level = 1.0f;
    values.routes[carrier][0] = fm_maximum_index;
    auto plain = values;
    plain.routes[carrier][0] = 0;
    Render looped, reference;
    assert(looped.run(values, 2) && reference.run(plain, 2));
    assert(looped.output[0] == reference.output[0]);
    assert(looped.output[1] != reference.output[1]);
    assert(std::fabs(reference.output[0] - oscillator_sine_word(static_cast<uint32_t>(root_increment))) <
           sine_tolerance);
}

/* Full INDEX and FB at a high ratio stay finite and bounded for ten seconds on every row. */
SLATE_TEST(every_algorithm_stays_finite) {
    constexpr float high_ratio = 16.0f;
    constexpr uint32_t seconds = 10;
    const uint32_t blocks = static_cast<uint32_t>(audio_native_rate_hz) * seconds / block;
    for (uint8_t algorithm = 0; algorithm < fm_algorithm_count; ++algorithm) {
        for (const float sign : {1.0f, -1.0f}) {
            auto values = dense_values(algorithm, sign * fm_maximum_index);
            values.feedback = sign * fm_maximum_index;
            values.operators[carrier].ratio = high_ratio;
            Render render;
            for (uint32_t step = 0; step < blocks; ++step) {
                assert(render.run(values));
                for (float sample : render.output)
                    assert(std::isfinite(sample) && std::fabs(sample) <= fm_operator_count);
            }
        }
    }
}

/* Delayed and feedback history never leaks across a restart, an algorithm change or a moved FB. */
SLATE_TEST(history_is_cleared) {
    constexpr uint32_t warm_blocks = 16;
    {
        const auto values = dense_values(full_loop_algorithm, fm_maximum_index);
        Render warm, fresh;
        for (uint32_t step = 0; step < warm_blocks; ++step) assert(warm.run(values));
        warm.source.restart_phase(fm_all_operators);
        assert(fresh.run(values));
        fresh.source.restart_phase(fm_all_operators);
        assert(warm.run(values) && fresh.run(values));
        assert(same(warm.output, fresh.output, block));
    }
    {
        auto values = dense_values(inner_loop_algorithm, fm_maximum_index);
        values.feedback = 0;
        Render warm;
        for (uint32_t step = 0; step < warm_blocks; ++step) assert(warm.run(values));
        Render quiet = warm;
        values.algorithm = full_loop_algorithm;
        auto silent = values;
        silent.routes[carrier][0] = 0;
        /* Both index ramps start at the warm value, so the drives first differ at frame 1. */
        assert(warm.run(values, 3) && quiet.run(silent, 3));
        assert(warm.output[0] == quiet.output[0] && warm.output[2] != quiet.output[2]);
    }
    {
        auto values = sine_values(additive_algorithm);
        values.operators[0].level = 1.0f;
        values.operators[1].level = 1.0f;
        values.operators[carrier].level = 0;
        values.feedback = fm_maximum_index;
        Render warm;
        for (uint32_t step = 0; step < warm_blocks; ++step) assert(warm.run(values));
        Render unfed = warm;
        values.feedback_operator = 1;
        auto elsewhere = values;
        elsewhere.feedback_operator = 2;
        assert(warm.run(values, 2) && unfed.run(elsewhere, 2));
        assert(warm.output[0] == unfed.output[0] && warm.output[1] != unfed.output[1]);
    }
}
}

/* Pinned FNV-1a of ring outputs and phases; specialized ring paths must match bit-exactly. */
constexpr uint32_t fnv_offset = 2166136261u;
constexpr uint32_t fnv_prime = 16777619u;
constexpr uint32_t pinned_ring_digest = 0x40027ebbu;

void mix(uint32_t& digest, const void* data, size_t bytes) {
    const auto* byte = static_cast<const unsigned char*>(data);
    for (size_t index = 0; index < bytes; ++index) digest = (digest ^ byte[index]) * fnv_prime;
}

SLATE_TEST(ring_output_matches_pinned_digest) {
    constexpr uint32_t digest_blocks = 24;
    constexpr uint16_t split_frames = 11;
    constexpr float depth = 1.5f;
    constexpr float ratios[fm_operator_count] = {0.5f, 2.0f, 3.0f, 1.0f};
    constexpr uint8_t mixed_waveforms[] = {static_cast<uint8_t>(FmWaveform::saw),
                                           static_cast<uint8_t>(FmWaveform::half_sine)};
    uint32_t digest = fnv_offset;
    for (uint8_t algorithm = 0; algorithm < fm_algorithm_count; ++algorithm)
        for (uint8_t mixed = 0; mixed <= sizeof(mixed_waveforms); ++mixed)
            for (uint8_t fed = 0; fed <= fm_operator_count; ++fed)
                for (uint8_t silent = 0; silent <= fm_operator_count; ++silent) {
                    auto values = sine_values(algorithm);
                    for (uint8_t op = 0; op < fm_operator_count; ++op) {
                        values.operators[op].ratio = ratios[op];
                        values.operators[op].level = 1.0f;
                        for (uint8_t destination = 0; destination < fm_operator_count; ++destination)
                            values.routes[op][destination] = depth;
                    }
                    if (mixed != 0) values.operators[1].waveform = mixed_waveforms[mixed - 1];
                    values.feedback_operator = static_cast<uint8_t>(fed % fm_operator_count);
                    values.feedback = fed < fm_operator_count ? depth : 0;
                    Render render;
                    if (silent < fm_operator_count)
                        render.envelopes[silent].envelope_from = render.envelopes[silent].envelope_to = 0;
                    for (uint32_t step = 0; step < digest_blocks; ++step) {
                        auto ramped = values;
                        for (auto& depths : ramped.routes)
                            for (auto& value : depths) value *= static_cast<float>(step % 3u) * 0.5f;
                        const uint16_t frames = step % 4u == 3u ? split_frames : block;
                        assert(render.run(ramped, frames));
                        mix(digest, render.output, frames * sizeof(float));
                    }
                    for (uint8_t op = 0; op < fm_operator_count; ++op) {
                        const uint32_t phase = render.source.phase(op);
                        mix(digest, &phase, sizeof(phase));
                    }
                }
    assert(digest == pinned_ring_digest);
}

/* Noise operator n draws from its own stream, seeded from these explicit vectors. */
constexpr uint32_t noise_seed_base = UINT32_C(0x6A09E667);
constexpr uint32_t noise_operator_multiplier = UINT32_C(0x9E3779B9);

uint32_t operator_noise_seed(uint8_t op) {
    return noise_seed(noise_seed_base ^ (static_cast<uint32_t>(op) * noise_operator_multiplier));
}

FmSourceValues noise_carrier_values() {
    auto values = sine_values(additive_algorithm);
    values.operators[carrier].waveform = static_cast<uint8_t>(FmWaveform::noise);
    return values;
}

/* A noise carrier outputs the shared generator's unit samples, one step per rendered frame. */
SLATE_TEST(noise_operator_draws_the_shared_stream) {
    Render render;
    uint32_t word = operator_noise_seed(carrier);
    for (uint32_t step = 0; step < 4; ++step) {
        assert(render.run(noise_carrier_values()));
        for (uint16_t frame = 0; frame < block; ++frame) {
            word = noise_advance(word);
            assert(render.output[frame] == oscillator_saw_word(word));
        }
    }
    Render twin;
    for (uint32_t step = 0; step < 4; ++step) assert(twin.run(noise_carrier_values()));
    assert(same(render.output, twin.output, block));
}

/* Each operator holds its own stream: two noise operators at equal settings differ. */
SLATE_TEST(noise_streams_are_per_operator) {
    auto values = sine_values(additive_algorithm);
    values.operators[carrier].level = 0;
    values.operators[0].waveform = values.operators[1].waveform = static_cast<uint8_t>(FmWaveform::noise);
    values.operators[0].level = 1.0f;
    Render first, second;
    assert(first.run(values));
    values.operators[0].level = 0;
    values.operators[1].level = 1.0f;
    assert(second.run(values));
    assert(!same(first.output, second.output, block));
    uint32_t word = operator_noise_seed(0);
    for (uint16_t frame = 0; frame < block; ++frame) {
        word = noise_advance(word);
        assert(first.output[frame] == oscillator_saw_word(word));
    }
}

/* Noise reads no phase: incoming FM changes neither its output nor its stream. */
SLATE_TEST(noise_ignores_incoming_modulation) {
    auto values = sine_values(serial_algorithm);
    values.operators[0].level = 0;
    values.operators[1].waveform = static_cast<uint8_t>(FmWaveform::noise);
    values.operators[1].level = 1.0f;
    values.operators[carrier].level = 0;
    Render plain, modulated;
    assert(plain.run(values));
    values.routes[0][1] = fm_maximum_index;
    assert(modulated.run(values));
    assert(same(plain.output, modulated.output, block));
    uint32_t word = operator_noise_seed(1);
    for (uint16_t frame = 0; frame < block; ++frame) {
        word = noise_advance(word);
        assert(plain.output[frame] == oscillator_saw_word(word));
    }
}

/* Constant controls render identically whatever the span partition, in the block and ring paths. */
SLATE_TEST(noise_block_split_is_invariant) {
    constexpr uint16_t half = block / 2;
    constexpr uint32_t blocks = 64;
    for (const uint8_t algorithm : split_algorithms) {
        auto values = dense_values(algorithm);
        values.operators[0].waveform = static_cast<uint8_t>(FmWaveform::noise);
        values.operators[2].waveform = static_cast<uint8_t>(FmWaveform::pulse);
        values.operators[3].waveform = static_cast<uint8_t>(FmWaveform::noise);
        Render whole, halves, edge;
        for (uint32_t step = 0; step < blocks; ++step) {
            assert(whole.run(values));
            float split[block];
            assert(halves.run(values, half));
            for (uint16_t frame = 0; frame < half; ++frame) split[frame] = halves.output[frame];
            assert(halves.run(values, half));
            for (uint16_t frame = 0; frame < half; ++frame) split[half + frame] = halves.output[frame];
            assert(same(whole.output, split, block));
            assert(edge.run(values, 1));
            split[0] = edge.output[0];
            assert(edge.run(values, block - 1));
            for (uint16_t frame = 1; frame < block; ++frame) split[frame] = edge.output[frame - 1];
            assert(same(whole.output, split, block));
        }
    }
}

/* A noise modulator at level 0 still drives its destination, in the block and ring paths. */
SLATE_TEST(inaudible_noise_modulates) {
    for (const uint8_t algorithm : {serial_algorithm, full_loop_algorithm}) {
        auto values = sine_values(algorithm);
        values.routes[carrier - 1][carrier] = 2.0f;
        Render plain, modulated, repeat;
        assert(plain.run(values));
        values.operators[carrier - 1].waveform = static_cast<uint8_t>(FmWaveform::noise);
        assert(values.operators[carrier - 1].level == 0);
        assert(modulated.run(values) && repeat.run(values));
        assert(!same(plain.output, modulated.output, block));
        assert(same(modulated.output, repeat.output, block));
    }
}

/* The stream survives skipped spans, other waveforms, phase restarts and reset; only a noise restart
 * returns it to its seed. */
SLATE_TEST(noise_stream_state_ownership) {
    const auto values = noise_carrier_values();
    auto sine = values;
    sine.operators[carrier].waveform = static_cast<uint8_t>(FmWaveform::sine);
    float first[block], second[block];
    {
        Render reference;
        assert(reference.run(values));
        for (uint16_t frame = 0; frame < block; ++frame) first[frame] = reference.output[frame];
        assert(reference.run(values));
        for (uint16_t frame = 0; frame < block; ++frame) second[frame] = reference.output[frame];
    }
    assert(!same(first, second, block));

    Render skipped;
    assert(skipped.run(values));
    for (auto& envelope : skipped.envelopes) envelope.envelope_from = envelope.envelope_to = 0;
    assert(skipped.run(values));
    for (auto& envelope : skipped.envelopes) envelope.envelope_from = envelope.envelope_to = 1.0f;
    assert(skipped.run(values) && same(skipped.output, second, block));

    Render switched;
    assert(switched.run(values) && switched.run(sine) && switched.run(values));
    assert(same(switched.output, second, block));

    Render phase;
    assert(phase.run(values));
    phase.source.restart_phase(fm_all_operators);
    assert(phase.run(values) && same(phase.output, second, block));

    Render cleared;
    assert(cleared.run(values));
    cleared.source.reset();
    assert(cleared.run(values) && same(cleared.output, second, block));

    Render restarted;
    assert(restarted.run(values));
    restarted.source.restart_noise(1u << 0);
    assert(restarted.run(values) && same(restarted.output, second, block));
    restarted.source.restart_noise(static_cast<uint8_t>(1u << carrier));
    assert(restarted.run(values) && same(restarted.output, first, block));
}

namespace {
bool same_bytes(const float* a, const float* b, uint16_t frames) {
    return std::memcmp(a, b, static_cast<size_t>(frames) * sizeof(float)) == 0;
}

bool same_phases(const FmSource& a, const FmSource& b) {
    for (uint8_t op = 0; op < fm_operator_count; ++op)
        if (a.phase(op) != b.phase(op)) return false;
    return true;
}

void poison_scratch(FmSourceScratch& scratch, uint32_t seed = 1) {
    const float fill = seed % 2u == 0 ? -987.654f : 432.125f;
    for (auto& lane : scratch.input)
        for (float& sample : lane) sample = fill;
    for (float& sample : scratch.drive) sample = -fill;
}

void mix_render(uint32_t& digest, const Render& render, uint16_t frames = block) {
    mix(digest, render.output, static_cast<size_t>(frames) * sizeof(float));
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        const uint32_t p = render.source.phase(op);
        mix(digest, &p, sizeof(p));
    }
}

void fill_ramp_bank(RowBank& bank) {
    for (uint8_t row = 0; row < wavetable_format::row_count; ++row) {
        const uint32_t samples = wavetable_format::row_samples[row];
        const uint32_t offset = wavetable_stored_samples(0, row);
        for (uint32_t sample = 0; sample < samples; ++sample) {
            const int32_t code = static_cast<int32_t>(sample * (65536u / samples)) - 32768;
            bank.pcm[offset + sample] = static_cast<int16_t>(code);
        }
    }
}

/* All eight zero-delayed-depth twin mappings match their feed-forward twins bit-for-bit across
 * sine, steady WT and mixed/generic rings over multiple blocks with poisoned scratch. */
SLATE_TEST(all_twins_match_bit_exactly) {
    static RowBank rows;
    fill_ramp_bank(rows);
    constexpr uint32_t blocks = 48;
    const FmWaveform mixed[fm_operator_count] = {
        FmWaveform::acid_square, FmWaveform::wavetable, FmWaveform::pulse, FmWaveform::noise};
    for (const auto& pair : twins) {
        for (uint8_t mode = 0; mode < 3; ++mode) {
            for (const uint8_t fb_op : {uint8_t{1}, uint8_t{3}}) {
                auto cyclic = dense_values(pair.first);
                cyclic.feedback_operator = fb_op;
                set_returns(cyclic, 0);
                for (uint8_t op = 0; op < fm_operator_count; ++op) {
                    const FmWaveform w = mode == 0 ? FmWaveform::sine :
                        mode == 1 ? FmWaveform::wavetable : mixed[op];
                    cyclic.operators[op].waveform = static_cast<uint8_t>(w);
                }
                auto twin = cyclic;
                twin.algorithm = pair.second;
                Render a, b;
                if (mode >= 1) {
                    for (auto& env : a.envelopes) env.bank = &rows.bank;
                    for (auto& env : b.envelopes) env.bank = &rows.bank;
                }
                for (uint32_t step = 0; step < blocks; ++step) {
                    if (step % 7u == 0) {
                        cyclic.routes[0][1] = twin.routes[0][1] = (step % 14u == 0) ? 2.5f : -1.5f;
                        cyclic.feedback = twin.feedback = (step % 14u == 0) ? 2.0f : -1.0f;
                    }
                    poison_scratch(a.scratch, step);
                    poison_scratch(b.scratch, step + 1);
                    assert(a.run(cyclic) && b.run(twin));
                    assert(same_bytes(a.output, b.output, block));
                    assert(same_phases(a.source, b.source));
                }
            }
        }
    }
}

/* Conditional split invariance: when prepared waveform data and control trajectories are equivalent,
 * active returns across 32, 16+16 and 1+31 match bit-for-bit. When a moving root changes ACID shape
 * per span, splits differ at boundaries and match the pre-change reference per partition. */
SLATE_TEST(conditional_splits_and_moving_acid_reference) {
    static RowBank rows;
    fill_ramp_bank(rows);
    constexpr uint16_t half = block / 2;
    constexpr uint32_t blocks = 16;
    const FmWaveform mixed[fm_operator_count] = {
        FmWaveform::acid_square, FmWaveform::wavetable, FmWaveform::pulse, FmWaveform::noise};
    for (const uint8_t algorithm : split_algorithms) {
        for (uint8_t mode = 0; mode < 4; ++mode) {
            auto values = dense_values(algorithm);
            for (uint8_t op = 0; op < fm_operator_count; ++op) {
                const FmWaveform w = mode == 0 ? FmWaveform::sine :
                    mode == 1 ? FmWaveform::wavetable :
                    mode == 2 ? FmWaveform::saw : mixed[op];
                values.operators[op].waveform = static_cast<uint8_t>(w);
            }
            Render whole, halves, edge;
            for (auto& env : whole.envelopes) env.bank = &rows.bank;
            for (auto& env : halves.envelopes) env.bank = &rows.bank;
            for (auto& env : edge.envelopes) env.bank = &rows.bank;
            for (uint32_t step = 0; step < blocks; ++step) {
                poison_scratch(whole.scratch, step);
                assert(whole.run(values));
                float split[block];
                poison_scratch(halves.scratch, step);
                assert(halves.run(values, half));
                for (uint16_t frame = 0; frame < half; ++frame) split[frame] = halves.output[frame];
                poison_scratch(halves.scratch, step + 1);
                assert(halves.run(values, half));
                for (uint16_t frame = 0; frame < half; ++frame) split[half + frame] = halves.output[frame];
                assert(same_bytes(whole.output, split, block));
                assert(same_phases(whole.source, halves.source));
                poison_scratch(edge.scratch, step);
                assert(edge.run(values, 1));
                split[0] = edge.output[0];
                poison_scratch(edge.scratch, step + 1);
                assert(edge.run(values, block - 1));
                for (uint16_t frame = 1; frame < block; ++frame) split[frame] = edge.output[frame - 1];
                assert(same_bytes(whole.output, split, block));
                assert(same_phases(whole.source, edge.source));
            }

            /* Equivalent dyadic linear ramps across 32, 16+16 and 1+31. */
            auto start = values;
            auto target = values;
            target.operators[3].level = 0.25f;
            set_returns(target, 1.0f);
            target.feedback = 1.0f;
            Render ramp_whole;
            for (auto& env : ramp_whole.envelopes) env.bank = &rows.bank;
            assert(ramp_whole.run(start));
            ramp_whole.envelopes[0].envelope_to = 0.5f;
            assert(ramp_whole.run(target));
            for (const uint16_t first : {half, uint16_t{1}}) {
                const float fraction = static_cast<float>(first) / block;
                auto mid = values;
                mid.operators[3].level = 0.5f - fraction * 0.25f;
                set_returns(mid, 3.0f - fraction * 2.0f);
                mid.feedback = 2.0f - fraction;
                Render partition;
                for (auto& env : partition.envelopes) env.bank = &rows.bank;
                assert(partition.run(start));
                auto& envelope = partition.envelopes[0];
                envelope.envelope_to = 1.0f - fraction * 0.5f;
                assert(partition.run(mid, first));
                assert(same_bytes(ramp_whole.output, partition.output, first));
                envelope.envelope_from = envelope.envelope_to;
                envelope.envelope_to = 0.5f;
                assert(partition.run(target, block - first));
                assert(same_bytes(ramp_whole.output + first, partition.output, block - first));
                assert(same_phases(ramp_whole.source, partition.source));
            }
        }
    }

    /* Ring WT row fade split preserves row decision intervals across 32, 16+16 and 1+31. */
    const uint32_t* uppers = wavetable_format::row_upper_increment;
    const uint32_t steady = uppers[2] / 2u + 1u;
    const uint32_t rising = uppers[2] / 8u * 7u + 1u;
    for (const auto& pair : twins) {
        auto wt_ring = dense_values(pair.first);
        for (auto& op : wt_ring.operators) op.waveform = static_cast<uint8_t>(FmWaveform::wavetable);
        float fade_whole[block];
        for (const uint16_t first : {block, half, uint16_t{1}}) {
            Render r;
            for (auto& env : r.envelopes) {
                env.bank = &rows.bank;
                env.row_increment = steady;
            }
            assert(r.run(wt_ring));
            for (auto& env : r.envelopes) env.row_increment = rising;
            r.decide = true;
            float out[block];
            assert(r.run(wt_ring, first));
            for (uint16_t frame = 0; frame < first; ++frame) out[frame] = r.output[frame];
            if (first < block) {
                r.decide = false;
                assert(r.run(wt_ring, static_cast<uint16_t>(block - first)));
                for (uint16_t frame = first; frame < block; ++frame) out[frame] = r.output[frame - first];
            }
            if (first == block) for (uint16_t frame = 0; frame < block; ++frame) fade_whole[frame] = out[frame];
            assert(same_bytes(out, fade_whole, block));
        }
    }
    /* Moving-pitch ACID ring splits differ at frames 1 and 16 and match output references per partition. */
    constexpr uint32_t pinned_moving_acid_32 = 0x8eb1a32au;
    constexpr uint32_t pinned_moving_acid_16 = 0xc9b21f87u;
    constexpr uint32_t pinned_moving_acid_1_31 = 0x72380db2u;
    uint32_t digests[3]{fnv_offset, fnv_offset, fnv_offset};
    for (const auto& pair : twins) {
        float out_by_split[3][block]{};
        const uint16_t first_sizes[3] = {block, half, 1};
        for (uint8_t part = 0; part < 3; ++part) {
            Render r;
            for (auto& env : r.envelopes) env.bank = &rows.bank;
            auto values = dense_values(pair.first);
            values.operators[0].waveform = static_cast<uint8_t>(FmWaveform::acid_square);
            values.operators[1].waveform = static_cast<uint8_t>(FmWaveform::wavetable);
            values.operators[2].waveform = static_cast<uint8_t>(FmWaveform::pulse);
            values.operators[3].waveform = static_cast<uint8_t>(FmWaveform::sine);
            float moved[block];
            for (uint16_t frame = 0; frame < block; ++frame)
                moved[frame] = root_increment * (0.25f + 0.04f * static_cast<float>(frame));
            const uint16_t first = first_sizes[part];
            r.roots[0] = moved;
            assert(r.run(values, first));
            for (uint16_t frame = 0; frame < first; ++frame) out_by_split[part][frame] = r.output[frame];
            mix_render(digests[part], r, first);
            if (first < block) {
                r.roots[0] = moved + first;
                assert(r.run(values, static_cast<uint16_t>(block - first)));
                for (uint16_t frame = first; frame < block; ++frame) out_by_split[part][frame] = r.output[frame - first];
                mix_render(digests[part], r, static_cast<uint16_t>(block - first));
            }
        }
        assert(out_by_split[0][1] != out_by_split[2][1]);
        assert(out_by_split[0][half] != out_by_split[1][half]);
    }
    assert(digests[0] == pinned_moving_acid_32);
    assert(digests[1] == pinned_moving_acid_16);
    assert(digests[2] == pinned_moving_acid_1_31);
}

/* Ring sampler transitions: WT steady -> fade -> steady and bank removal to 1 survivor. */
SLATE_TEST(sampler_transitions_and_bank_removal) {
    static RowBank rows;
    fill_ramp_bank(rows);
    const uint32_t* uppers = wavetable_format::row_upper_increment;
    const uint32_t steady = uppers[2] / 2u + 1u;
    const uint32_t rising = uppers[2] / 8u * 7u + 1u;
    uint32_t digest = fnv_offset;

    /* Exercise all nine waveforms in cyclic rings, including mixed ACID/WT. */
    for (uint8_t base = 0; base < fm_waveform_count; ++base) {
        Render r;
        auto values = dense_values(full_loop_algorithm);
        for (uint8_t op = 0; op < fm_operator_count; ++op) {
            values.operators[op].waveform = static_cast<uint8_t>((base + op) % fm_waveform_count);
            r.envelopes[op].bank = &rows.bank;
            r.envelopes[op].row_increment = steady;
        }
        for (uint32_t step = 0; step < 3; ++step) {
            assert(r.run(values));
            mix_render(digest, r);
        }
    }

    for (const uint8_t algorithm : split_algorithms) {
        Render r;
        auto values = dense_values(algorithm);
        for (auto& op : values.operators) op.waveform = static_cast<uint8_t>(FmWaveform::wavetable);
        for (auto& env : r.envelopes) {
            env.bank = &rows.bank;
            env.row_increment = steady;
        }
        for (uint32_t step = 0; step < 3; ++step) {
            assert(r.run(values));
            mix_render(digest, r);
        }
        for (auto& env : r.envelopes) env.row_increment = rising;
        r.decide = true;
        assert(r.run(values, 16));
        mix_render(digest, r, 16);
        r.decide = false;
        assert(r.run(values, 16));
        mix_render(digest, r, 16);
        r.decide = true;
        for (uint32_t step = 0; step < 3; ++step) {
            assert(r.run(values));
            mix_render(digest, r);
        }
        /* Remove one WT bank in the ring (in dual_mutual this drops a 2-op WT pair to 1 active WT member). */
        r.envelopes[1].bank = nullptr;
        for (uint32_t step = 0; step < 3; ++step) {
            assert(r.run(values));
            mix_render(digest, r);
        }
        r.envelopes[1].bank = &rows.bank;
        for (uint32_t step = 0; step < 3; ++step) {
            assert(r.run(values));
            mix_render(digest, r);
        }
    }
    constexpr uint32_t pinned_sampler_transitions_digest = 0x1d264abcu;
    assert(digest == pinned_sampler_transitions_digest);
}

/* Sample-major reference with explicit route sums and backward liveness. */
SLATE_TEST(cyclic_sine_reference) {
    for (const auto& pair : twins) {
        const auto& graph = fm_algorithms[pair.first];
        for (unsigned edges = 0; edges < (1u << graph.route_count); ++edges) {
            auto values = dense_values(pair.first, 0);
            values.feedback = 0;
            for (uint8_t i = 0; i < graph.route_count; ++i) {
                const auto& field = fm_route_fields[graph.routes[i]];
                if (edges & (1u << i))
                    values.routes[field.source][field.destination] = i % 2 ? -1.5f : 2.0f;
            }
            for (unsigned outputs = 1; outputs < (1u << fm_operator_count); ++outputs) {
                unsigned live = outputs;
                for (uint8_t op = 0; op < fm_operator_count; ++op)
                    values.operators[op].level = outputs & (1u << op) ? 0.5f : 0;
                for (uint8_t pass = 0; pass < fm_operator_count; ++pass)
                    for (const auto& route : fm_route_fields)
                        if ((live & (1u << route.destination)) && values.routes[route.source][route.destination])
                            live |= 1u << route.source;
                Render actual;
                poison_scratch(actual.scratch, edges);
                assert(actual.run(values));
                uint32_t phase[fm_operator_count]{};
                float drive[fm_operator_count]{}, older[fm_operator_count]{}, expected[block]{};
                for (uint16_t frame = 0; frame < block; ++frame) {
                    for (uint8_t op = 0; op < fm_operator_count; ++op) {
                        if (!(live & (1u << op))) continue;
                        float input = 0;
                        for (uint8_t src = 0; src < op; ++src)
                            input += values.routes[src][op] * drive[src];
                        for (uint8_t src = op + 1; src < fm_operator_count; ++src)
                            input += values.routes[src][op] * 0.5f * (older[src] + drive[src]);
                        const float nominal = root_increment * values.operators[op].ratio;
                        phase[op] += oscillator_signed_increment(nominal + input);
                        const float tap = oscillator_sine_word(phase[op]);
                        older[op] = drive[op];
                        drive[op] = nominal * tap;
                        expected[frame] += values.operators[op].level * tap;
                    }
                }
                assert(same_bytes(actual.output, expected, block));
                for (uint8_t op = 0; op < fm_operator_count; ++op)
                    assert(actual.source.phase(op) == phase[op]);
            }
        }
    }
}

/* Ring pruning invariants: missing head, missing middle (no shortcut bridge), missing tail (zero drive
 * shift), all skipped, one survivor, zero-level live modulator and dirty upstream lanes with poisoned scratch. */
SLATE_TEST(ring_pruning_and_dirty_scratch) {
    static RowBank rows;
    fill_ramp_bank(rows);
    constexpr uint8_t mutual_algorithm = SLATE_PARAMETER_ENGINE_FM_ALGORITHM_MUTUAL;
    uint32_t digest = fnv_offset;

    /* Missing middle: OP1 silent in full_loop must not bridge OP0 -> OP2. */
    {
        auto routed = dense_values(full_loop_algorithm, fm_maximum_index);
        auto unrouted = routed;
        unrouted.routes[0][1] = 0;
        Render a, b;
        a.envelopes[1].envelope_from = a.envelopes[1].envelope_to = 0;
        b.envelopes[1].envelope_from = b.envelopes[1].envelope_to = 0;
        for (uint32_t step = 0; step < 8; ++step) {
            poison_scratch(a.scratch, step);
            poison_scratch(b.scratch, step + 1);
            assert(a.run(routed) && b.run(unrouted));
            assert(same_bytes(a.output, b.output, block));
            assert(same_phases(a.source, b.source));
            mix_render(digest, a);
        }
    }
    /* Missing tail: OP3 silent in full_loop shifts zero into delayed return, never OP2's drive. */
    {
        auto with_return = dense_values(full_loop_algorithm, fm_maximum_index);
        auto no_return = with_return;
        no_return.routes[3][0] = 0;
        Render a, b;
        a.envelopes[3].envelope_from = a.envelopes[3].envelope_to = 0;
        b.envelopes[3].envelope_from = b.envelopes[3].envelope_to = 0;
        for (uint32_t step = 0; step < 8; ++step) {
            poison_scratch(a.scratch, step);
            poison_scratch(b.scratch, step + 1);
            assert(a.run(with_return) && b.run(no_return));
            assert(same_bytes(a.output, b.output, block));
            assert(same_phases(a.source, b.source));
            mix_render(digest, a);
        }
    }
    /* Missing head: OP0 silent in full_loop leaves OP3->OP1 unlooped. */
    {
        auto with_return = dense_values(full_loop_algorithm, fm_maximum_index);
        auto no_return = with_return;
        no_return.routes[3][0] = 0;
        Render a, b;
        a.envelopes[0].envelope_from = a.envelopes[0].envelope_to = 0;
        b.envelopes[0].envelope_from = b.envelopes[0].envelope_to = 0;
        for (uint32_t step = 0; step < 8; ++step) {
            poison_scratch(a.scratch, step);
            poison_scratch(b.scratch, step + 1);
            assert(a.run(with_return) && b.run(no_return));
            assert(same_bytes(a.output, b.output, block));
            assert(same_phases(a.source, b.source));
            mix_render(digest, a);
        }
    }
    /* All skipped in cyclic algorithm: zero output and held phases. */
    {
        Render r;
        for (auto& env : r.envelopes) env.envelope_from = env.envelope_to = 0;
        poison_scratch(r.scratch);
        assert(r.run(dense_values(full_loop_algorithm)));
        for (float sample : r.output) assert(sample == 0);
        for (uint8_t op = 0; op < fm_operator_count; ++op) assert(r.source.phase(op) == 0);
    }
    /* One survivor in a ring across sine, WT and ACID. */
    for (const FmWaveform wave : {FmWaveform::sine, FmWaveform::wavetable, FmWaveform::acid_square}) {
        auto ring = sine_values(full_loop_algorithm);
        ring.operators[0].level = 0;
        ring.operators[1].level = 1.0f;
        ring.operators[1].waveform = static_cast<uint8_t>(wave);
        ring.operators[3].level = 0;
        ring.routes[3][0] = 4.0f;
        auto plain = sine_values(additive_algorithm);
        plain.operators[1].level = 1.0f;
        plain.operators[1].waveform = static_cast<uint8_t>(wave);
        plain.operators[3].level = 0;
        Render a, b;
        for (uint8_t op = 0; op < fm_operator_count; ++op) {
            a.envelopes[op].bank = b.envelopes[op].bank = &rows.bank;
            if (op != 1) {
                a.envelopes[op].envelope_from = a.envelopes[op].envelope_to = 0;
                b.envelopes[op].envelope_from = b.envelopes[op].envelope_to = 0;
            }
        }
        for (uint32_t step = 0; step < 4; ++step) {
            poison_scratch(a.scratch, step);
            poison_scratch(b.scratch, step + 1);
            assert(a.run(ring) && b.run(plain));
            assert(same_bytes(a.output, b.output, block));
            assert(same_phases(a.source, b.source));
        }
    }
    /* Dirty upstream lane into mutual (OP0->OP1) while OP2 is clean, plus zero-level live modulator. */
    {
        auto values = dense_values(mutual_algorithm);
        values.operators[1].level = 0;
        Render r;
        for (uint32_t step = 0; step < 8; ++step) {
            poison_scratch(r.scratch, step);
            assert(r.run(values));
            mix_render(digest, r);
        }
    }
    constexpr uint32_t pinned_ring_pruning_digest = 0xa189c279u;
    assert(digest == pinned_ring_pruning_digest);
}

/* Reopening muted delayed return, reopening zero feedback (frozen history), individual phase restart,
 * and resuming after skipped spans. */
SLATE_TEST(history_reopening_and_resets) {
    static RowBank rows;
    fill_ramp_bank(rows);
    uint32_t digest = fnv_offset;

    /* Delayed-return reopening across sine, steady WT and mixed generic rings. */
    for (const auto& pair : twins) {
        for (const auto& route : fm_route_fields) {
            if (!(fm_algorithms[pair.first].delayed[route.source] & (1u << route.destination))) continue;
            for (uint8_t mode = 0; mode < 3; ++mode) {
                auto active = dense_values(pair.first, 3.0f);
                set_returns(active, 0);
                active.routes[route.source][route.destination] = 3.0f;
                for (uint8_t op = 0; op < fm_operator_count; ++op) {
                    active.operators[op].waveform = static_cast<uint8_t>(
                        mode == 0 ? FmWaveform::sine : mode == 1 ? FmWaveform::wavetable :
                        (op % 2u == 0 ? FmWaveform::acid_square : FmWaveform::wavetable));
                }
                auto muted = active;
                set_returns(muted, 0);
                Render continuous, reset_mid;
                for (auto& env : continuous.envelopes) env.bank = &rows.bank;
                for (auto& env : reset_mid.envelopes) env.bank = &rows.bank;
                for (uint32_t step = 0; step < 8; ++step) {
                    assert(continuous.run(active));
                    assert(reset_mid.run(active));
                }
                for (uint32_t step = 0; step < 4; ++step) {
                    assert(continuous.run(muted));
                    assert(reset_mid.run(muted));
                }
                /* Run the 5th muted block on the twin so phases stay identical while drive_history_ clears. */
                auto switched = muted;
                switched.algorithm = pair.second;
                assert(continuous.run(muted));
                assert(reset_mid.run(switched));
                assert(same_phases(continuous.source, reset_mid.source));
                assert(continuous.run(active) && reset_mid.run(active));
                assert(continuous.output[0] == reset_mid.output[0]);
                mix_render(digest, continuous);
                bool differed = !same_bytes(continuous.output, reset_mid.output, block);
                for (uint32_t step = 0; step < 4; ++step) {
                    assert(continuous.run(active) && reset_mid.run(active));
                    differed = differed || !same_bytes(continuous.output, reset_mid.output, block);
                    mix_render(digest, continuous);
                }
                assert(differed);
            }
        }
    }

    /* Zero-feedback frozen history & reopening: feedback==0 freezes history_ while FB operator stays active;
     * clearing history_ during the zero-feedback pause changes output when feedback reopens. */
    for (const uint8_t algorithm : split_algorithms) {
        for (const FmWaveform wave : {FmWaveform::sine, FmWaveform::acid_square}) {
            auto active = dense_values(algorithm, 2.0f);
            active.feedback = 3.0f;
            active.feedback_operator = 1;
            for (auto& op : active.operators) op.waveform = static_cast<uint8_t>(wave);
            auto zero_fb = active;
            zero_fb.feedback = 0;
            Render frozen, cleared;
            for (uint32_t step = 0; step < 8; ++step) {
                assert(frozen.run(active) && cleared.run(active));
            }
            for (uint32_t step = 0; step < 4; ++step) {
                assert(frozen.run(zero_fb) && cleared.run(zero_fb));
            }
            /* Move feedback operator on the 5th zero-feedback block so phases match while history_ clears. */
            auto moved = zero_fb;
            moved.feedback_operator = 2;
            assert(frozen.run(zero_fb) && cleared.run(moved));
            assert(frozen.run(active) && cleared.run(active));
            assert(frozen.output[0] == cleared.output[0]);
            assert(!same_phases(frozen.source, cleared.source));
            // The ACID square can stay on a plateau despite different phase trajectories.
            if (wave == FmWaveform::sine || algorithm == serial_algorithm || algorithm == full_loop_algorithm)
                assert(!same_bytes(frozen.output, cleared.output, block));
            mix_render(digest, frozen);
            for (uint32_t step = 0; step < 4; ++step) {
                assert(frozen.run(active) && cleared.run(active));
                mix_render(digest, frozen);
            }
        }
    }

    /* Individual phase restart + resume after skipped spans + swept/fixed roots in rings. */
    for (const uint8_t algorithm : split_algorithms) {
        auto values = dense_values(algorithm, 3.0f);
        values.feedback = -12.0f;
        values.feedback_operator = 3;
        Render r;
        float swept[block], fixed[block];
        for (uint16_t frame = 0; frame < block; ++frame) {
            swept[frame] = root_increment * (1.2f - 0.02f * static_cast<float>(frame));
            fixed[frame] = root_increment * 0.5f;
        }
        r.roots[1] = swept;
        r.roots[2] = fixed;
        for (uint32_t step = 0; step < 6; ++step) {
            assert(r.run(values));
            mix_render(digest, r);
        }
        r.source.restart_phase(1u << 1);
        assert(r.source.phase(1) == 0 && r.source.phase(0) != 0 && r.source.phase(3) != 0);
        assert(r.run(values));
        mix_render(digest, r);
        /* Skip OP3 (tail & FB operator) for 2 blocks, then resume. */
        r.envelopes[3].envelope_from = r.envelopes[3].envelope_to = 0;
        const uint32_t held_phase = r.source.phase(3);
        for (uint32_t step = 0; step < 2; ++step) {
            assert(r.run(values));
            assert(r.source.phase(3) == held_phase);
        }
        r.envelopes[3].envelope_from = r.envelopes[3].envelope_to = 1.0f;
        for (uint32_t step = 0; step < 4; ++step) {
            assert(r.run(values));
            mix_render(digest, r);
        }
    }
    constexpr uint32_t pinned_history_and_roots_digest = 0x576cc20cu;
    assert(digest == pinned_history_and_roots_digest);
}

/* Inline span sweep ramps (sweep_from, sweep_step) must be byte-equal in output and phase to
 * pre-multiplying each operator's root lane across block, sine, WT, pair and generic ring paths. */
SLATE_TEST(span_sweep_matches_premultiplied_root) {
    static RowBank rows;
    fill_ramp_bank(rows);
    constexpr uint8_t algorithms[] = {
        serial_algorithm,
        SLATE_PARAMETER_ENGINE_FM_ALGORITHM_CASCADE,
        SLATE_PARAMETER_ENGINE_FM_ALGORITHM_DUAL_MUTUAL,
        SLATE_PARAMETER_ENGINE_FM_ALGORITHM_TRIO_DRIVE,
        full_loop_algorithm,
    };
    constexpr FmWaveform presets[5][fm_operator_count] = {
        {FmWaveform::sine, FmWaveform::sine, FmWaveform::sine, FmWaveform::sine},
        {FmWaveform::wavetable, FmWaveform::wavetable, FmWaveform::wavetable, FmWaveform::wavetable},
        {FmWaveform::acid_square, FmWaveform::wavetable, FmWaveform::acid_square, FmWaveform::wavetable},
        {FmWaveform::saw, FmWaveform::wavetable, FmWaveform::pulse, FmWaveform::noise},
        {FmWaveform::half_sine, FmWaveform::abs_sine, FmWaveform::quant_sine, FmWaveform::acid_square},
    };
    constexpr uint16_t spans[] = {block, 13, 19, block};
    for (const uint8_t algorithm : algorithms) {
        for (const auto& waves : presets) {
            for (const uint8_t fb_op : {uint8_t{0}, uint8_t{1}, uint8_t{3}}) {
                auto values = dense_values(algorithm, 2.5f);
                values.feedback = -4.0f;
                values.feedback_operator = fb_op;
                for (uint8_t op = 0; op < fm_operator_count; ++op)
                    values.operators[op].waveform = static_cast<uint8_t>(waves[op]);
                Render inline_sweep, lane_sweep;
                for (uint8_t op = 0; op < fm_operator_count; ++op)
                    inline_sweep.envelopes[op].bank = lane_sweep.envelopes[op].bank = &rows.bank;
                float premul[fm_operator_count][block]{};
                for (uint32_t step = 0; step < 6; ++step) {
                    const uint16_t frames = spans[step % 4u];
                    const uint32_t row_inc = static_cast<uint32_t>(
                        root_increment * (step >= 2 ? 4.0f : 1.0f));
                    for (uint8_t op = 0; op < fm_operator_count; ++op) {
                        const float from = 1.0f + 0.15f * static_cast<float>(op + 1u);
                        const float end = 1.0f + 0.05f * static_cast<float>(op);
                        const float ramp_step = (end - from) / static_cast<float>(frames);
                        inline_sweep.envelopes[op].row_increment = row_inc;
                        lane_sweep.envelopes[op].row_increment = row_inc;
                        inline_sweep.envelopes[op].sweep_from = from;
                        inline_sweep.envelopes[op].sweep_step = ramp_step;
                        lane_sweep.envelopes[op].sweep_from = 1.0f;
                        lane_sweep.envelopes[op].sweep_step = 0;
                        float position = 0;
                        for (uint16_t frame = 0; frame < frames; ++frame, position += 1)
                            premul[op][frame] = lane_sweep.root[frame] * (from + ramp_step * position);
                        lane_sweep.roots[op] = premul[op];
                    }
                    inline_sweep.decide = lane_sweep.decide = (step % 2u) == 0;
                    poison_scratch(inline_sweep.scratch, step);
                    poison_scratch(lane_sweep.scratch, step + 1);
                    assert(inline_sweep.run(values, frames) && lane_sweep.run(values, frames));
                    assert(same_bytes(inline_sweep.output, lane_sweep.output, frames));
                    assert(same_phases(inline_sweep.source, lane_sweep.source));
                }
            }
        }
    }
}

/* Specialized acid/WT pair rings and generic hot/cold dispatch match their non-cyclic twins
 * byte-for-byte across all feedback placements, row fades and cold waveforms. */
SLATE_TEST(pair_ring_and_generic_dispatch_match_twins) {
    static RowBank rows;
    fill_ramp_bank(rows);
    constexpr FmWaveform mixes[][fm_operator_count] = {
        {FmWaveform::acid_square, FmWaveform::wavetable, FmWaveform::acid_square, FmWaveform::wavetable},
        {FmWaveform::wavetable, FmWaveform::acid_square, FmWaveform::sine, FmWaveform::wavetable},
        {FmWaveform::half_sine, FmWaveform::abs_sine, FmWaveform::quant_sine, FmWaveform::noise},
        {FmWaveform::saw, FmWaveform::pulse, FmWaveform::wavetable, FmWaveform::noise},
    };
    for (const auto& pair : twins) {
        for (const auto& waves : mixes) {
            for (const uint8_t fb_op : {uint8_t{0}, uint8_t{1}, uint8_t{2}, uint8_t{3}}) {
                auto cyclic = dense_values(pair.first, 2.0f);
                set_returns(cyclic, 0);
                cyclic.feedback = 3.5f;
                cyclic.feedback_operator = fb_op;
                for (uint8_t op = 0; op < fm_operator_count; ++op)
                    cyclic.operators[op].waveform = static_cast<uint8_t>(waves[op]);
                auto plain = cyclic;
                plain.algorithm = pair.second;
                Render a, b;
                for (uint8_t op = 0; op < fm_operator_count; ++op)
                    a.envelopes[op].bank = b.envelopes[op].bank = &rows.bank;
                for (uint32_t step = 0; step < 5; ++step) {
                    const uint32_t inc = static_cast<uint32_t>(
                        root_increment * (step >= 2 ? 4.0f : 1.0f));
                    for (uint8_t op = 0; op < fm_operator_count; ++op) {
                        a.envelopes[op].row_increment = b.envelopes[op].row_increment = inc;
                        a.envelopes[op].sweep_from = b.envelopes[op].sweep_from = 1.25f;
                        a.envelopes[op].sweep_step = b.envelopes[op].sweep_step = -0.005f;
                    }
                    poison_scratch(a.scratch, step);
                    poison_scratch(b.scratch, step + 1);
                    assert(a.run(cyclic) && b.run(plain));
                    assert(same_bytes(a.output, b.output, block));
                    assert(same_phases(a.source, b.source));
                }
            }
        }
    }
}
}
