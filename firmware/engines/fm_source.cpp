/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "fm_source.h"
#include <cmath>
#include <type_traits>
#include "acid_square_waveform.h"
#include "noise_generator.h"
#include "oscillator_waveforms.h"
#include "wavetable_frame_reader.h"

namespace slate {
namespace {
constexpr float feedback_average = 0.5f;
/* Mean of a half-wave and of a full-wave rectified unit sine, 1/pi and 2/pi. Removing it keeps every
 * modulation tap zero-mean; the scale restores a unit positive or negative peak. */
constexpr float half_sine_mean = 0.31830988618f;
constexpr float abs_sine_mean = 2.0f * half_sine_mean;
constexpr float half_sine_scale = oscillator_bipolar_positive / (oscillator_bipolar_positive - half_sine_mean);
constexpr float abs_sine_scale = oscillator_bipolar_positive / abs_sine_mean;
constexpr float quantized_sine_steps = 4.0f;
constexpr float quantized_sine_step = oscillator_bipolar_positive / quantized_sine_steps;
constexpr float round_half_away = 0.5f;
constexpr float duty_word_span = static_cast<float>(oscillator_phase_period);
constexpr float pcm16_row_scale = 1.0f / static_cast<float>(pcm16_sign_bit * pcm_interpolation_scale);
constexpr uint8_t pair_ring = 2;
constexpr uint8_t triple_ring = 3;
constexpr uint32_t fm_noise_seed_base = UINT32_C(0x6A09E667);
constexpr uint32_t fm_noise_operator_multiplier = UINT32_C(0x9E3779B9);

template<FmWaveform W>
[[gnu::always_inline]] inline float waveform(uint32_t phase, const FmWaveParams& wave, float position,
                                              uint32_t& noise) {
    if constexpr (W == FmWaveform::sine) {
        return oscillator_sine_word(phase);
    } else if constexpr (W == FmWaveform::half_sine) {
        const float sine = oscillator_sine_word(phase);
        return ((sine > 0 ? sine : 0) - half_sine_mean) * half_sine_scale;
    } else if constexpr (W == FmWaveform::abs_sine) {
        const float sine = oscillator_sine_word(phase);
        return ((sine < 0 ? -sine : sine) - abs_sine_mean) * abs_sine_scale;
    } else if constexpr (W == FmWaveform::quant_sine) {
        const float scaled = oscillator_sine_word(phase) * quantized_sine_steps;
        return static_cast<float>(static_cast<int32_t>(scaled + (scaled < 0 ? -round_half_away : round_half_away))) *
            quantized_sine_step;
    } else if constexpr (W == FmWaveform::saw) {
        return wave.rows.sample(phase, position);
    } else if constexpr (W == FmWaveform::pulse) {
        return (wave.rows.sample(phase - wave.duty, position) - wave.rows.sample(phase, position)) *
            wave.pulse_gain;
    } else if constexpr (W == FmWaveform::acid_square) {
        return raw_acid_saw_derived_square(oscillator_saw_word(phase), wave.shape);
    } else if constexpr (W == FmWaveform::noise) {
        noise = noise_advance(noise);
        return oscillator_saw_word(noise);
    } else {
        return wave.rows.sample(phase, position);
    }
}

[[gnu::noinline]] float waveform_sample_cold(FmWaveform kind, uint32_t phase, const FmWaveParams& wave,
                                             float position, uint32_t& noise) {
    switch (kind) {
    case FmWaveform::half_sine: return waveform<FmWaveform::half_sine>(phase, wave, position, noise);
    case FmWaveform::abs_sine: return waveform<FmWaveform::abs_sine>(phase, wave, position, noise);
    case FmWaveform::quant_sine: return waveform<FmWaveform::quant_sine>(phase, wave, position, noise);
    case FmWaveform::saw: return waveform<FmWaveform::saw>(phase, wave, position, noise);
    case FmWaveform::pulse: return waveform<FmWaveform::pulse>(phase, wave, position, noise);
    case FmWaveform::noise: return waveform<FmWaveform::noise>(phase, wave, position, noise);
    default: return 0;
    }
}

struct PcmRowFast {
    const uint8_t* pcm;
    uint32_t mask;
    uint8_t shift;
    uint8_t fraction_shift;

