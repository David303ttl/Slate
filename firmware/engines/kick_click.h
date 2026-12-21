/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_KICK_CLICK_H
#define SLATE_KICK_CLICK_H

#include "block_ramp.h"
#include "kick_contour.h"
#include "noise_generator.h"
#include "kick_highpass.h"

namespace slate::kick {
constexpr uint32_t fixed_seed = UINT32_C(0x9E3779B9);
constexpr float click_decay_curve = 6.9f;
constexpr float click_decay_inverse_span = -1.00100887f;
constexpr float click_decay_mean = 0.143918723f;
constexpr FallingCurve click_decay_curve_prepared{click_decay_curve, click_decay_inverse_span, click_decay_mean};
constexpr float metal_frequency_ratio = 1.47f;
enum class Beater : uint8_t {
    tap = SLATE_PARAMETER_ENGINE_KICK_CLICK_BEATER_TAP,
    knock = SLATE_PARAMETER_ENGINE_KICK_CLICK_BEATER_KNOK,
    metal = SLATE_PARAMETER_ENGINE_KICK_CLICK_BEATER_METL
};

struct ClickTone {
    FilterCoefficients band;
    Segment decay;
    float increment, tap_trim, pitched_trim, noise_trim;

    static ClickTone prepare(float hz, float q, float seconds, const FallingCurve& decay_curve = click_decay_curve_prepared) {
        constexpr float buildup_cycles = 6.0f;
        constexpr float noise_level = 0.7f;
        const float g = filter_bilinear_g(hz);
        const auto filter = prepare_filter(g, 1 / q);
        const float b = filter.a2 * filter.damping;
        constexpr float feedback_scale = 2.0f;
        const float second = feedback_scale * b * (1 - g * g) * filter.a1;
        const float inverse_buildup = 1 + buildup_cycles * q / (hz * seconds);
        return {filter, Segment::prepare(intervals(seconds), decay_curve),
                hz * words_per_hz, 1 / std::max(b, std::fabs(second)), inverse_buildup,
                noise_level * std::sqrt(inverse_buildup / b)};
    }
};

struct Click {
    LayerHighpass hp;
    FilterHistory band;
    FilterCoefficients coefficients;
    Fall decay;
    uint32_t phase, upper, noise, delay;
    float increment, fall, strike_gain, noise_gain;
    Beater beater;
    bool impulse;

    void start(const ClickTone& tone, Beater strike, float balance, float pitch_fall,
               uint32_t delay_frames, uint32_t seed, float highpass_g = 0) {
        band = {};
        hp.reset(highpass_g);
        coefficients = tone.band;
        decay.start(1, 0, tone.decay);
        phase = upper = 0;
        noise = noise_seed(seed);
        delay = delay_frames;
        increment = tone.increment;
        fall = pitch_fall;
        strike_gain = (1 - balance) * (strike == Beater::tap ? tone.tap_trim : tone.pitched_trim);
        noise_gain = balance * tone.noise_trim;
        beater = strike;
        impulse = true;
    }

    bool active(float target_g, float silence) const {
        return delay || decay.remaining || ((hp.hp_left || target_g > 0) && !hp.high.within_bounds(silence));
    }

    template<Beater strike, bool filtered>
    void excite(float* __restrict__ output, uint16_t frames, FilterCoefficients highpass) {
        auto filter = band;
        auto high = hp.high;
        const auto tone = coefficients;
        auto envelope = decay;
        uint32_t lower = phase, higher = upper, word = noise;
        const float rest = increment, sweep = fall, strike_level = strike_gain, noise_level = noise_gain;
        for (uint16_t i = 0; i < frames; ++i) {
            word = noise_advance(word);
            float input = noise_level * oscillator_saw_word(word);
            if constexpr (strike != Beater::tap) {
                const float step = rest * (1 + sweep * envelope.value * envelope.value);
                float sine = oscillator_sine_word(lower);
                lower += oscillator_limited_increment(step);
                if constexpr (strike == Beater::metal) {
                    sine = (sine + oscillator_sine_word(higher)) * half_interval;
                    higher += oscillator_limited_increment(step * metal_frequency_ratio);
                }
                input += sine * strike_level;
            } else if (i == 0 && impulse) input += strike_level;
            const float sample = filter.advance<false, false, true>(input, tone) * envelope.value;
            envelope.advance();
            const float clipped = std::fabs(sample) > unity_limit ? std::copysign(unity_limit, sample) : sample;
            if constexpr (filtered) output[i] = high.advance<true>(clipped, highpass);
            else output[i] = clipped;
        }
        if constexpr (filtered) hp.high = high;
        impulse = false;
        band = filter;
        decay = envelope;
        phase = lower;
        upper = higher;
        noise = word;
    }

    template<Beater strike, bool filtered>
    uint16_t render(float* output, uint16_t frames, const FilterCoefficients& highpass) {
        const auto waiting = static_cast<uint16_t>(std::min<uint32_t>(delay, frames));
        delay -= waiting;
        for (uint16_t i = 0; i < waiting; ++i) output[i] = 0;
        const auto sounding = static_cast<uint16_t>(std::min<uint32_t>(decay.remaining, frames - waiting));
        if (sounding) excite<strike, filtered>(output + waiting, sounding, highpass);
        for (uint16_t i = waiting + sounding; i < frames; ++i) output[i] = 0;
        return filtered ? waiting + sounding : 0;
    }

    template<bool filtered> uint16_t render_source(float* output, uint16_t frames, const FilterCoefficients& highpass) {
        switch (beater) {
        case Beater::tap: return render<Beater::tap, filtered>(output, frames, highpass);
        case Beater::knock: return render<Beater::knock, filtered>(output, frames, highpass);
        case Beater::metal: return render<Beater::metal, filtered>(output, frames, highpass);
        }
        return 0;
    }

    /* The steady high-pass runs inside the excitation; transitions and tails use the layer filter. */
    void render(float* output, uint16_t frames, const FilterCoefficients& filter) {
        const bool fused = !hp.hp_left && filter.g > 0;
        const uint16_t done = fused ? render_source<true>(output, frames, filter) : render_source<false>(output, frames, filter);
        if (fused) hp.hp_g = filter.g;
        hp.render(output + done, static_cast<uint16_t>(frames - done), filter);
    }
};
}
#endif
