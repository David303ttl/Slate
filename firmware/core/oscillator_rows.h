/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_OSCILLATOR_ROWS_H
#define SLATE_OSCILLATOR_ROWS_H

#include <cstdint>
#include <type_traits>
#include "audio_cadence.h"
#include "builtin_saw_rows.h"
#include "oscillator_waveforms.h"
#include "wavetable_frame_reader.h"

namespace slate {
constexpr uint8_t row_none = UINT8_MAX;
constexpr uint8_t row_fade_frames = SLATE_AUDIO_BLOCK_FRAMES;
constexpr uint32_t row_up_numerator = 7;
constexpr uint32_t row_up_denominator = 8;
constexpr uint32_t row_down_numerator = 3;
constexpr uint32_t row_down_denominator = 4;
constexpr float row_fade_weight_step = 1.0f / static_cast<float>(row_fade_frames - 1);
constexpr float builtin_saw_sample_scale =
    1.0f / static_cast<float>(builtin_saw_unit_codes * pcm_interpolation_scale);

/* Row and fade state of one lookup lane across decision intervals. `retiring` is row_none outside a
 * fade; `progress` counts completed fade frames; `magnitude` is the last decision's magnitude. */
struct RowLevel {
    uint8_t current;
    uint8_t retiring;
    uint16_t progress;
    uint32_t magnitude;

    bool fading() const { return retiring != row_none; }
};
static_assert(std::has_unique_object_representations_v<RowLevel>, "byte-comparable row state");

inline uint8_t row_select(const uint32_t* uppers, uint8_t count, uint32_t magnitude) {
    uint8_t row = 0;
    while (row + 1 < count && magnitude > uppers[row]) ++row;
    return row;
}

inline bool row_crosses_up(uint32_t magnitude, uint32_t upper) {
    return static_cast<uint64_t>(magnitude) * row_up_denominator >= static_cast<uint64_t>(upper) * row_up_numerator;
}

inline bool row_below_down(uint32_t magnitude, uint32_t upper) {
    return static_cast<uint64_t>(magnitude) * row_down_denominator < static_cast<uint64_t>(upper) * row_down_numerator;
}

inline RowLevel row_level_adopt(const uint32_t* uppers, uint8_t count, uint32_t magnitude) {
    return {row_select(uppers, count, magnitude), row_none, 0, magnitude};
}

/* One decision from the maximum nominal increment magnitude of the interval. An unsafe row is dropped
 * at once; a fade in progress is never reversed. Only a magnitude above the previous decision's starts
 * an upward fade, so a stationary pitch keeps its adopted row. */
inline void row_level_decide(RowLevel& level, const uint32_t* uppers, uint8_t count, uint32_t magnitude) {
    const uint8_t current = level.current;
    const bool rising = magnitude > level.magnitude;
    level.magnitude = magnitude;
    if (magnitude > uppers[current]) {
        level = row_level_adopt(uppers, count, magnitude);
    } else if (level.fading()) {
        if (magnitude > uppers[level.retiring]) level.retiring = row_none;
    } else if (rising && current + 1 < count && row_crosses_up(magnitude, uppers[current])) {
        level = {static_cast<uint8_t>(current + 1), current, 0, magnitude};
    } else {
        for (uint8_t row = 0; row < current; ++row)
            if (row_below_down(magnitude, uppers[row])) {
                level = {row, current, 0, magnitude};
                break;
            }
    }
}

inline void row_level_update(RowLevel& level, const uint32_t* uppers, uint8_t count, uint32_t magnitude,
                             bool decide) {
    if (decide) row_level_decide(level, uppers, count, magnitude);
    else if (magnitude > uppers[level.current]) level = row_level_adopt(uppers, count, magnitude);
    else if (level.fading() && magnitude > uppers[level.retiring]) level.retiring = row_none;
}

inline void row_level_advance(RowLevel& level, uint16_t frames) {
    if (!level.fading()) return;
    const uint16_t progress = static_cast<uint16_t>(level.progress + frames);
    if (progress >= row_fade_frames) level = {level.current, row_none, 0, level.magnitude};
    else level.progress = progress;
}

constexpr uint8_t packed_saw_difference_shift = 16;

[[gnu::always_inline]] inline int32_t packed_saw_sample_q14(const uint32_t* packed, uint32_t phase,
                                                            uint8_t shift, uint8_t fraction_shift) {
    const uint32_t word = packed[phase >> shift];
    const int32_t first = static_cast<int16_t>(word);
    const int32_t difference = static_cast<int32_t>(word) >> packed_saw_difference_shift;
    const int32_t fraction = static_cast<int32_t>((phase << fraction_shift) >> 1);
    return wavetable_interpolate(first * pcm_interpolation_scale,
                                 difference * pcm_interpolation_scale, fraction);
}

struct PackedSawRow {
    const uint32_t* packed;
    uint32_t mask;
    uint8_t shift;
    uint8_t fraction_shift;