    [[gnu::always_inline]] int32_t sample_q14(uint32_t phase) const {
        const auto taps = wavetable_phase_taps(phase, shift, fraction_shift, mask);
        return wavetable_cycle_sample(pcm, taps.index, taps.next, taps.fraction);
    }
};

struct AcidWave {
    AcidSawSquareShape shape;
    static AcidWave make(const FmWaveParams& wave) { return {wave.shape}; }
    [[gnu::always_inline]] float sample(uint32_t phase, float) const {
        return raw_acid_saw_derived_square(oscillator_saw_word(phase), shape);
    }
};

struct PcmRowWave {
    PcmRowFast row;
    static PcmRowWave make(const FmWaveParams& wave) {
        const auto& current = wave.rows.current;
        return {{current.pcm, current.mask, current.shift, current.fraction_shift}};
    }
    [[gnu::always_inline]] float sample(uint32_t phase, float) const {
        return static_cast<float>(row.sample_q14(phase)) * pcm16_row_scale;
    }
};

struct BlendedPcmRowWave {
    PcmRowFast current;
    PcmRowFast retiring;
    float progress;
    static BlendedPcmRowWave make(const FmWaveParams& wave) {
        const auto& c = wave.rows.current;
        const auto& r = wave.rows.retiring;
        return {{c.pcm, c.mask, c.shift, c.fraction_shift},
                {r.pcm, r.mask, r.shift, r.fraction_shift},
                wave.rows.progress};
    }
    [[gnu::always_inline]] float sample(uint32_t phase, float position) const {
        const float target = static_cast<float>(current.sample_q14(phase)) * pcm16_row_scale;
        const float weight = (progress + position) * row_fade_weight_step;
        if (weight >= oscillator_bipolar_positive) return target;
        const float retired = static_cast<float>(retiring.sample_q14(phase)) * pcm16_row_scale;
        return RowBlend::blend(target, retired, weight);
    }
};

FmWaveParams pulse_params(FmWaveParams wave, float width) {
    const float longer = width > oscillator_bipolar_positive - width ? width : oscillator_bipolar_positive - width;
    wave.duty = static_cast<uint32_t>(width * duty_word_span);
    wave.pulse_gain = oscillator_bipolar_positive / (oscillator_bipolar_span * longer);
    return wave;
}

bool uses_rows(FmWaveform wave) {
    return wave == FmWaveform::saw || wave == FmWaveform::pulse || wave == FmWaveform::wavetable;
}

bool finite_in(float value, float minimum, float maximum) {
    return std::isfinite(value) && value >= minimum && value <= maximum;
}

constexpr uint8_t bit(uint8_t op) { return static_cast<uint8_t>(1u << op); }

constexpr uint32_t noise_operator_seed(uint8_t op) {
    return noise_seed(fm_noise_seed_base ^ (static_cast<uint32_t>(op) * fm_noise_operator_multiplier));
}

struct SineRingPolicy {
    struct Data {};
    static constexpr bool has_noise = false;
    static constexpr bool specialize_count = true;
    static Data make_data(FmWaveform, const FmWaveParams&) { return {}; }
    [[gnu::always_inline]] static float sample(const Data&, uint32_t phase, float, uint32_t&) {
        return oscillator_sine_word(phase);
    }
};

struct RowRingPolicy {
    struct Data {
        PcmRowFast row;
    };
    static constexpr bool has_noise = false;
    static constexpr bool specialize_count = true;
    static Data make_data(FmWaveform, const FmWaveParams& wave) {
        const auto& current = wave.rows.current;
        return {{current.pcm, current.mask, current.shift, current.fraction_shift}};
    }
    [[gnu::always_inline]] static float sample(const Data& data, uint32_t phase, float, uint32_t&) {
        return static_cast<float>(data.row.sample_q14(phase)) * pcm16_row_scale;
    }
};

struct BlendedRowRingPolicy {
    struct Data { const RowBlend* rows; };
    static constexpr bool has_noise = false;
    static constexpr bool specialize_count = true;
    static Data make_data(FmWaveform, const FmWaveParams& wave) { return {&wave.rows}; }
    [[gnu::always_inline]] static float sample(const Data& data, uint32_t phase, float position, uint32_t&) {
        const auto& rows = *data.rows;
        const float target = static_cast<float>(rows.current.sample_pcm_q14(phase));
        if (!rows.fading) return target * pcm16_row_scale;
        const float weight = rows.fade_weight(position);
        if (weight >= oscillator_bipolar_positive) return target * pcm16_row_scale;
        const float retired = static_cast<float>(rows.retiring.sample_pcm_q14(phase));
        return RowBlend::blend(target, retired, weight) * pcm16_row_scale;
    }
};

template<bool Fading>
struct GenericRingPolicy {
    struct Data {
        const FmWaveParams* wave;
        union {
            PcmRowFast row;
            AcidSawSquareShape shape;
        };
        FmWaveform waveform;
    };
    static constexpr bool has_noise = true;
    static constexpr bool specialize_count = false;
    static Data make_data(FmWaveform wave_kind, const FmWaveParams& wave) {
        Data data{};
        data.wave = &wave;
        data.waveform = wave_kind;
        if (wave_kind == FmWaveform::wavetable) {
            const auto& current = wave.rows.current;
            data.row = {current.pcm, current.mask, current.shift, current.fraction_shift};
        } else if (wave_kind == FmWaveform::acid_square) {
            data.shape = wave.shape;
        }
        return data;
    }
    [[gnu::always_inline]] static float sample(const Data& data, uint32_t phase, float position,
                                               uint32_t& noise) {
        if (data.waveform == FmWaveform::wavetable) {
            if constexpr (!Fading) {
                return static_cast<float>(data.row.sample_q14(phase)) * pcm16_row_scale;
            } else {
                const auto& rows = data.wave->rows;
                const float target = static_cast<float>(rows.current.sample_pcm_q14(phase)) * pcm16_row_scale;
                if (!rows.fading) return target;
                const float weight = rows.fade_weight(position);
                if (weight >= oscillator_bipolar_positive) return target;
                const float retired = static_cast<float>(rows.retiring.sample_pcm_q14(phase)) * pcm16_row_scale;
                return RowBlend::blend(target, retired, weight);
            }
        }
        if (data.waveform == FmWaveform::acid_square)
            return raw_acid_saw_derived_square(oscillator_saw_word(phase), data.shape);
        if (data.waveform == FmWaveform::sine) return oscillator_sine_word(phase);
        return waveform_sample_cold(data.waveform, phase, *data.wave, position, noise);
    }
};
}

/* Shared per-sample operator recurrence: input is already combined, feedback applies when fed,
 * and tap and drive stay in registers across both block and ring schedules. */
template<class Fed, class Sample>
inline FmSource::OperatorSample FmSource::step_operator(
    float root_sample, float ratio, float input, Ramp envelope, float position,
    Fed fed, Ramp feedback, uint32_t& phase, float& previous, float& latest, Sample&& sample) {
    const float nominal = root_sample * ratio;
    float increment = nominal + input;
    if constexpr (std::is_same_v<Fed, std::false_type>) {
        (void)fed;
        (void)feedback;
        (void)previous;
        (void)latest;
    } else if (fed) {
        increment += (feedback.from + feedback.step * position) * root_sample *
            feedback_average * (previous + latest);
    }
    phase += oscillator_signed_increment(increment);
    const float tap = (envelope.from + envelope.step * position) * sample(phase, position);
    if constexpr (!std::is_same_v<Fed, std::false_type>) {
        if (fed) {
            previous = latest;
            latest = tap;
        }
    }
    return {tap, nominal * tap};
}

template<class Drive>
inline void FmSource::accumulate_route(float* __restrict__ lane, bool first_write, const Ramp& depth, uint16_t frames,
                                Drive&& drive) {
    const float from = depth.from;
    const float step = depth.step;
    float position = 0;
    if (first_write) {
        for (uint16_t frame = 0; frame < frames; ++frame, position += 1)
            lane[frame] = (from + step * position) * drive(frame, position);
    } else {
        for (uint16_t frame = 0; frame < frames; ++frame, position += 1)
            lane[frame] = lane[frame] + (from + step * position) * drive(frame, position);
    }
}

template<class Policy, uint8_t FixedCount, bool Swept, class HasFeedback, class HasExternal>
inline void FmSource::render_ring_loop_body(const RingMember<Policy>* members, uint8_t count, uint8_t fed,
                                            uint32_t* phase, uint32_t* noise, RingCarry& ring,
                                            uint16_t frames, HasFeedback, HasExternal has_external) {
    const uint8_t limit = FixedCount != 0 ? FixedCount : count;
    const Ramp loop = ring.loop;
    const Ramp feedback = ring.feedback;
    const bool looped = ring.looped;
    const bool last_active = ring.last_active;
    float older = ring.older;
    float newer = ring.newer;
    float previous = ring.previous;
    float latest = ring.latest;
    uint32_t unused_noise = 0;
    float position = 0;
    if constexpr (FixedCount == triple_ring && !Policy::has_noise) {
        constexpr uint8_t third_member = triple_ring - 1;
        const auto m0 = members[0];
        const auto m1 = members[1];
        const auto m2 = members[third_member];
        float* __restrict__ lane0 = m0.lane;
        float* __restrict__ lane1 = m1.lane;
        float* __restrict__ lane2 = m2.lane;
        const float* __restrict__ root0 = m0.root;
        const float* __restrict__ root1 = m1.root;
        const float* __restrict__ root2 = m2.root;
        const bool same_root = root0 == root1 && root0 == root2;
        uint32_t p0 = phase[0];
        uint32_t p1 = phase[1];
        uint32_t p2 = phase[third_member];
        const auto get_input = [&](float* __restrict__ lane, uint16_t frame, float carry) {
            if constexpr (std::is_same_v<HasExternal, std::true_type>) return lane[frame] + carry;
            else if constexpr (std::is_same_v<HasExternal, std::false_type>) return carry;
            else return has_external ? lane[frame] + carry : carry;
        };
        const auto run_member = [&](const auto& m, uint8_t idx, float base, float input, uint32_t& p) {
            const float r = Swept ? base * (m.sweep.from + m.sweep.step * position) : base;
            if constexpr (std::is_same_v<HasFeedback, std::false_type>) {
                return step_operator(
                    r, m.ratio, input, m.envelope, position, std::false_type{}, feedback, p, previous, latest,
                    [&](uint32_t updated_phase, float pos) {
                        return Policy::sample(m, updated_phase, pos, unused_noise);
                    });
            } else {
                return step_operator(
                    r, m.ratio, input, m.envelope, position, idx == fed, feedback, p, previous, latest,
                    [&](uint32_t updated_phase, float pos) {
                        return Policy::sample(m, updated_phase, pos, unused_noise);
                    });
            }
        };
#pragma GCC unroll 1
        for (uint16_t frame = 0; frame < frames; ++frame, position += 1) {
            float carry = looped ? (loop.from + loop.step * position) * feedback_average * (older + newer) : 0;
            const float b0 = root0[frame];
            const float b1 = same_root ? b0 : root1[frame];
            const float b2 = same_root ? b0 : root2[frame];

            const auto prod0 = run_member(m0, 0, b0, get_input(lane0, frame, carry), p0);
            lane0[frame] = prod0.tap;
            carry = m0.chained ? (m0.next.from + m0.next.step * position) * prod0.drive : 0;

            const auto prod1 = run_member(m1, 1, b1, get_input(lane1, frame, carry), p1);
            lane1[frame] = prod1.tap;
            carry = m1.chained ? (m1.next.from + m1.next.step * position) * prod1.drive : 0;

            const auto prod2 = run_member(m2, third_member, b2, get_input(lane2, frame, carry), p2);
            lane2[frame] = prod2.tap;
            older = newer;
            newer = last_active ? prod2.drive : 0;
        }
        phase[0] = p0;
        phase[1] = p1;
        phase[third_member] = p2;
        ring.older = older;
        ring.newer = newer;
        ring.previous = previous;
        ring.latest = latest;
        return;
    }
#pragma GCC unroll 1
    for (uint16_t frame = 0; frame < frames; ++frame, position += 1) {
        float carry = looped ? (loop.from + loop.step * position) * feedback_average * (older + newer) : 0;
        float drive = 0;
        for (uint8_t member = 0; member < limit; ++member) {
            const auto& state = members[member];
            float* __restrict__ lane = state.lane;
            const float* __restrict__ root = state.root;
            float input = carry;
            if constexpr (std::is_same_v<HasExternal, std::true_type>) input = lane[frame] + carry;
            else if constexpr (!std::is_same_v<HasExternal, std::false_type>)
                if (has_external) input = lane[frame] + carry;
            const float root_sample = Swept
                ? root[frame] * (state.sweep.from + state.sweep.step * position)
                : root[frame];
            uint32_t& noise_state = Policy::has_noise ? noise[member] : unused_noise;
            const auto run_step = [&](auto fed_arg) {
                return step_operator(
                    root_sample, state.ratio, input, state.envelope, position,
                    fed_arg, feedback, phase[member], previous, latest,
                    [&](uint32_t updated_phase, float pos) {
                        return Policy::sample(state, updated_phase, pos, noise_state);
                    });
            };
            const auto produced = [&] {
                if constexpr (std::is_same_v<HasFeedback, std::false_type>) return run_step(std::false_type{});
                else return run_step(member == fed);
            }();
            lane[frame] = produced.tap;
            drive = produced.drive;
            carry = state.chained ? (state.next.from + state.next.step * position) * drive : 0;
        }
        older = newer;
        newer = last_active ? drive : 0;
    }
    ring.older = older;
    ring.newer = newer;
    ring.previous = previous;
    ring.latest = latest;
}

template<class Policy, uint8_t FixedCount, bool Swept>
inline void FmSource::render_ring_loop(const RingMember<Policy>* members, uint8_t count, uint8_t fed,
                                       uint32_t* phase, uint32_t* noise, RingCarry& ring,
                                       uint16_t frames, bool external_input) {
    constexpr uint8_t limit_tag = FixedCount;
    const uint8_t limit = limit_tag != 0 ? limit_tag : count;
    if constexpr (limit_tag == 0 || limit_tag == triple_ring) {
        if (!external_input && fed >= limit) {
            render_ring_loop_body<Policy, FixedCount, Swept>(
                members, count, fed, phase, noise, ring, frames, std::false_type{}, std::false_type{});
            return;
        }
    }
    render_ring_loop_body<Policy, FixedCount, Swept>(
        members, count, fed, phase, noise, ring, frames, std::true_type{}, external_input);
}

bool valid_fm_source_values(const FmSourceValues& values) {
    if (values.algorithm >= fm_algorithm_count || values.feedback_operator >= fm_operator_count ||
        !finite_in(values.feedback, -fm_maximum_index, fm_maximum_index)) return false;
    for (const auto& op : values.operators)
        if (op.waveform >= fm_waveform_count || !finite_in(op.ratio, fm_minimum_ratio, fm_maximum_ratio) ||
            !finite_in(op.level, 0, oscillator_bipolar_positive) ||
            !finite_in(op.pulse_width, 0, oscillator_bipolar_positive)) return false;
    for (const auto& depths : values.routes)
        for (const float depth : depths)
            if (!finite_in(depth, -fm_maximum_index, fm_maximum_index)) return false;
    return true;
}

void FmSource::clear_drive_history() {
    for (auto& drives : drive_history_)
        for (auto& drive : drives) drive = 0;
}

void FmSource::reset() {
    const FmSource cleared{};
    uint32_t noise[fm_operator_count];
    for (uint8_t op = 0; op < fm_operator_count; ++op) noise[op] = noise_[op];
    *this = cleared;
    for (uint8_t op = 0; op < fm_operator_count; ++op) noise_[op] = noise[op];
}

void FmSource::restart_noise(uint8_t operators) {
    for (uint8_t op = 0; op < fm_operator_count; ++op)
        if ((operators & bit(op)) != 0) noise_[op] = noise_operator_seed(op);
}

void FmSource::restart_phase(uint8_t operators) {
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        if ((operators & bit(op)) == 0) continue;
        phase_[op] = 0;
        rows_held_ = static_cast<uint8_t>(rows_held_ & ~bit(op));
        for (auto& drive : drive_history_[op]) drive = 0;
        if (op == feedback_operator_)
            for (auto& value : history_) value = 0;
    }
}

