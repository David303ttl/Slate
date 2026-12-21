/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_KICK_CONTOUR_H
#define SLATE_KICK_CONTOUR_H

#include <algorithm>
#include "falling_curve.h"
#include "oscillator_waveforms.h"

namespace slate::kick {
constexpr float phase_words = static_cast<float>(oscillator_phase_period);
constexpr float words_per_hz = phase_words / audio_native_rate_hz;
constexpr float half_interval = 0.5f;
constexpr float unity_limit = 1.0f;
constexpr float degrees_per_cycle = 360.0f;

inline uint32_t intervals(float seconds) {
    return ceil_binary32_product(seconds, static_cast<float>(audio_native_rate_hz));
}

struct Segment {
    uint32_t frames;
    float first_step, growth;

    static Segment prepare(uint32_t length, const FallingCurve& curve) {
        if (!length) return {};
        const float interval = 1 / static_cast<float>(length);
        const float growth = exponential_delta(-curve.curvature * interval);
        return {length, curve.curvature == 0 ? interval : growth * curve.inverse_span, growth};
    }
};

struct Fall {
    float value, step, growth, residue;
    uint32_t remaining;

    void start(float from, float to, const Segment& segment) {
        *this = {from, (to - from) * segment.first_step, segment.growth, 0, segment.frames};
    }

    // Long falls retain the lost low bits of each increment; a short one needs no compensation.
    template<bool compensated = false> void advance() {
        const float add = compensated ? step - residue : step;
        const float next = value + add;
        if constexpr (compensated) residue = (next - value) - add;
        value = next;
        step += step * growth;
        --remaining;
    }
};

struct PreparedSweep {
    Segment drop, settle;
    float high, middle, offset;

    static float compute_offset(const Segment& drop, const Segment& settle, float high, float middle,
                                const FallingCurve& curve) {
        // The growth term corrects the sampled sum of short curved falls.
        constexpr float slope_term = 1.0f / 12;
        const auto excess = [&curve](const Segment& segment, float from, float to) -> float {
            if (!segment.frames) return 0;
            const float distance = from - to;
            return static_cast<float>(segment.frames) * ((to - 1) + distance * curve.mean) +
                distance * (half_interval - segment.growth * slope_term);
        };
        return (excess(drop, high, middle) + excess(settle, middle, 1)) / audio_native_rate_hz;
    }

    static PreparedSweep prepare(float depth_st, float knee, const FallingCurve& curve,
                                 uint32_t drop_frames, uint32_t settle_frames) {
        const float high = pitch_ratio_for_semitones(depth_st);
        const float middle = pitch_ratio_for_semitones(depth_st * knee);
        const Segment drop = Segment::prepare(knee == 1 || depth_st == 0 ? 0 : drop_frames, curve);
        const Segment settle = Segment::prepare(knee == 0 || depth_st == 0 ? 0 : settle_frames, curve);
        return {drop, settle, high, middle, compute_offset(drop, settle, high, middle, curve)};
    }

    static PreparedSweep with_depth(const PreparedSweep& base, float depth_st, float knee,
                                    const FallingCurve& curve) {
        const float high = pitch_ratio_for_semitones(depth_st);
        const float middle = pitch_ratio_for_semitones(depth_st * knee);
        const Segment drop = depth_st == 0 ? Segment{} : base.drop;
        const Segment settle = depth_st == 0 ? Segment{} : base.settle;
        return {drop, settle, high, middle, compute_offset(drop, settle, high, middle, curve)};
    }
};

struct Sweep {
    Fall active;
    Segment settle;
    float middle;

    float start(const PreparedSweep& prepared) {
        middle = prepared.middle;
        settle = prepared.settle;
        if (prepared.drop.frames) active.start(prepared.high, middle, prepared.drop);
        else begin_settle();
        return prepared.offset;
    }

    float start(float depth_st, float knee, const FallingCurve& curve, uint32_t drop_frames, uint32_t settle_frames) {
        return start(PreparedSweep::prepare(depth_st, knee, curve, drop_frames, settle_frames));
    }

    template<class Step>
    uint32_t render(uint32_t phase, uint32_t* phases, uint16_t frames, Step step) {
        uint16_t frame = 0;
        while (frame < frames) {
            if (!active.remaining) {
                for (; frame < frames; ++frame) {
                    phases[frame] = phase;
                    phase += oscillator_limited_increment(step(frame));
                }
                break;
            }
            Fall fall = active;
            const auto end = static_cast<uint16_t>(frame + std::min<uint32_t>(fall.remaining, frames - frame));
            for (; frame < end; ++frame) {
                phases[frame] = phase;
                phase += oscillator_limited_increment(step(frame) * fall.value);
                fall.advance<true>();
            }
            active = fall;
            if (!active.remaining && settle.frames) begin_settle();
        }
        return phase;
    }

private:
    void begin_settle() {
        active.start(middle, 1, settle);
        settle.frames = 0;
    }
};

struct Oscillators {
    Sweep sweep;
    uint32_t punch, body;

    void start(float hz, float phase_degrees, bool align, const PreparedSweep& prepared) {
        const float offset = sweep.start(prepared);
        const float cycles = phase_degrees / degrees_per_cycle;
        punch = static_cast<uint32_t>(cycles * phase_words);
        const float landing = cycles + hz * offset;
        body = align ? static_cast<uint32_t>((landing - static_cast<float>(static_cast<uint32_t>(landing))) *
                                             phase_words) : 0;
    }

    void start(float hz, float phase_degrees, bool align, float depth_st, float knee,
               const FallingCurve& curve, uint32_t drop, uint32_t settle) {
        start(hz, phase_degrees, align, PreparedSweep::prepare(depth_st, knee, curve, drop, settle));
    }

    void render_punch(uint32_t* phases, float hz, const float* pitch, uint16_t frames) {
        if (pitch) punch = sweep.render(punch, phases, frames, [pitch](uint16_t i) { return pitch[i] * words_per_hz; });
        else punch = sweep.render(punch, phases, frames, [step = hz * words_per_hz](uint16_t) { return step; });
    }

    void render_body(uint32_t* __restrict__ phases, float hz, const float* __restrict__ pitch, uint16_t frames) {
        uint32_t phase = body;
        if (pitch) {
            for (uint16_t i = 0; i < frames; ++i) {
                phases[i] = phase;
                phase += oscillator_limited_increment(pitch[i] * words_per_hz);
            }
        } else {
            const uint32_t step = oscillator_limited_increment(hz * words_per_hz);
            for (uint16_t i = 0; i < frames; ++i) {
                phases[i] = phase;
                phase += step;
            }
        }
        body = phase;
    }
};

template<bool triangle, bool shaped>
[[gnu::always_inline]] inline float layer_wave(uint32_t phase, float amount) {
    constexpr float shape_drive = 3.0f;
    constexpr float shape_linear = 1.5f;
    constexpr float shape_cubic = 0.5f;
    const float clean = triangle ? oscillator_triangle_word(phase) : oscillator_sine_word(phase);
    if constexpr (!shaped) return clean;
    // The clip holds its rail for most of each cycle.
    const float u = shape_drive * clean;
    if (u >= oscillator_bipolar_positive) return clean + amount * (oscillator_bipolar_positive - clean);
    if (u <= oscillator_bipolar_negative) return clean + amount * (oscillator_bipolar_negative - clean);
    return clean + amount * (u * (shape_linear - shape_cubic * u * u) - clean);
}
}
#endif
