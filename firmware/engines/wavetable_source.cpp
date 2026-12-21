/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "wavetable_source.h"
#include <type_traits>
#include "audio_cadence.h"
#include "oscillator_phase.h"
#include "oscillator_waveforms.h"
#include "parameters.h"
#include "wavetable_frame_reader.h"

namespace slate {
namespace {
constexpr uint8_t second_oscillator_slot = 1;
static_assert(wavetable_oscillator_count == second_oscillator_slot + 1);
constexpr int32_t fade_fraction_step = pcm_fraction_scale / (SLATE_AUDIO_BLOCK_FRAMES - 1);
constexpr uint8_t block_frame_bits = 5;
constexpr uint8_t frame_ramp_fraction_bits = 24;
static_assert(SLATE_AUDIO_BLOCK_FRAMES == (1 << block_frame_bits));
static_assert(static_cast<int64_t>(wavetable_format::morph_frames - 1) *
              (SLATE_AUDIO_BLOCK_FRAMES + 1) * (INT64_C(1) << (frame_ramp_fraction_bits - block_frame_bits))
              <= INT32_MAX);
constexpr float wavetable_mix_gain = 0.25f;
constexpr float unit_fraction = 1.0f;
constexpr float maximum_fm_index = 8.0f;
constexpr float largest_below_one = 0.99999994f;  // cycles; the largest binary32 below one cycle
constexpr float half_cycle = 0.5f;
constexpr float sync_ratio_span = 7.0f;           // extra read-window repetitions per cycle at full SYNC
constexpr uint8_t sync_multiplier_fraction_bits = 16;
constexpr float sync_multiplier_scale = static_cast<float>(1u << sync_multiplier_fraction_bits);
constexpr float pwm_duty_span = 0.45f;            // cycles of duty offset from one half at full PWM
constexpr int quantize_bits_maximum = 10;         // phase bits kept at the lightest QUANT
constexpr float quantize_bits_span = 8.0f;        // bits removed from that at full QUANT
constexpr uint8_t last_warp_mode = SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_QUANT;
static_assert(last_warp_mode == SLATE_PARAMETER_ENGINE_WT_OSC2_WARP_MODE_QUANT);
constexpr float pcm16_mix_gain = wavetable_mix_gain / (pcm16_sign_bit * pcm_interpolation_scale);
constexpr float pcm16_sample_normalization =
    unit_fraction / static_cast<float>(pcm16_sign_bit * pcm_interpolation_scale);

constexpr const uint32_t* row_uppers = wavetable_format::row_upper_increment;
constexpr uint8_t stored_row_count = wavetable_format::row_count;

uint8_t safe_row(const WavetableBank& bank, uint32_t magnitude) {
    return bank.stored_row(row_select(row_uppers, stored_row_count, magnitude));
}

bool unit_value(float value) { return value >= 0 && value <= 1; }
bool warp_value(float value) { return value >= -1 && value <= 1; }
bool fm_index_value(float value) { return value >= -maximum_fm_index && value <= maximum_fm_index; }

struct SampleRamp {
    float from;
    float target;
    float increment;
    uint8_t start_frame;
    uint8_t duration;
    bool moving;