/* Built-in rows serve saw and pulse; WT reads its bank's stored rows from the bank's start level. A
 * retriggered, silent or newly assigned operator adopts its safe row directly. */
RowBlend FmSource::select_rows(uint8_t op, FmWaveform wave, const FmOperatorSpan& span, bool decide) {
    const bool table = wave == FmWaveform::wavetable;
    const uint8_t start = table ? span.bank->start_level : 0;
    const uint32_t* uppers = table ? wavetable_format::row_upper_increment + start : builtin_saw_row_upper_increment;
    const auto count = static_cast<uint8_t>(table ? wavetable_format::row_count - start : builtin_saw_row_count);
    const uint32_t tag = table ? span.bank->tag : 0;
    auto& level = rows_[op];
    const uint32_t magnitude = span.row_increment;
    if ((rows_held_ & bit(op)) == 0 || ((rows_table_ & bit(op)) != 0) != table || row_tag_[op] != tag ||
        (span.envelope_from == 0 && span.envelope_to == 0)) {
        level = row_level_adopt(uppers, count, magnitude);
    } else {
        row_level_update(level, uppers, count, magnitude, decide);
    }
    rows_held_ = static_cast<uint8_t>(rows_held_ | bit(op));
    row_tag_[op] = tag;
    rows_table_ = static_cast<uint8_t>(table ? rows_table_ | bit(op) : rows_table_ & ~bit(op));
    const auto read = [&](uint8_t row) {
        if (!table) return builtin_saw_pcm_row(row);
        const auto& bank = *span.bank;
        const auto stored = static_cast<uint8_t>(start + row);
        return pcm_row(bank.row_pcm(stored), bank.row_samples(stored), pcm16_row_scale);
    };
    RowBlend blend{read(level.current), {}, static_cast<float>(level.progress), level.fading()};
    if (blend.fading) blend.retiring = read(level.retiring);
    return blend;
}