    [[gnu::always_inline]] int32_t sample_q14(uint32_t phase) const {
        return packed_saw_sample_q14(packed, phase, shift, fraction_shift);
    }

    [[gnu::always_inline]] float sample(uint32_t phase) const {
        return static_cast<float>(sample_q14(phase)) * builtin_saw_sample_scale;
    }

    [[gnu::always_inline]] uint32_t back_offset(uint8_t cycle_log2) const {
        return (mask + 1u) >> cycle_log2;
    }

    [[gnu::always_inline]] int32_t delayed_difference_q14(uint32_t phase, uint32_t offset) const {
        const uint32_t index = phase >> shift;
        const uint32_t current_word = packed[index];
        const uint32_t back_word = packed[(index - offset) & mask];
        const int32_t first = static_cast<int16_t>(back_word) - static_cast<int16_t>(current_word);
        const int32_t difference =
            (static_cast<int32_t>(back_word) >> packed_saw_difference_shift) -
            (static_cast<int32_t>(current_word) >> packed_saw_difference_shift);
        const int32_t fraction = static_cast<int32_t>((phase << fraction_shift) >> 1);
        return wavetable_interpolate(first * pcm_interpolation_scale,
                                     difference * pcm_interpolation_scale, fraction);
    }

    [[gnu::always_inline]] float delayed_difference(uint32_t phase, uint32_t offset) const {
        return static_cast<float>(delayed_difference_q14(phase, offset)) * builtin_saw_sample_scale;
    }

    [[gnu::always_inline]] float delayed_difference_log2(uint32_t phase, uint8_t cycle_log2) const {
        return delayed_difference(phase, back_offset(cycle_log2));
    }
};

struct PcmRow {
    const uint8_t* pcm;
    uint32_t mask;
    uint8_t shift;
    uint8_t fraction_shift;
    bool packed;
    float scale;

    [[gnu::always_inline]] int32_t sample_pcm_q14(uint32_t phase) const {
        const auto taps = wavetable_phase_taps(phase, shift, fraction_shift, mask);
        return wavetable_cycle_sample(pcm, taps.index, taps.next, taps.fraction);
    }

    [[gnu::always_inline]] int32_t sample_q14(uint32_t phase) const {
        if (packed)
            return packed_saw_sample_q14(reinterpret_cast<const uint32_t*>(pcm), phase, shift, fraction_shift);
        return sample_pcm_q14(phase);
    }

    [[gnu::always_inline]] float sample(uint32_t phase) const {
        return static_cast<float>(sample_q14(phase)) * scale;
    }

    [[gnu::always_inline]] uint32_t back_offset(uint8_t cycle_log2) const {
        return (mask + 1u) >> cycle_log2;
    }

    [[gnu::always_inline]] int32_t delayed_difference_q14(uint32_t phase, uint32_t offset) const {
        if (packed) {
            const PackedSawRow row{reinterpret_cast<const uint32_t*>(pcm), mask, shift, fraction_shift};
            return row.delayed_difference_q14(phase, offset);
        }
        const auto taps = wavetable_phase_taps(phase, shift, fraction_shift, mask);
        const uint32_t back = (taps.index - offset) & mask;
        const int32_t first = wavetable_pcm_code(pcm, back) - wavetable_pcm_code(pcm, taps.index);
        const int32_t next = wavetable_pcm_code(pcm, (back + 1) & mask) - wavetable_pcm_code(pcm, taps.next);
        return wavetable_interpolate(first * pcm_interpolation_scale,
                                     (next - first) * pcm_interpolation_scale,
                                     taps.fraction);
    }

    /* sample(phase - cycle / 2^cycle_log2) - sample(phase) for cycle_log2 >= 1: the two taps share one
     * interpolation of the tap differences. The differences stay within the Q14 headroom of the saw rows. */
    [[gnu::always_inline]] float delayed_difference_log2(uint32_t phase, uint8_t cycle_log2) const {
        return static_cast<float>(delayed_difference_q14(phase, back_offset(cycle_log2))) * scale;
    }
};

inline PcmRow pcm_row(const uint8_t* pcm, uint32_t samples, float scale) {
    const auto bits = static_cast<uint8_t>(__builtin_ctz(samples));
    return {pcm, samples - 1, static_cast<uint8_t>(oscillator_phase_word_bits - bits), bits, false, scale};
}

inline PackedSawRow builtin_saw_row(uint8_t row) {
    const uint32_t samples = builtin_saw_row_samples[row];
    const auto bits = static_cast<uint8_t>(__builtin_ctz(samples));
    return {builtin_saw_packed + builtin_saw_row_pcm_offset[row], samples - 1,
            static_cast<uint8_t>(oscillator_phase_word_bits - bits), bits};
}

inline PcmRow builtin_saw_pcm_row(uint8_t row) {
    const PackedSawRow packed = builtin_saw_row(row);
    return {reinterpret_cast<const uint8_t*>(packed.packed), packed.mask, packed.shift, packed.fraction_shift,
            true, builtin_saw_sample_scale};
}

/* The current row of one lane over a span and, during a fade, the retiring row it replaces. The
 * current row's weight at span frame f is min(1, (progress + f) / 31), independent of render splits. */
template<class Row>
struct RowBlendOf {
    Row current;
    Row retiring;
    float progress;
    bool fading;