    float value(uint16_t frame) const {
        if (!moving) return target;
        if (frame < start_frame) return from;
        const auto elapsed = static_cast<uint8_t>(frame - start_frame + 1);
        return elapsed == duration ? target : from + increment * static_cast<float>(elapsed);
    }
};

SampleRamp sample_ramp(float from, float target, uint8_t start_frame) {
    const auto duration = static_cast<uint8_t>(SLATE_AUDIO_BLOCK_FRAMES - start_frame);
    const float increment = (target - from) / static_cast<float>(duration);
    return {from, target, increment, start_frame, duration, from != target};
}

uint32_t cycles_to_phase(float cycles) {
    return static_cast<uint32_t>((cycles < largest_below_one ? cycles : largest_below_one) *
                                 static_cast<float>(oscillator_phase_period));
}

[[gnu::always_inline]] inline uint32_t bend_phase(uint32_t phase, float amount) {
    const float position = static_cast<float>(phase) * oscillator_phase_to_cycles;
    const float displacement = amount * position * (unit_fraction - position) *
        static_cast<float>(oscillator_phase_period);
    return phase + static_cast<uint32_t>(static_cast<int32_t>(displacement));
}

/* Every mode leaves the phase unchanged at zero amount. The sign of MIRROR, SYNC and PWM selects the
 * direction; QUANT uses the magnitude. */
[[gnu::noinline]] uint32_t shaped_phase(uint8_t mode, uint32_t phase, float amount) {
    const float magnitude = std::fabs(amount);
    const float position = static_cast<float>(phase) * oscillator_phase_to_cycles;
    switch (mode) {
    case SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_MIRROR: {
        const float split = unit_fraction - magnitude * half_cycle;
        const float from = amount < 0 ? unit_fraction - position : position;
        const float mapped = from < split ? from : split * (unit_fraction - from) / (unit_fraction - split);
        return cycles_to_phase(amount < 0 ? unit_fraction - mapped : mapped);
    }
    case SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_SYNC: {
        const auto multiplier = static_cast<uint32_t>((unit_fraction + sync_ratio_span * magnitude) *
                                                      sync_multiplier_scale);
        const auto wrapped = static_cast<uint32_t>(
            (static_cast<uint64_t>(phase) * multiplier) >> sync_multiplier_fraction_bits);
        return amount < 0 ? 0u - wrapped : wrapped;
    }
    case SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_PWM: {
        const float duty = half_cycle + pwm_duty_span * amount;
        return cycles_to_phase(position < duty ? half_cycle * position / duty :
            half_cycle + half_cycle * (position - duty) / (unit_fraction - duty));
    }
    case SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_QUANT: {
        const int bits = quantize_bits_maximum - static_cast<int>(quantize_bits_span * magnitude + half_cycle);
        const uint32_t kept = ~(UINT32_MAX >> bits);
        return (phase & kept) | (~kept >> 1);
    }
    default:
        return phase;
    }
}

[[gnu::always_inline]] inline uint32_t warp_phase(uint8_t mode, uint32_t phase, float amount) {
    if (amount == 0) return phase;
    return mode == SLATE_PARAMETER_ENGINE_WT_OSC1_WARP_MODE_BEND ? bend_phase(phase, amount) :
        shaped_phase(mode, phase, amount);
}

template <typename RetiringSample, typename TargetSample>
[[gnu::always_inline]] inline int32_t fade_sample(uint16_t frame, RetiringSample retiring, TargetSample target) {
    if (frame + 1 == SLATE_AUDIO_BLOCK_FRAMES) return target();
    const int32_t from = retiring();
    if (frame == 0) return from;
    const int32_t to = target();
    return wavetable_interpolate(from, to - from, frame * fade_fraction_step);
}

int32_t frame_coordinate(float position, uint16_t last_frame) {
    constexpr uint8_t coordinate_bits = frame_ramp_fraction_bits - block_frame_bits;
    constexpr uint8_t shift = pcm_fraction_bits - coordinate_bits;
    const auto fraction = static_cast<uint32_t>(position * pcm_fraction_scale);
    const uint64_t coordinate = static_cast<uint64_t>(fraction) * last_frame;
    return static_cast<int32_t>((coordinate + (UINT32_C(1) << (shift - 1))) >> shift);
}
}

void WavetableSource::FrameRamp::advance() {
    position += step;
    error += remainder;
    if (error >= denominator) {
        ++position;
        error -= denominator;
    } else if (error <= -static_cast<int32_t>(denominator)) {
        --position;
        error += denominator;
    }
}

WavetableSource::FrameRamp WavetableSource::Bank::ramp(ControlRamp position,
                                                      uint8_t start_frame,
                                                      uint16_t frame_offset) const {
    const uint16_t last = descriptor.frames - 1;
    const int32_t previous = frame_coordinate(position.previous, last);
    const int32_t target = frame_coordinate(position.target, last);
    const auto denominator = static_cast<uint16_t>(SLATE_AUDIO_BLOCK_FRAMES - start_frame);
    const auto elapsed = static_cast<uint16_t>(frame_offset - start_frame + 1);
    const int32_t scaled_delta = (target - previous) * SLATE_AUDIO_BLOCK_FRAMES;
    const int32_t step = scaled_delta / denominator;
    const int32_t remainder = scaled_delta % denominator;
    const int32_t accumulated_remainder = remainder * elapsed;
    const int32_t ramp_position = previous * SLATE_AUDIO_BLOCK_FRAMES +
        step * elapsed + accumulated_remainder / denominator;
    const int32_t error = accumulated_remainder % denominator;
    return {ramp_position, step, remainder, error, denominator};
}

[[gnu::always_inline]] inline WavetableSource::FrameSelection WavetableSource::Bank::blend(int32_t position) const {
    const auto coordinate = static_cast<uint32_t>(position);
    const uint32_t row = coordinate >> frame_ramp_fraction_bits;
    const uint32_t fraction = (coordinate << (oscillator_phase_word_bits - frame_ramp_fraction_bits)) >> 1;
    return {row * samples * wavetable_format::pcm_sample_bytes,
            static_cast<int32_t>(fraction)};
}

WavetableSource::FrameSelection WavetableSource::Bank::select(float position) const {
    return blend(frame_coordinate(position, descriptor.frames - 1) * SLATE_AUDIO_BLOCK_FRAMES);
}

void WavetableSource::Bank::prepare(const WavetableBank& bank, uint8_t stored_row) {
    descriptor = bank;
    level = bank.stored_row(stored_row);
    samples = static_cast<uint16_t>(bank.row_samples(level));
    pcm = bank.row_pcm(level);
    phase_shift = static_cast<uint8_t>(__builtin_clz(uint32_t{samples} - 1));
    fraction_shift = oscillator_phase_word_bits - phase_shift;
}

void WavetableSource::Bank::move_to(uint8_t stored_row) {
    const uint32_t previous_stride = uint32_t{samples} * wavetable_format::pcm_sample_bytes;
    const auto held = steady;
    prepare(descriptor, stored_row);
    steady = {held.byte_offset / previous_stride * samples * wavetable_format::pcm_sample_bytes, held.fraction};
}

void WavetableSource::Bank::keep_safe(uint32_t magnitude) {
    if (magnitude > row_uppers[level]) move_to(safe_row(descriptor, magnitude));
}

[[gnu::always_inline]] inline WavetableCycleTaps WavetableSource::Bank::taps(uint32_t phase) const {
    return wavetable_phase_taps(phase, phase_shift, fraction_shift, samples - 1);
}

[[gnu::always_inline]] inline int32_t WavetableSource::Bank::lookup(WavetableCycleTaps cycle, FrameBlend blend) {
    return wavetable_cycle_sample(blend.row, cycle.index, cycle.next, cycle.fraction);
}

[[gnu::always_inline]] inline int32_t WavetableSource::Bank::morph(WavetableCycleTaps cycle, FrameBlend blend,
                                                                 uint32_t cycle_samples) {
    const int32_t first = lookup(cycle, blend);
    const auto* adjacent = blend.row + cycle_samples * wavetable_format::pcm_sample_bytes;
    const int32_t second = wavetable_cycle_sample(adjacent, cycle.index, cycle.next, cycle.fraction);
    return wavetable_interpolate(first, second - first, blend.fraction);
}

[[gnu::always_inline]] inline int32_t WavetableSource::Bank::sample(WavetableCycleTaps cycle, FrameBlend blend) const {
    return blend.fraction == 0 ? lookup(cycle, blend) : morph(cycle, blend, samples);
}

struct WavetableSource::LaneSpan {
    const WavetablePhaseFrame* pitch;
    float* output;
    uint16_t frames;
    uint16_t frame_offset;
    uint16_t pitch_step;
    uint8_t lane;
    bool add;
    float gain;
    float gain_step;
    float previous_gain;
    uint8_t gain_start_frame;
    SampleRamp phase_warp;
    uint8_t warp_mode;
    uint32_t phase;