template<FmWaveform W, bool Feedback>
void FmSource::render_operator(uint8_t op, const OperatorSpan& span, Ramp feedback, uint16_t frames,
                               const float* __restrict__ input, float* __restrict__ output,
                               float* __restrict__ drive) {
    const float* __restrict__ root = span.root;
    const float ratio = span.ratio;
    const Ramp envelope = span.envelope;
    const Ramp level = span.level;
    const bool swept = span.swept;
    const Ramp sweep = span.sweep;
    uint32_t phase = phase_[op];
    uint32_t noise = W == FmWaveform::noise ? noise_[op] : 0;
    float previous = history_[0];
    float latest = history_[1];
    const auto run_loop = [&](auto&& sample_fn) {
        float position = 0;
        for (uint16_t frame = 0; frame < frames; ++frame, position += 1) {
            const float root_sample = swept ? root[frame] * (sweep.from + sweep.step * position) : root[frame];
            const auto produced = step_operator(
                root_sample, ratio, input[frame], envelope, position,
                std::integral_constant<bool, Feedback>{}, feedback, phase, previous, latest, sample_fn);
            output[frame] += (level.from + level.step * position) * produced.tap;
            drive[frame] = produced.drive;
        }
    };
    if constexpr (W == FmWaveform::wavetable) {
        if (span.wave.rows.fading) {
            const auto wave = BlendedPcmRowWave::make(span.wave);
            run_loop([&](uint32_t updated_phase, float pos) { return wave.sample(updated_phase, pos); });
        } else {
            const auto wave = PcmRowWave::make(span.wave);
            run_loop([&](uint32_t updated_phase, float pos) { return wave.sample(updated_phase, pos); });
        }
    } else {
        const auto& wave = span.wave;
        run_loop([&](uint32_t updated_phase, float pos) { return waveform<W>(updated_phase, wave, pos, noise); });
    }
    phase_[op] = phase;
    if constexpr (W == FmWaveform::noise) noise_[op] = noise;
    if constexpr (Feedback) {
        history_[0] = previous;
        history_[1] = latest;
    }
}