    [[gnu::always_inline]] float fade_weight(float position) const {
        return (progress + position) * row_fade_weight_step;
    }

    [[gnu::always_inline]] static float blend(float target, float retired, float weight) {
        return retired + weight * (target - retired);
    }

    [[gnu::always_inline]] static float blend_q14(int32_t target, int32_t retired, float weight) {
        return (static_cast<float>(retired) + weight * static_cast<float>(target - retired)) *
               builtin_saw_sample_scale;
    }

    [[gnu::always_inline]] float sample(uint32_t phase, float position) const {
        if constexpr (std::is_same_v<Row, PackedSawRow>) {
            const int32_t target = current.sample_q14(phase);
            if (!fading) return static_cast<float>(target) * builtin_saw_sample_scale;
            const float weight = fade_weight(position);
            return weight >= oscillator_bipolar_positive
                ? static_cast<float>(target) * builtin_saw_sample_scale
                : blend_q14(target, retiring.sample_q14(phase), weight);
        } else {
            const float target = current.sample(phase);
            if (!fading) return target;
            const float weight = fade_weight(position);
            return weight >= oscillator_bipolar_positive ? target : blend(target, retiring.sample(phase), weight);
        }
    }

    [[gnu::always_inline]] float delayed_difference(uint32_t phase, uint8_t cycle_log2, float position) const {
        if constexpr (std::is_same_v<Row, PackedSawRow>) {
            const int32_t target = current.delayed_difference_q14(phase, current.back_offset(cycle_log2));
            if (!fading) return static_cast<float>(target) * builtin_saw_sample_scale;
            const float weight = fade_weight(position);
            return weight >= oscillator_bipolar_positive
                ? static_cast<float>(target) * builtin_saw_sample_scale
                : blend_q14(target, retiring.delayed_difference_q14(phase, retiring.back_offset(cycle_log2)), weight);
        } else {
            const float target = current.delayed_difference_log2(phase, cycle_log2);
            if (!fading) return target;
            const float weight = fade_weight(position);
            return weight >= oscillator_bipolar_positive
                ? target : blend(target, retiring.delayed_difference_log2(phase, cycle_log2), weight);
        }
    }
};
using RowBlend = RowBlendOf<PcmRow>;
using PackedRowBlend = RowBlendOf<PackedSawRow>;

inline uint32_t row_magnitude(float increment) {
    constexpr float maximum = static_cast<float>(oscillator_maximum_signed_increment);
    const float magnitude = increment < 0 ? -increment : increment;
    return magnitude >= maximum ? oscillator_maximum_signed_increment : static_cast<uint32_t>(magnitude);
}

constexpr uint8_t row_half_duty_log2 = 1;
constexpr uint8_t row_quarter_duty_log2 = 2;
constexpr float row_half_duty_offset = 0.0f;
constexpr float row_quarter_duty_offset = -0.5f;

struct RowHint {
    uint32_t magnitude;
    bool decide;
};

constexpr RowLevel row_level_unheld{row_none, row_none, 0, 0};

inline PackedRowBlend builtin_saw_span(RowLevel& level, const RowHint& hint, uint16_t frames) {
    if (level.current == row_none)
        level = row_level_adopt(builtin_saw_row_upper_increment, builtin_saw_row_count, hint.magnitude);
    else
        row_level_update(level, builtin_saw_row_upper_increment, builtin_saw_row_count, hint.magnitude,
                         hint.decide);
    PackedRowBlend blend{builtin_saw_row(level.current), {}, static_cast<float>(level.progress), level.fading()};
    if (blend.fading) blend.retiring = builtin_saw_row(level.retiring);
    row_level_advance(level, frames);
    return blend;
}

inline float row_unit_bound(float value) {
    return value > oscillator_bipolar_positive ? oscillator_bipolar_positive :
        (value < oscillator_bipolar_negative ? oscillator_bipolar_negative : value);
}

template<class Blend>
[[gnu::always_inline]] inline float row_pulse(const Blend& rows, uint32_t phase, uint32_t duty,
                                              float position, float saw) {
    return rows.sample(phase - duty, position) - saw + oscillator_saw_word(duty);
}

template<class Blend>
[[gnu::always_inline]] inline float row_pulse_fraction(const Blend& rows, uint32_t phase, uint8_t duty_log2,
                                                       float duty_offset, float position) {
    return row_unit_bound(rows.delayed_difference(phase, duty_log2, position) + duty_offset);
}

template<class Blend>
[[gnu::always_inline]] inline float row_pulse(const Blend& rows, uint32_t phase, uint32_t duty,
                                              float position) {
    return row_unit_bound(row_pulse(rows, phase, duty, position, rows.sample(phase, position)));
}
}
#endif