    template <typename Sample>
    [[gnu::always_inline]] inline void accumulate(Sample sample) {
        const auto input = *this;
        const auto run = [&](auto append) {
            uint32_t at = input.phase;
            const auto write = [&](uint16_t i, uint16_t frame, float level) __attribute__((always_inline)) {
                const float warp = phase_warp.value(frame);
                const float value = level *
                    static_cast<float>(sample(warp_phase(input.warp_mode, at, warp), frame));
                if constexpr (decltype(append)::value) input.output[i] += value;
                else input.output[i] = value;
            };
            if (input.pitch_step == 0 && input.gain_step == 0) {
                const uint32_t increment = input.pitch->increments[input.lane];
                for (uint16_t i = 0; i < input.frames; ++i) {
                    write(i, input.frame_offset + i, input.gain);
                    at += increment;
                }
            } else {
                const auto* increments = input.pitch;
                for (uint16_t i = 0; i < input.frames; ++i) {
                    const uint16_t frame = input.frame_offset + i;
                    const float level = frame + 1 == SLATE_AUDIO_BLOCK_FRAMES ?
                        input.gain : input.previous_gain +
                            (frame - input.gain_start_frame + 1) * input.gain_step;
                    write(i, frame, level);
                    at += increments->increments[input.lane];
                    increments += input.pitch_step;
                }
            }
            phase = at;
        };
        if (input.add) run(std::true_type{});
        else run(std::false_type{});
    }
};

[[gnu::noinline]] void WavetableSource::Bank::render_fixed(FrameBlend blend, LaneSpan& span) const {
    if (blend.fraction == 0) {
        span.accumulate([&](uint32_t at, uint16_t) { return lookup(taps(at), blend); });
    } else {
        span.accumulate([&](uint32_t at, uint16_t) { return morph(taps(at), blend, samples); });
    }
}

bool WavetableSource::begin_block(const WavetableSourceValues& values, bool sounding,
                                  const WavetableSourceActivity& activity, const WavetableRowHint& hint) {
    if (!fm_index_value(values.fm_depth) || !unit_value(values.ring_mod) ||
        !unit_value(values.sub.level)) return false;
    for (const auto& osc : values.oscillators)
        if (osc.bank.pcm == nullptr || !unit_value(osc.position) || !unit_value(osc.level) ||
            !unit_value(osc.start_phase) || !warp_value(osc.phase_warp) || osc.warp_mode > last_warp_mode) return false;
    if (sounding && (fading_[0] || fading_[1])) return false;

    const bool initialized_source = committed_[0].descriptor.pcm != nullptr;
    for (uint8_t i = 0; i < wavetable_oscillator_count; ++i) {
        auto& committed = committed_[i];
        auto& retiring = retiring_[i];
        auto& osc = oscillators_[i];
        const auto& target = values.oscillators[i];
        const bool initialized = committed.descriptor.pcm != nullptr;
        const float position = target.bank.frames > 1 ? target.position : 0;
        const bool scanning = initialized && committed.descriptor.frames > 1 && target.bank.frames > 1;
        osc.position = {scanning ? osc.position.target : position, position};
        osc.level = {initialized ? osc.level.target : target.level, target.level};
        set_ramp_start_frame(i, false, 0);
        set_ramp_start_frame(i, true, 0);
        osc.phase_warp = {initialized ? osc.phase_warp.target : target.phase_warp, target.phase_warp};
        phase_warp_start_frames_[i] = 0;
        warp_modes_[i] = target.warp_mode;
        const bool fm_active = fm_depth_.target != 0 || values.fm_depth != 0 || activity.fm_depth;
        const bool ring_active = ring_mod_.target != 0 || values.ring_mod != 0 || activity.ring_mod;
        const bool audible = osc.level.previous != 0 || osc.level.target != 0 ||
            activity.oscillator_level[i] || ring_active ||
            (i == wavetable_oscillator_2 && fm_active && committed.descriptor.pcm != nullptr);
        const bool changed = !target.bank.same_sound(committed.descriptor);
        bank_fading_[i] = changed && initialized && sounding && audible;
        fading_[i] = bank_fading_[i];
        if (fading_[i]) retiring = committed;
        else if (!changed && target.bank.pcm != committed.descriptor.pcm) committed.prepare(target.bank, committed.level);
        const uint32_t magnitude = hint.increment[i];
        if (changed) {
            committed.prepare(target.bank, safe_row(target.bank, magnitude));
            // An edit fade suppresses row fades; only an unsafe row is dropped.
            if (fading_[i]) retiring.keep_safe(magnitude);
        } else {
            const uint8_t start = committed.descriptor.start_level;
            const auto count = static_cast<uint8_t>(stored_row_count - start);
            RowLevel decided = row_level_adopt(row_uppers + start, count, magnitude);
            if (sounding && audible) {
                decided = {static_cast<uint8_t>(committed.level - start), row_none, 0, row_magnitude_[i]};
                row_level_decide(decided, row_uppers + start, count, magnitude);
            }
            const auto row = static_cast<uint8_t>(start + decided.current);
            if (row != committed.level) {
                if (decided.fading()) {
                    retiring = committed;
                    fading_[i] = true;
                }
                committed.move_to(row);
            }
        }
        row_magnitude_[i] = magnitude;
        committed.steady = committed.select(position);
        if (fading_[i] && scanning) retiring.steady = retiring.select(position);
    }
    fm_depth_ = {initialized_source ? fm_depth_.target : values.fm_depth, values.fm_depth};
    ring_mod_ = {initialized_source ? ring_mod_.target : values.ring_mod, values.ring_mod};
    sub_.level = {initialized_source ? sub_.level.target : values.sub.level, values.sub.level};
    sub_.level_start_frame = 0;
    if (!initialized_source) sub_.direct_weight = values.sub.direct ? direct_unit_weight : 0;
    sub_.shape = values.sub.shape;
    sub_.direct = values.sub.direct;
    fm_start_frame_ = 0;
    ring_start_frame_ = 0;
    next_frame_ = 0;
    return true;
}

uint8_t WavetableSource::ramp_start_frame(uint8_t oscillator, bool level) const {
    const uint8_t slot = static_cast<uint8_t>(oscillator * wavetable_ramp_slots_per_oscillator +
                                              (level ? 1 : 0));
    return ramp_start_frames_[slot];
}

void WavetableSource::set_ramp_start_frame(uint8_t oscillator, bool level, uint8_t frame) {
    const uint8_t slot = static_cast<uint8_t>(oscillator * wavetable_ramp_slots_per_oscillator +
                                              (level ? 1 : 0));
    ramp_start_frames_[slot] = frame;
}

float WavetableSource::ramp_value(ControlRamp ramp, uint8_t start_frame, uint16_t frame) {
    const uint16_t duration = static_cast<uint16_t>(SLATE_AUDIO_BLOCK_FRAMES - start_frame);
    const uint16_t elapsed = static_cast<uint16_t>(frame - start_frame + 1);
    if (elapsed == duration) return ramp.target;
    const float fraction = static_cast<float>(elapsed) / static_cast<float>(duration);
    return ramp.previous + (ramp.target - ramp.previous) * fraction;
}

void WavetableSource::retarget_ramp(ControlRamp& ramp, uint8_t& start_frame, float target,
                                    uint16_t frame_offset) {
    if (ramp.target == target) return;
    ramp = {frame_offset == start_frame ? ramp.previous :
            ramp_value(ramp, start_frame, static_cast<uint16_t>(frame_offset - 1)), target};
    start_frame = static_cast<uint8_t>(frame_offset);
}

bool WavetableSource::retarget_block(const WavetableSourceValues& values, uint16_t frame_offset) {
    if (committed_[0].descriptor.pcm == nullptr || frame_offset < next_frame_ ||
        frame_offset >= SLATE_AUDIO_BLOCK_FRAMES || !unit_value(values.sub.level)) return false;
    for (uint8_t index = 0; index < wavetable_oscillator_count; ++index) {
        const auto& target = values.oscillators[index];
        if (!unit_value(target.position) || !unit_value(target.level) || !unit_value(target.start_phase) ||
            !warp_value(target.phase_warp) || !fm_index_value(values.fm_depth) || !unit_value(values.ring_mod)) return false;
    }

    for (uint8_t index = 0; index < wavetable_oscillator_count; ++index) {
        auto& oscillator = oscillators_[index];
        const auto& target = values.oscillators[index];
        const uint8_t warp_start_frame = phase_warp_start_frames_[index];
        if (oscillator.phase_warp.target != target.phase_warp) {
            const float current = frame_offset == warp_start_frame ? oscillator.phase_warp.previous :
                ramp_value(oscillator.phase_warp, warp_start_frame,
                           static_cast<uint16_t>(frame_offset - 1));
            oscillator.phase_warp = {current, target.phase_warp};
            phase_warp_start_frames_[index] = static_cast<uint8_t>(frame_offset);
        }
        const uint8_t position_start_frame = ramp_start_frame(index, false);
        if (committed_[index].descriptor.frames > 1 && oscillator.position.target != target.position) {
            const float current = frame_offset == position_start_frame ?
                oscillator.position.previous :
                ramp_value(oscillator.position, position_start_frame,
                           static_cast<uint16_t>(frame_offset - 1));
            oscillator.position = {current, target.position};
            set_ramp_start_frame(index, false, static_cast<uint8_t>(frame_offset));
            committed_[index].steady = committed_[index].select(target.position);
            if (fading_[index] && retiring_[index].descriptor.frames > 1)
                retiring_[index].steady = retiring_[index].select(target.position);
        }
        const uint8_t level_start_frame = ramp_start_frame(index, true);
        if (oscillator.level.target != target.level) {
            const float current = frame_offset == level_start_frame ?
                oscillator.level.previous :
                ramp_value(oscillator.level, level_start_frame,
                           static_cast<uint16_t>(frame_offset - 1));
            oscillator.level = {current, target.level};
            set_ramp_start_frame(index, true, static_cast<uint8_t>(frame_offset));
        }
    }
    retarget_ramp(fm_depth_, fm_start_frame_, values.fm_depth, frame_offset);
    retarget_ramp(ring_mod_, ring_start_frame_, values.ring_mod, frame_offset);
    retarget_ramp(sub_.level, sub_.level_start_frame, values.sub.level, frame_offset);
    return true;
}

void WavetableSource::restart_phase(const WavetableSourceValues& values) {
    for (uint8_t i = 0; i < wavetable_oscillator_count; ++i) {
        const float phase = values.oscillators[i].start_phase;
        oscillators_[i].phase = phase >= unit_fraction ? 0u :
            static_cast<uint32_t>(phase * static_cast<float>(oscillator_phase_period));
    }
    sub_.phase = 0;
    sub_.rows = row_level_unheld;
    retriggered_ = true;
}

void WavetableSource::render_sub(const WavetablePhaseFrame* pitch, float* output, DirectLane* direct,
                                 uint16_t frames, uint16_t frame_offset, uint16_t pitch_step,
                                 const WavetableRowHint& hint) {
    uint32_t phase = sub_.phase;
    if (direct != nullptr) direct->active = false;
    if (sub_.level.previous == 0 && sub_.level.target == 0) {
        if (pitch_step == 0) phase += pitch->increments[wavetable_sub_lane] * frames;
        else for (uint16_t i = 0; i < frames; ++i) phase += pitch[i].increments[wavetable_sub_lane];
        sub_.phase = phase;
        sub_.rows = row_level_unheld;
        sub_.direct_weight = sub_.direct ? direct_unit_weight : 0;
        return;
    }
    const PackedRowBlend rows = builtin_saw_span(sub_.rows, {hint.sub, hint.decide}, frames);
    const SampleRamp level = sample_ramp(sub_.level.previous, sub_.level.target, sub_.level_start_frame);
    float* lane = nullptr;
    if (direct != nullptr && direct_routed(sub_.direct_weight, sub_.direct)) {
        direct->active = true;
        lane = direct->samples;
    }
    float weight = sub_.direct_weight;
    const auto run = [&](auto wave) {
        for (uint16_t i = 0; i < frames; ++i) {
            const float sample = wave(phase, static_cast<float>(i)) *
                (level.value(frame_offset + i) * wavetable_mix_gain);
            phase += pitch[i * pitch_step].increments[wavetable_sub_lane];
            if (lane == nullptr) {
                output[i] += sample;
                continue;
            }
            weight = direct_weight_next(weight, sub_.direct);
            lane[i] = sample * weight;
            output[i] += sample * (direct_unit_weight - weight);
        }
    };
    switch (sub_.shape) {
    case SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_TRIANGLE:
        run([](uint32_t word, float) { return oscillator_triangle_word(word); });
        break;
    case SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_SAW:
        run([&rows](uint32_t word, float position) { return rows.sample(word, position); });
        break;
    case SLATE_PARAMETER_ENGINE_WT_SUB_SHAPE_SQUARE:
        run([&rows](uint32_t word, float position) {
            return row_pulse_fraction(rows, word, row_half_duty_log2, row_half_duty_offset, position);
        });
        break;
    default:
        run([](uint32_t word, float) { return oscillator_sine_word(word); });
        break;
    }
    sub_.phase = phase;
    sub_.direct_weight = weight;
}

void WavetableSource::render_span(const WavetablePhaseFrame* pitch, float* output, uint16_t frames,
                                  uint16_t frame_offset, uint16_t pitch_step,
                                  WavetableSourceScratch& scratch) {
    const auto& first = oscillators_[wavetable_oscillator_1];
    const auto& second = oscillators_[wavetable_oscillator_2];
    const auto first_selection = committed_[wavetable_oscillator_1].steady;
    const auto second_selection = committed_[wavetable_oscillator_2].steady;
    const bool same_lookup_class = (first_selection.fraction == 0) == (second_selection.fraction == 0);
    const bool fused_steady_pair = pitch_step == 0 &&
        fm_depth_.previous == 0 && fm_depth_.target == 0 &&
        ring_mod_.previous == 0 && ring_mod_.target == 0 &&
        first.level.previous == first.level.target && second.level.previous == second.level.target &&
        first.position.previous == first.position.target && second.position.previous == second.position.target &&
        first.phase_warp.previous == 0 && first.phase_warp.target == 0 &&
        second.phase_warp.previous == 0 && second.phase_warp.target == 0 &&
        first.level.target != 0 && second.level.target != 0 &&
        !fading_[wavetable_oscillator_1] && !fading_[wavetable_oscillator_2] &&
        committed_[wavetable_oscillator_1].samples ==
            committed_[wavetable_oscillator_2].samples && same_lookup_class;
    if (fused_steady_pair) {
        uint32_t phases[wavetable_oscillator_count]{first.phase, second.phase};
        const float first_gain = first.level.target * pcm16_mix_gain;
        const float second_gain = second.level.target * pcm16_mix_gain;
        for (uint16_t index = 0; index < frames; ++index) {
            const auto first_sample = committed_[wavetable_oscillator_1].sample(
                committed_[wavetable_oscillator_1].taps(phases[wavetable_oscillator_1]),
                first_selection.view(committed_[wavetable_oscillator_1].pcm));
            const auto second_sample = committed_[wavetable_oscillator_2].sample(
                committed_[wavetable_oscillator_2].taps(phases[wavetable_oscillator_2]),
                second_selection.view(committed_[wavetable_oscillator_2].pcm));
            output[index] = first_sample * first_gain + second_sample * second_gain;
            phases[wavetable_oscillator_1] += pitch[0].increments[wavetable_oscillator_1];
            phases[wavetable_oscillator_2] += pitch[0].increments[wavetable_oscillator_2];
        }
        oscillators_[wavetable_oscillator_1].phase = phases[wavetable_oscillator_1];
        oscillators_[wavetable_oscillator_2].phase = phases[wavetable_oscillator_2];
        return;
    }
    const auto render_lane = [&](uint8_t lane, const WavetablePhaseFrame* lane_pitch,
                                 uint16_t lane_pitch_step, float* lane_output, bool add,
                                 bool apply_level, float gain_scale, bool force_sample) {
        auto& committed = committed_[lane];
        auto& retiring = retiring_[lane];
        auto& osc = oscillators_[lane];
        uint32_t phase = osc.phase;
        if (!force_sample && osc.level.previous == 0 && osc.level.target == 0) {
            if (lane_pitch_step == 0) phase += lane_pitch->increments[lane] * frames;
            else for (uint16_t i = 0; i < frames; ++i) phase += lane_pitch[i * lane_pitch_step].increments[lane];
            osc.phase = phase;
            return false;
        }

        const bool fading = fading_[lane];

        const float from_level = apply_level ? osc.level.previous : unit_fraction;
        const float target_level = apply_level ? osc.level.target : unit_fraction;
        const float gain = target_level * gain_scale;
        const uint8_t gain_start_frame = ramp_start_frame(lane, true);
        const uint16_t gain_ramp_frames = static_cast<uint16_t>(SLATE_AUDIO_BLOCK_FRAMES -
                                                                gain_start_frame);
        const float gain_step = (target_level - from_level) *
            (gain_scale / static_cast<float>(gain_ramp_frames));
        const float previous_gain = from_level * gain_scale;
        const SampleRamp phase_warp = sample_ramp(osc.phase_warp.previous, osc.phase_warp.target,
                                                   phase_warp_start_frames_[lane]);
        const bool moving = osc.position.previous != osc.position.target;
        const auto target_selection = committed.steady;
        const auto previous_selection = retiring.steady;
        const auto target = target_selection.view(committed.pcm);
        LaneSpan span{lane_pitch, lane_output, frames, frame_offset, lane_pitch_step, lane, add,
                      gain, gain_step, previous_gain, gain_start_frame, phase_warp, warp_modes_[lane], phase};

        if (fading && (bank_fading_[lane] || retiring.level != committed.level ||
                        target_selection.byte_offset != previous_selection.byte_offset ||
                        target_selection.fraction != previous_selection.fraction)) {
            const bool moving_previous = moving && retiring.descriptor.frames > 1;
            const bool same_cycle = retiring.samples == committed.samples;
            const bool same_geometry = same_cycle && retiring.descriptor.frames == committed.descriptor.frames;
            const auto previous = previous_selection.view(retiring.pcm);
            if (moving && moving_previous && same_geometry) {
                auto ramp = committed.ramp(osc.position, ramp_start_frame(lane, false), frame_offset);
                span.accumulate([&](uint32_t at, uint16_t frame) __attribute__((always_inline)) {
                    const auto selection = committed.blend(ramp.position);
                    ramp.advance();
                    const auto target_blend = selection.view(committed.pcm);
                    const auto taps = committed.taps(at);
                    return fade_sample(frame,
                        [&] { return retiring.sample(taps, selection.view(retiring.pcm)); },
                        [&] { return committed.sample(taps, target_blend); });
                });
            } else {
                auto target_ramp = moving
                    ? committed.ramp(osc.position, ramp_start_frame(lane, false), frame_offset) : FrameRamp{};
                auto previous_ramp = moving_previous
                    ? retiring.ramp(osc.position, ramp_start_frame(lane, false), frame_offset) : FrameRamp{};
                span.accumulate([&](uint32_t at, uint16_t frame) __attribute__((always_inline)) {
                    const auto selection = moving ? committed.blend(target_ramp.position) : target_selection;
                    const auto target_blend = moving ? selection.view(committed.pcm) : target;
                    if (moving) target_ramp.advance();
                    const auto target_taps = committed.taps(at);
                    return fade_sample(frame,
                        [&]() __attribute__((always_inline)) {
                            auto previous_blend = previous;
                            if (moving_previous) {
                                const auto retiring_selection = retiring.blend(previous_ramp.position);
                                previous_blend = retiring_selection.view(retiring.pcm);
                            }
                            previous_ramp.advance();
                            const auto previous_taps = same_cycle ? target_taps : retiring.taps(at);
                            return retiring.sample(previous_taps, previous_blend);
                        },
                        [&] { return committed.sample(target_taps, target_blend); });
                });
            }
        } else if (moving) {
            auto ramp = committed.ramp(osc.position, ramp_start_frame(lane, false), frame_offset);
            span.accumulate([&](uint32_t at, uint16_t) __attribute__((always_inline)) {
                const auto blend = committed.blend(ramp.position);
                ramp.advance();
                return committed.sample(committed.taps(at), blend.view(committed.pcm));
            });
        } else {
            committed.render_fixed(target, span);
        }
        osc.phase = span.phase;
        return true;
    };
    if (fm_depth_.previous != 0 || fm_depth_.target != 0 ||
        ring_mod_.previous != 0 || ring_mod_.target != 0) {
        const SampleRamp depth_ramp = sample_ramp(fm_depth_.previous, fm_depth_.target, fm_start_frame_);
        const SampleRamp ring_ramp = sample_ramp(ring_mod_.previous, ring_mod_.target, ring_start_frame_);
        const SampleRamp carrier_level = sample_ramp(oscillators_[0].level.previous,
            oscillators_[0].level.target, ramp_start_frame(0, true));
        const SampleRamp modulator_level = sample_ramp(oscillators_[1].level.previous,
            oscillators_[1].level.target, ramp_start_frame(1, true));
        render_lane(1, pitch, pitch_step, scratch.modulator, false, false,
                    pcm16_sample_normalization, true);
        const bool ring_active = ring_ramp.from != 0 || ring_ramp.target != 0;
        for (uint16_t index = 0; index < frames; ++index) {
            const uint16_t frame = frame_offset + index;
            const uint16_t pitch_index = pitch_step == 0 ? 0 : index * pitch_step;
            const auto base_increment = pitch[pitch_index].increments[0];
            const float index_value = depth_ramp.value(frame);
            auto& carrier_pitch = scratch.carrier_pitch[index];
            carrier_pitch = pitch[pitch_index];
            if (index_value == 0) carrier_pitch.increments[0] = base_increment;
            else {
                const float deviation = index_value * static_cast<float>(pitch[pitch_index].increments[1]) *
                    scratch.modulator[index];
                carrier_pitch.increments[0] = oscillator_signed_increment(
                    static_cast<float>(base_increment) + deviation);
            }
        }
        if (!render_lane(0, scratch.carrier_pitch, 1, output, false, false,
                         pcm16_sample_normalization, ring_active))
            for (uint16_t index = 0; index < frames; ++index) output[index] = 0;
        for (uint16_t index = 0; index < frames; ++index) {
            const uint16_t frame = frame_offset + index;
            const float carrier = output[index];
            const float modulator = scratch.modulator[index];
            const float level1 = carrier_level.value(frame);
            const float level2 = modulator_level.value(frame);
            const float ring = ring_ramp.value(frame);
            const float dry = level1 * carrier + level2 * modulator;
            output[index] = wavetable_mix_gain *
                (dry + ring * (carrier * modulator - dry));
        }
        return;
    }
    bool have_output = false;
    for (uint8_t lane = 0; lane < wavetable_oscillator_count; ++lane)
        have_output = render_lane(lane, pitch, pitch_step, output, have_output, true,
                                  pcm16_mix_gain, false) || have_output;
    if (!have_output) for (uint16_t i = 0; i < frames; ++i) output[i] = 0;
}

// A retrigger restarts phase, so its first span takes the safe row directly, richer or darker.
void WavetableSource::adopt_rows(const WavetableRowHint& hint) {
    for (uint8_t lane = 0; lane < wavetable_oscillator_count; ++lane) {
        committed_[lane].move_to(safe_row(committed_[lane].descriptor, hint.increment[lane]));
        row_magnitude_[lane] = hint.increment[lane];
        if (fading_[lane]) retiring_[lane].keep_safe(hint.increment[lane]);
    }
}

void WavetableSource::guard_rows(const WavetableRowHint& hint) {
    for (uint8_t lane = 0; lane < wavetable_oscillator_count; ++lane) {
        committed_[lane].keep_safe(hint.increment[lane]);
        if (fading_[lane]) retiring_[lane].keep_safe(hint.increment[lane]);
    }
}

bool WavetableSource::render(const WavetablePhaseFrame* pitch, float* output, uint16_t frames,
                            uint16_t frame_offset, bool constant_pitch, WavetableSourceScratch& scratch,
                            DirectLane* direct, const WavetableRowHint& hint) {
    if (committed_[0].descriptor.pcm == nullptr || committed_[1].descriptor.pcm == nullptr || pitch == nullptr || output == nullptr || frames == 0 ||
        frame_offset < next_frame_ || frame_offset >= SLATE_AUDIO_BLOCK_FRAMES ||
        frames > SLATE_AUDIO_BLOCK_FRAMES - frame_offset) return false;

    const uint16_t pitch_step = constant_pitch ? 0 : 1;
    if (retriggered_) {
        adopt_rows(hint);
        retriggered_ = false;
    } else {
        guard_rows(hint);
    }
    render_span(pitch, output, frames, frame_offset, pitch_step, scratch);
    render_sub(pitch, output, direct, frames, frame_offset, pitch_step, hint);
    next_frame_ = frame_offset + frames;
    if (next_frame_ == SLATE_AUDIO_BLOCK_FRAMES) {
        for (uint8_t lane = 0; lane < wavetable_oscillator_count; ++lane)
            fading_[lane] = bank_fading_[lane] = false;
    }
    return true;
}
}