/* One ring: immediate routes first -> ... -> last and one delayed route last -> first. The serial pass
 * carries each scaled drive to the next member in a register and leaves each tap in place of the consumed input lane;
 * block passes finally add level and routes leaving the ring. Increments sum as
 * nominal + (lane + ring input), the block order, so a ring at delayed depth 0 reproduces the block
 * result exactly. Only the last operator keeps drive history. */
void FmSource::render_group(const FmAlgorithm& algorithm, uint8_t first, uint8_t last, uint8_t needed,
                            const uint8_t (&routed)[fm_operator_count], const OperatorSpan (&spans)[fm_operator_count],
                            const RouteRamps& routes, uint8_t feedback_op, Ramp feedback,
                            uint16_t frames, float* output, FmSourceScratch& scratch, uint8_t& lane_dirty) {
    uint32_t phases[fm_operator_count];
    uint32_t noises[fm_operator_count];
    uint8_t member_ops[fm_operator_count];
    uint8_t count = 0;
    uint8_t fed = fm_operator_count;
    uint8_t group_mask = 0;
    bool all_sine = true;
    bool all_wt = true;
    bool fading = false;
    bool swept = false;
    for (uint8_t op = first; op <= last; ++op) {
        if ((needed & bit(op)) == 0) continue;
        const auto& span = spans[op];
        if (op == feedback_op) fed = count;
        all_sine = all_sine && span.waveform == FmWaveform::sine;
        all_wt = all_wt && span.waveform == FmWaveform::wavetable;
        fading = fading || span.wave.rows.fading;
        swept = swept || span.swept;
        group_mask = static_cast<uint8_t>(group_mask | bit(op));
        phases[count] = phase_[op];
        noises[count] = noise_[op];
        member_ops[count++] = op;
    }
    if (count == 0) return;
    const bool external_input = (lane_dirty & group_mask) != 0;
    if (external_input) {
        for (uint8_t member = 0; member < count; ++member) {
            const uint8_t op = member_ops[member];
            if ((lane_dirty & bit(op)) != 0) continue;
            for (uint16_t frame = 0; frame < frames; ++frame) scratch.input[op][frame] = 0;
        }
    }
    const bool looped = (routed[last] & bit(first)) != 0;
    RingCarry ring{looped ? routes[last][first] : Ramp{}, feedback, drive_history_[last][0], drive_history_[last][1],
                   history_[0], history_[1], looped, (needed & bit(last)) != 0};
    const auto run_policy = [&](auto policy_tag, auto allow_single) {
        using Policy = decltype(policy_tag);
        RingMember<Policy> members[fm_operator_count];
        for (uint8_t member = 0; member < count; ++member) {
            const uint8_t op = member_ops[member];
            const auto& span = spans[op];
            const bool chained = op < last && (routed[op] & bit(static_cast<uint8_t>(op + 1u))) != 0;
            members[member] = {{scratch.input[op], span.root, span.ratio, span.envelope,
                                chained ? routes[op][op + 1u] : Ramp{}, span.sweep, chained},
                               Policy::make_data(span.waveform, span.wave)};
        }
        const auto dispatch_count = [&](auto swept_tag) {
            constexpr bool is_swept = decltype(swept_tag)::value;
            if constexpr (Policy::specialize_count) {
                switch (count) {
                case 1:
                    if constexpr (decltype(allow_single)::value)
                        render_ring<Policy, 1, is_swept>(members, count, fed, phases, noises, ring, frames,
                                                         external_input);
                    break;
                case pair_ring:
                    render_ring<Policy, pair_ring, is_swept>(members, count, fed, phases, noises, ring, frames,
                                                             external_input);
                    break;
                case triple_ring:
                    render_ring<Policy, triple_ring, is_swept>(members, count, fed, phases, noises, ring, frames,
                                                               external_input);
                    break;
                default:
                    render_ring<Policy, fm_operator_count, is_swept>(members, count, fed, phases, noises, ring, frames,
                                                                     external_input);
                    break;
                }
            } else {
                render_ring<Policy, 0, is_swept>(members, count, fed, phases, noises, ring, frames, external_input);
            }
        };
        if (swept) dispatch_count(std::true_type{});
        else dispatch_count(std::false_type{});
    };
    if (all_sine) {
        run_policy(SineRingPolicy{}, std::true_type{});
    } else if (all_wt && count >= pair_ring) {
        if (fading) run_policy(BlendedRowRingPolicy{}, std::false_type{});
        else run_policy(RowRingPolicy{}, std::false_type{});
    } else if (count == pair_ring &&
               spans[member_ops[0]].waveform == FmWaveform::acid_square &&
               spans[member_ops[1]].waveform == FmWaveform::wavetable) {
        const uint8_t op0 = member_ops[0];
        const uint8_t op1 = member_ops[1];
        const auto& span0 = spans[op0];
        const auto& span1 = spans[op1];
        const bool chained0 = op0 < last && (routed[op0] & bit(static_cast<uint8_t>(op0 + 1u))) != 0;
        const RingMemberCommon m0{scratch.input[op0], span0.root, span0.ratio, span0.envelope,
                                  chained0 ? routes[op0][op0 + 1u] : Ramp{}, span0.sweep, chained0};
        const RingMemberCommon m1{scratch.input[op1], span1.root, span1.ratio, span1.envelope,
                                  Ramp{}, span1.sweep, false};
        const auto w0 = AcidWave::make(span0.wave);
        const auto run_pair = [&](const auto& w1) {
            using Wave1 = std::decay_t<decltype(w1)>;
            if (swept)
                render_pair_ring<AcidWave, Wave1, true>(m0, w0, m1, w1, fed, phases[0], phases[1], ring, frames,
                                                        external_input);
            else
                render_pair_ring<AcidWave, Wave1, false>(m0, w0, m1, w1, fed, phases[0], phases[1], ring, frames,
                                                         external_input);
        };
        if (span1.wave.rows.fading) run_pair(BlendedPcmRowWave::make(span1.wave));
        else run_pair(PcmRowWave::make(span1.wave));
    } else {
        if (fading) run_policy(GenericRingPolicy<true>{}, std::true_type{});
        else run_policy(GenericRingPolicy<false>{}, std::true_type{});
    }
    for (uint8_t member = 0; member < count; ++member) {
        const uint8_t op = member_ops[member];
        phase_[op] = phases[member];
        noise_[op] = noises[member];
        const auto& span = spans[op];
        const float* __restrict__ tap_lane = scratch.input[op];
        float* __restrict__ out = output;
        const auto level = span.level;
        if (level.step == 0) {
            if (level.from != 0) {
                const float gain = level.from;
                for (uint16_t frame = 0; frame < frames; ++frame) out[frame] += gain * tap_lane[frame];
            }
        } else {
            float position = 0;
            for (uint16_t frame = 0; frame < frames; ++frame, position += 1)
                out[frame] += (level.from + level.step * position) * tap_lane[frame];
        }
        const float* __restrict__ root_lane = span.root;
        const float ratio = span.ratio;
        for (uint32_t targets = algorithm.destinations[op] & routed[op] & ~(bit(last) | (bit(last) - 1u));
             targets != 0; targets &= targets - 1u) {
            const auto target = static_cast<uint8_t>(__builtin_ctz(targets));
            const bool first_write = (lane_dirty & bit(target)) == 0;
            lane_dirty = static_cast<uint8_t>(lane_dirty | bit(target));
            if (span.swept) {
                const Ramp sweep = span.sweep;
                accumulate_route(scratch.input[target], first_write, routes[op][target], frames,
                    [=](uint16_t frame, float position) {
                        return (root_lane[frame] * (sweep.from + sweep.step * position)) * ratio * tap_lane[frame];
                    });
            } else {
                accumulate_route(scratch.input[target], first_write, routes[op][target], frames,
                    [=](uint16_t frame, float) { return root_lane[frame] * ratio * tap_lane[frame]; });
            }
        }
    }
    drive_history_[last][0] = ring.older;
    drive_history_[last][1] = ring.newer;
    if (feedback_op >= first && feedback_op <= last) {
        history_[0] = ring.previous;
        history_[1] = ring.latest;
    }
}

template<class Policy, uint8_t FixedCount, bool Swept>
void FmSource::render_ring(const RingMember<Policy>* members, uint8_t count, uint8_t fed,
                           uint32_t* phases, uint32_t* noises, RingCarry& ring,
                           uint16_t frames, bool external_input) {
    if constexpr (FixedCount != 0) {
        RingMember<Policy> local[FixedCount];
        uint32_t phase[FixedCount];
        for (uint8_t member = 0; member < FixedCount; ++member) {
            local[member] = members[member];
            phase[member] = phases[member];
        }
        render_ring_loop<Policy, FixedCount, Swept>(local, FixedCount, fed, phase, nullptr, ring, frames,
                                                    external_input);
        for (uint8_t member = 0; member < FixedCount; ++member) phases[member] = phase[member];
    } else {
        RingMember<Policy> local[fm_operator_count];
        uint32_t phase[fm_operator_count];
        uint32_t noise[fm_operator_count];
        for (uint8_t member = 0; member < count; ++member) {
            local[member] = members[member];
            phase[member] = phases[member];
            noise[member] = noises[member];
        }
        render_ring_loop<Policy, 0, Swept>(local, count, fed, phase, noise, ring, frames, external_input);
        for (uint8_t member = 0; member < count; ++member) {
            phases[member] = phase[member];
            noises[member] = noise[member];
        }
    }
}

template<class Wave0, class Wave1, bool Swept, class Fed0, class Fed1, class ExternalInput>
[[gnu::always_inline]] inline void FmSource::render_pair_ring_body(
    RingMemberCommon m0, Wave0 w0, RingMemberCommon m1, Wave1 w1,
    Fed0 fed0, Fed1 fed1, ExternalInput external_input,
    uint32_t& phase0, uint32_t& phase1, RingCarry& ring, uint16_t frames) {
    float* __restrict__ lane0 = m0.lane;
    float* __restrict__ lane1 = m1.lane;
    const float* __restrict__ root0 = m0.root;
    const float* __restrict__ root1 = m1.root;
    const float ratio0 = m0.ratio;
    const float ratio1 = m1.ratio;
    const Ramp env0 = m0.envelope;
    const Ramp env1 = m1.envelope;
    const Ramp next0 = m0.next;
    const Ramp sweep0 = m0.sweep;
    const Ramp sweep1 = m1.sweep;
    const bool chained0 = m0.chained;
    const Ramp loop = ring.loop;
    const Ramp feedback = ring.feedback;
    const bool looped = ring.looped;
    const bool last_active = ring.last_active;
    const bool same_root = root0 == root1;
    float older = ring.older;
    float newer = ring.newer;
    float previous = ring.previous;
    float latest = ring.latest;
    uint32_t p0 = phase0;
    uint32_t p1 = phase1;
    float position = 0;
#pragma GCC unroll 1
    for (uint16_t frame = 0; frame < frames; ++frame, position += 1) {
        float carry = looped ? (loop.from + loop.step * position) * feedback_average * (older + newer) : 0;
        const float base0 = root0[frame];
        const float base1 = same_root ? base0 : root1[frame];
        const float r0 = Swept ? base0 * (sweep0.from + sweep0.step * position) : base0;
        float in0 = carry;
        if constexpr (std::is_same_v<ExternalInput, std::true_type>) in0 = lane0[frame] + carry;
        else if constexpr (!std::is_same_v<ExternalInput, std::false_type>)
            if (external_input) in0 = lane0[frame] + carry;
        const auto prod0 = step_operator(
            r0, ratio0, in0, env0, position,
            fed0, feedback, p0, previous, latest,
            [&](uint32_t updated_phase, float pos) { return w0.sample(updated_phase, pos); });
        lane0[frame] = prod0.tap;
        carry = chained0 ? (next0.from + next0.step * position) * prod0.drive : 0;

        const float r1 = Swept ? base1 * (sweep1.from + sweep1.step * position) : base1;
        float in1 = carry;
        if constexpr (std::is_same_v<ExternalInput, std::true_type>) in1 = lane1[frame] + carry;
        else if constexpr (!std::is_same_v<ExternalInput, std::false_type>)
            if (external_input) in1 = lane1[frame] + carry;
        const auto prod1 = step_operator(
            r1, ratio1, in1, env1, position,
            fed1, feedback, p1, previous, latest,
            [&](uint32_t updated_phase, float pos) { return w1.sample(updated_phase, pos); });
        lane1[frame] = prod1.tap;
        older = newer;
        newer = last_active ? prod1.drive : 0;
    }
    phase0 = p0;
    phase1 = p1;
    ring.older = older;
    ring.newer = newer;
    ring.previous = previous;
    ring.latest = latest;
}

template<class Wave0, class Wave1, bool Swept>
void FmSource::render_pair_ring(const RingMemberCommon& m0, const Wave0& w0,
                                const RingMemberCommon& m1, const Wave1& w1,
                                uint8_t fed, uint32_t& phase0, uint32_t& phase1,
                                RingCarry& ring, uint16_t frames, bool external_input) {
    if (!external_input && fed >= pair_ring) {
        render_pair_ring_body<Wave0, Wave1, Swept>(
            m0, w0, m1, w1, std::false_type{}, std::false_type{}, std::false_type{},
            phase0, phase1, ring, frames);
    } else if (external_input && fed == 1) {
        render_pair_ring_body<Wave0, Wave1, Swept>(
            m0, w0, m1, w1, std::false_type{}, std::true_type{}, std::true_type{},
            phase0, phase1, ring, frames);
    } else {
        render_pair_ring_body<Wave0, Wave1, Swept>(
            m0, w0, m1, w1, fed == 0, fed == 1, external_input,
            phase0, phase1, ring, frames);
    }
}

[[gnu::always_inline]] inline void FmSource::adopt_targets(const FmSourceValues& values) {
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        level_[op] = values.operators[op].level;
        for (uint8_t destination = 0; destination < fm_operator_count; ++destination)
            route_[op][destination] = values.routes[op][destination];
    }
    feedback_ = values.feedback;
}

bool FmSource::render(const FmSourceValues& values, const FmOperatorSpan (&envelopes)[fm_operator_count],
                      const float* const (&roots)[fm_operator_count], bool decide,
                      uint16_t frames, float* output, FmSourceScratch& scratch) {
    if (frames == 0 || frames > SLATE_AUDIO_BLOCK_FRAMES || output == nullptr) return false;
    for (const float* root : roots)
        if (root == nullptr) return false;
    for (uint8_t op = 0; op < fm_operator_count; ++op)
        if (noise_[op] == 0) noise_[op] = noise_operator_seed(op);
    if (!started_) {
        adopt_targets(values);
        algorithm_ = values.algorithm;
        feedback_operator_ = values.feedback_operator;
        started_ = true;
    }
    if (values.algorithm != algorithm_) {
        clear_drive_history();
        algorithm_ = values.algorithm;
    }
    if (values.feedback_operator != feedback_operator_) {
        for (auto& value : history_) value = 0;
        feedback_operator_ = values.feedback_operator;
    }
    const float reciprocal = oscillator_bipolar_positive / static_cast<float>(frames);
    const auto ramp = [reciprocal](float from, float to) { return Ramp{from, (to - from) * reciprocal}; };
    const auto& algorithm = fm_algorithms[values.algorithm];
    const Ramp feedback = ramp(feedback_, values.feedback);
    const uint8_t feedback_op = feedback.from != 0 || values.feedback != 0 ? values.feedback_operator
                                                                           : fm_operator_count;

    /* A route is live when the algorithm has it and its depth is nonzero across the span. An operator
     * is rendered when it is audible or drives a rendered operator through a live route. */
    uint8_t enveloped = 0;
    uint8_t audible = 0;
    uint8_t live[fm_operator_count]{};
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        const auto& target = values.operators[op];
        if ((envelopes[op].envelope_from != 0 || envelopes[op].envelope_to != 0) &&
            (target.waveform != static_cast<uint8_t>(FmWaveform::wavetable) || envelopes[op].bank != nullptr))
            enveloped = static_cast<uint8_t>(enveloped | bit(op));
        if (level_[op] != 0 || target.level != 0) audible = static_cast<uint8_t>(audible | bit(op));
        for (uint32_t candidates = static_cast<uint32_t>(algorithm.destinations[op] | algorithm.delayed[op]);
             candidates != 0; candidates &= candidates - 1u) {
            const auto destination = static_cast<uint8_t>(__builtin_ctz(candidates));
            if (route_[op][destination] != 0 || values.routes[op][destination] != 0)
                live[op] = static_cast<uint8_t>(live[op] | bit(destination));
        }
    }
    uint8_t needed = static_cast<uint8_t>(enveloped & audible);
    for (uint8_t pass = 0; pass < fm_operator_count; ++pass) {
        uint8_t next = needed;
        for (uint8_t op = 0; op < fm_operator_count; ++op)
            if ((enveloped & bit(op)) != 0 && (live[op] & needed) != 0) next = static_cast<uint8_t>(next | bit(op));
        if (next == needed) break;
        needed = next;
    }

    for (uint16_t frame = 0; frame < frames; ++frame) output[frame] = 0;
    uint8_t lane_dirty = 0;

    OperatorSpan spans[fm_operator_count];
    RouteRamps routes;
    uint8_t routed[fm_operator_count];
    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        const auto& target = values.operators[op];
        const auto wave = static_cast<FmWaveform>(target.waveform);
        auto& span = spans[op];
        span.envelope = ramp(envelopes[op].envelope_from, envelopes[op].envelope_to);
        span.level = ramp(level_[op], target.level);
        span.sweep = {envelopes[op].sweep_from, envelopes[op].sweep_step};
        span.swept = span.sweep.from != oscillator_bipolar_positive || span.sweep.step != 0;
        span.ratio = target.ratio;
        span.root = roots[op];
        span.waveform = wave;
        auto& params = span.wave;
        params.rows.fading = false;
        if ((needed & bit(op)) != 0) {
            if (uses_rows(wave)) params.rows = select_rows(op, wave, envelopes[op], decide);
            else if (wave == FmWaveform::acid_square) {
                const float initial_root = span.swept ? roots[op][0] * span.sweep.from : roots[op][0];
                params.shape = acid_saw_square_shape(initial_root * target.ratio * hz_per_phase_increment);
            }
            if (wave == FmWaveform::pulse) params = pulse_params(params, target.pulse_width);
        } else {
            rows_held_ = static_cast<uint8_t>(rows_held_ & ~bit(op));
        }
        routed[op] = static_cast<uint8_t>(live[op] & needed);
        for (uint32_t targets = routed[op]; targets != 0; targets &= targets - 1u) {
            const auto destination = static_cast<uint8_t>(__builtin_ctz(targets));
            routes[op][destination] = ramp(route_[op][destination], values.routes[op][destination]);
        }
        if ((needed & bit(op)) == 0) {
            if (op == values.feedback_operator)
                for (auto& value : history_) value = 0;
            for (auto& drive : drive_history_[op]) drive = 0;
        }
    }

    for (uint8_t op = 0; op < fm_operator_count; ++op) {
        const uint8_t last = algorithm.group_last[op];
        if (last != op) {
            render_group(algorithm, op, last, needed, routed, spans, routes, feedback_op, feedback, frames,
                         output, scratch, lane_dirty);
            op = last;
            continue;
        }
        if ((needed & bit(op)) == 0) continue;
        if ((lane_dirty & bit(op)) == 0)
            for (uint16_t frame = 0; frame < frames; ++frame) scratch.input[op][frame] = 0;
        const auto& span = spans[op];
        const float* input = scratch.input[op];
        const auto run = [&](auto wave, auto fed) {
            render_operator<decltype(wave)::value, decltype(fed)::value>(op, span, feedback, frames,
                input, output, scratch.drive);
        };
        const auto dispatch = [&](auto wave) {
            if (op == feedback_op) run(wave, std::true_type{});
            else run(wave, std::false_type{});
        };
        switch (span.waveform) {
        case FmWaveform::sine: dispatch(std::integral_constant<FmWaveform, FmWaveform::sine>{}); break;
        case FmWaveform::half_sine: dispatch(std::integral_constant<FmWaveform, FmWaveform::half_sine>{}); break;
        case FmWaveform::abs_sine: dispatch(std::integral_constant<FmWaveform, FmWaveform::abs_sine>{}); break;
        case FmWaveform::quant_sine: dispatch(std::integral_constant<FmWaveform, FmWaveform::quant_sine>{}); break;
        case FmWaveform::saw: dispatch(std::integral_constant<FmWaveform, FmWaveform::saw>{}); break;
        case FmWaveform::pulse: dispatch(std::integral_constant<FmWaveform, FmWaveform::pulse>{}); break;
        case FmWaveform::acid_square: dispatch(std::integral_constant<FmWaveform, FmWaveform::acid_square>{}); break;
        case FmWaveform::wavetable: dispatch(std::integral_constant<FmWaveform, FmWaveform::wavetable>{}); break;
        case FmWaveform::noise: dispatch(std::integral_constant<FmWaveform, FmWaveform::noise>{}); break;
        }
        const uint8_t destinations = static_cast<uint8_t>(algorithm.destinations[op] & routed[op]);
        for (uint8_t destination = static_cast<uint8_t>(op + 1u); destination < fm_operator_count; ++destination) {
            if ((destinations & bit(destination)) == 0) continue;
            const bool first_write = (lane_dirty & bit(destination)) == 0;
            lane_dirty = static_cast<uint8_t>(lane_dirty | bit(destination));
            accumulate_route(scratch.input[destination], first_write, routes[op][destination], frames,
                [&](uint16_t frame, float) { return scratch.drive[frame]; });
        }
    }
    adopt_targets(values);
    for (uint8_t op = 0; op < fm_operator_count; ++op)
        if ((rows_held_ & bit(op)) != 0) row_level_advance(rows_[op], frames);
    return true;
}
}
