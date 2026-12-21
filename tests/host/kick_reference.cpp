/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include <algorithm>
#include <cassert>
#include <array>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include "audio_output.h"
#include "clock.h"
#include "kick_source.h"

namespace {
constexpr double rate = double(SLATE_CORE_CLOCK_HZ) / SLATE_AUDIO_FRAME_CYCLES;
constexpr double tau = 6.2831853071795864769;
constexpr double oscillator_limit = 0.45 * rate;
constexpr double f1 = 43.653528929125486;
constexpr double decay_shape = 6.9;

int frames(double ms) { return int(std::ceil(rate * ms / 1000)); }

double weight(int frame, int length, double k) {
    if (frame >= length) return 0;
    const double remaining = 1 - double(frame) / length;
    return k == 0 ? remaining : std::expm1(k * remaining) / std::expm1(k);
}

struct Sweep {
    double depth, knee, curve;
    int drop, settle;

    double ratio(int frame) const {
        const double start = std::exp2(depth / 12);
        const double middle = std::exp2(depth * knee / 12);
        if (knee < 1 && frame < drop)
            return middle + (start - middle) * weight(frame, drop, curve);
        if (knee == 0) return 1;
        return 1 + (middle - 1) * weight(frame - (knee == 1 ? 0 : drop), settle, curve);
    }

    double excess_seconds() const {
        const double mean = curve == 0 ? 0.5 : 1 / curve - 1 / std::expm1(curve);
        const auto segment = [mean, this](int n, double a, double b) {
            const double ends = 0.5 - std::expm1(-curve / n) / 12;
            return (n * ((b - 1) + (a - b) * mean) + (a - b) * ends) / rate;
        };
        const double start = std::exp2(depth / 12);
        const double middle = std::exp2(depth * knee / 12);
        return (knee == 1 ? 0 : segment(drop, start, middle)) +
               (knee == 0 ? 0 : segment(settle, middle, 1));
    }
};

double shaped(double phase, bool triangle, double amount) {
    const double sine = std::sin(tau * phase);
    const double clean = triangle ? 4 * std::asin(sine) / tau : sine;
    const double u = std::clamp(3 * clean, -1.0, 1.0);
    return clean + amount * (u * (1.5 - 0.5 * u * u) - clean);
}

double amplitude(int frame, int attack, int hold, int decay, double curve) {
    if (frame < attack) return double(frame) / attack;
    if (frame < attack + hold) return 1;
    return weight(frame - attack - hold, decay, curve);
}

struct Biquad {
    double b0, b1, b2, a1, a2;
    double x1{}, x2{}, y1{}, y2{};
    double process(double input) {
        const double y = b0 * input + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1;
        x1 = input;
        y2 = y1;
        y1 = y;
        return y;
    }
};

enum class Strike { tap, knock, metal };
struct Click {
    double tone, decay_ms, q;
    Strike strike;
    double balance, fall, hp;
    uint32_t seed;
    double phase{}, upper{};
    const double omega = tau * tone / rate;
    const double alpha = std::sin(omega) / (2 * q);
    const double b = alpha / (1 + alpha);
    const double buildup = 1 / (1 + 6000 * q / (tone * decay_ms));
    const double tap_trim = 1 / std::max(b, std::abs(2 * b * std::cos(omega) / (1 + alpha)));
    const double noise_trim = 0.7 / std::sqrt(b * buildup);
    Biquad band{b, 0, -b, -2 * std::cos(omega) / (1 + alpha), (1 - alpha) / (1 + alpha)};
    const double high_angle = tau * hp / rate;
    const double high_alpha = std::sin(high_angle) / std::sqrt(2.0);
    const double high_gain = (1 + std::cos(high_angle)) / (2 * (1 + high_alpha));
    Biquad high{high_gain, -2 * high_gain, high_gain, -2 * std::cos(high_angle) / (1 + high_alpha),
                (1 - high_alpha) / (1 + high_alpha)};

    double sample(int frame) {
        double value = 0;
        if (frame < frames(decay_ms)) {
            const double w = weight(frame, frames(decay_ms), decay_shape);
            double hit = frame == 0 ? tap_trim : 0;
            if (strike != Strike::tap) {
                hit = std::sin(tau * phase);
                if (strike == Strike::metal) hit = (hit + std::sin(tau * upper)) / 2;
                hit /= buildup;
                const double hz = tone * (1 + fall * w * w);
                phase += std::min(hz, oscillator_limit) / rate;
                upper += std::min(1.47 * hz, oscillator_limit) / rate;
            }
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            const double noise = noise_trim * (double(seed) / 2147483648.0 - 1);
            value = std::clamp(w * band.process(hit + balance * (noise - hit)), -1.0, 1.0);
        }
        return hp == 0 ? value : high.process(value);
    }
};

double peak(Click click) {
    double maximum = 0;
    for (int i = 0; i < frames(click.decay_ms); ++i)
        maximum = std::max(maximum, std::abs(click.sample(i)));
    return maximum;
}

SLATE_TEST(source_trims) {
    double minimum[] = {1, 1, 1, 1};
    for (double tone : {300., 450., 750., 1000., 3000., 6000., 9000., 10500., 12000.})
        for (double q : {0.5, 0.7, 1., 1.5, 3., 4.5, 6.})
            for (double decay : {4., 8., 20., 60., 200.}) {
                int index = 0;
                for (Strike strike : {Strike::tap, Strike::knock, Strike::metal}) {
                    const double level = peak({tone, decay, q, strike, 0, 0, 0, 1});
                    minimum[index] = std::min(minimum[index], level);
                    ++index;
                }
                double mean = 0;
                constexpr unsigned seeds = 32;
                for (unsigned i = 1; i <= seeds; ++i)
                    mean += peak({tone, decay, q, Strike::tap, 1, 0, 0, i * 0x9e3779b9u}) / seeds;
                minimum[3] = std::min(minimum[3], mean);
            }
    for (int i = 0; i < 4; ++i) {
        std::printf("Click source %d minimum %.3f dBFS\n", i, 20 * std::log10(minimum[i]));
        assert(20 * std::log10(minimum[i]) >= (i < 2 ? -6 : -12));
    }
}

SLATE_TEST(alignment) {
    double worst = 0, rendered = 0;
    for (double depth : {12., 48., 96.})
        for (double knee : {0., 0.01, 0.33, 0.99, 1.})
            for (double curve : {-3., 0., 3., 6.})
                for (double drop : {0.2, 100.})
                    for (double settle : {1., 1000.}) {
                        Sweep sweep{depth, knee, curve, frames(drop), frames(settle)};
                        using namespace slate::kick;
                        Oscillators oscillators{};
                        const auto shape = slate::FallingCurve::prepare(float(curve));
                        for (float hz : {30.f, 43.65f, 265.f, 300.f, 301.f, 12543.854f}) {
                            oscillators.start(hz, 73, true, float(depth), float(knee), shape, sweep.drop, sweep.settle);
                            uint32_t phases[32];
                            for (int i = 0; i < sweep.drop + sweep.settle; ++i) {
                                oscillators.render_punch(phases, hz, nullptr, 1);
                                oscillators.render_body(phases, hz, nullptr, 1);
                            }
                            const auto difference = int32_t(oscillators.body - oscillators.punch);
                            const double error = std::abs(double(difference) * 360 / phase_words);
                            if (hz <= 300 && hz * std::exp2(depth / 12) <= oscillator_limit) rendered = std::max(rendered, error);
                            assert(std::abs(layer_wave<false, true>(oscillators.punch, 0.2f)) <= 1.00001);
                            assert(std::abs(layer_wave<true, true>(oscillators.body, 1)) <= 1);
                        }
                        double elapsed = 0;
                        for (int i = 0; i < sweep.drop + sweep.settle; ++i)
                            elapsed += (sweep.ratio(i) - 1) / rate;
                        worst = std::max(worst, std::abs(elapsed - sweep.excess_seconds()) * 360 *
                                                std::min(300., oscillator_limit / std::exp2(depth / 12)));
                    }
    std::printf("Phase Align maximum reference error %.4f degrees\n", worst);
    std::printf("Phase Align maximum rendered error %.4f degrees\n", rendered);
    std::fflush(stdout);
    assert(worst <= 3 && rendered <= 3);
}

SLATE_TEST(compare_clicks) {
    using namespace slate;
    double worst = 0;
    for (Strike strike : {Strike::tap, Strike::knock, Strike::metal})
        for (double hz : {300., 3000., 12000.})
            for (double q : {0.5, 1., 6.})
                for (double ms : {0.5, 4., 200.})
                    for (double hp : {0., 30., 12000.})
                        for (double mix : {0., 0.25, 1.})
                            for (double fall : {0., 3.}) {
                                Click reference{hz, ms, q, strike, mix, fall, hp, kick::fixed_seed};
                                kick::Click actual{};
                                const auto tone = kick::ClickTone::prepare(float(hz), float(q), float(ms / 1000));
                                const auto high = prepare_filter(filter_bilinear_g(float(hp)), filter_butterworth_damping);
                                actual.start(tone, kick::Beater(strike), float(mix), float(fall), 0, kick::fixed_seed);
                                for (int i = 0; i < frames(ms) + 32; ++i) {
                                    float sample = NAN;
                                    actual.render(&sample, 1, high);
                                    assert(std::isfinite(sample));
                                    worst = std::max(worst, std::abs(reference.sample(i) - sample));
                                }
                                assert(!actual.decay.remaining);
                            }
    std::printf("Click maximum sample error %.7f\n", worst);
    std::fflush(stdout);
    assert(worst < 0.001);
}

SLATE_TEST(click_isolation) {
    using namespace slate::kick;
    const auto tone = ClickTone::prepare(3000, 1, 0.004f);
    const auto burst = [&](Beater strike, float balance, uint32_t seed) {
        slate::kick::Click click{};
        click.start(tone, strike, balance, 3, frames(12), seed);
        std::array<float, 32> samples{};
        for (int i = 0; i < frames(12); ++i) {
            click.render(samples.data(), 1, {});
            assert(samples[0] == 0);
        }
        click.render(samples.data(), 32, {});
        return samples;
    };
    for (auto beater : {Beater::tap, Beater::knock, Beater::metal}) {
        assert(burst(beater, 0, 1) == burst(beater, 0, 2));
        assert(burst(beater, 1, 1) == burst(Beater::tap, 1, 1));
        assert(burst(beater, 1, 1) != burst(beater, 1, 2));
    }
}

SLATE_TEST(decay_capture) {
    using namespace slate::kick;
    Amplitude envelope{};
    const auto next = [&envelope](uint32_t hold, const Segment& release) {
        float gain;
        envelope.render(&gain, 1, hold, release);
        return gain;
    };
    envelope.start(2);
    const auto short_decay = Segment::prepare(4, slate::FallingCurve::prepare(0));
    const auto long_decay = Segment::prepare(8, slate::FallingCurve::prepare(0));
    assert(next(2, short_decay) == 0);
    assert(next(2, short_decay) == 0.5f);
    assert(next(2, short_decay) == 1);
    assert(next(0, long_decay) == 1);
    assert(next(0, long_decay) == 1);
    for (int i = 1; i < 8; ++i) assert(next(0, short_decay) == 1 - i / 8.0f);
    assert(!envelope.active() && next(0, short_decay) == 0);
}

SLATE_TEST(body_highpass) {
    using namespace slate::kick;
    constexpr float silence = 1e-6f;
    constexpr uint16_t block = SLATE_AUDIO_BLOCK_FRAMES;
    Entry entry{};
    entry.tone = ClickTone::prepare(3000, 1, 0.004f);
    entry.curve = slate::FallingCurve::prepare(3);
    entry.drop = entry.settle = frames(10);
    Workspace work{};
    float main[block], direct[block];
    for (bool route : {false, true}) for (float hz : {50.f, 100.f}) {
        for (BodyCutoff cutoff : {BodyCutoff{50, 0}, BodyCutoff{0, 0.5f}, BodyCutoff{0, 1}}) {
            Live live{};
            live.direct = route;
            live.levels.body = 1;
            live.cutoff = cutoff;
            live.hold = frames(500);
            live.body_decay = live.punch_decay = Segment::prepare(frames(10), slate::FallingCurve::prepare(6.9f));
            Generator voice{};
            voice.trigger(entry, live, hz);
            double energy = 0;
            int samples = 0;
            for (int base = 0; base < frames(450); base += block) {
                voice.render(main, direct, work, nullptr, block, silence);
                if (base < frames(150)) continue;
                for (uint16_t i = 0; i < block; ++i) {
                    assert((route ? main[i] : direct[i]) == 0);
                    const double sample = (main[i] + direct[i]) / body_trim;
                    energy += sample * sample;
                    ++samples;
                }
            }
            const double ratio = (cutoff.fixed_hz + cutoff.ratio * hz) / hz;
            assert(std::abs(std::sqrt(2 * energy / samples) - 1 / std::sqrt(1 + std::pow(ratio, 4))) < 0.004);
            auto edited = voice;
            live.cutoff = {};
            edited.active.update(live);
            edited.render(main, direct, work, nullptr, 11, silence);
            edited.render(main, direct, work, nullptr, block - 11, silence);
            assert(edited.active.body_hp.high.within_bounds(0));
            for (int base = 0; base < frames(300) && voice.sounding; base += block)
                voice.render(main, direct, work, nullptr, block, silence);
            assert(!voice.sounding);
        }
    }
}

void compare_source(bool triangle, bool direct_on) {
    using namespace slate::kick;
    Entry entry{};
    entry.tone = ClickTone::prepare(3000, 1, 0.004f);
    entry.curve = slate::FallingCurve::prepare(3);
    entry.depth_st = 36;
    entry.knee = 0.33f;
    entry.balance = 0.25f;
    entry.drop = frames(4);
    entry.settle = frames(40);
    entry.attack_body = frames(12);
    entry.align = true;
    entry.body_triangle = entry.punch_triangle = triangle;
    Live live{};
    live.hold = frames(25);
    live.body_decay = Segment::prepare(frames(650), slate::FallingCurve::prepare(6.9f));
    live.punch_decay = Segment::prepare(frames(120), slate::FallingCurve::prepare(6.9f));
    live.levels = {0.75f, 0.7f, 0.2f, 0, 0.2f};
    live.direct = direct_on;
    Generator voice{};
    voice.trigger(entry, live, float(f1));
    Generator split = voice;
    Sweep sweep{36, 0.33, 3, frames(4), frames(40)};
    Click click{3000, 4, 1, Strike::tap, 0.25, 0, 0, fixed_seed};
    double punch_phase = 0, sub_phase = f1 * sweep.excess_seconds();
    float main[32], direct[32], split_main[32], split_direct[32];
    Workspace work{};
    constexpr float silence = 1e-6f;
    double worst = 0;
    for (int base = 0; base < frames(700); base += 32) {
        voice.render(main, direct, work, nullptr, 32, silence);
        split.render(split_main, split_direct, work, nullptr, 11, silence);
        split.render(split_main + 11, split_direct + 11, work, nullptr, 21, silence);
        for (int j = 0; j < 32; ++j) {
            assert(main[j] == split_main[j] && direct[j] == split_direct[j]);
            const int i = base + j;
            const double punch = shaped(punch_phase, triangle, 0.2) * amplitude(i, 0, 0, frames(120), decay_shape);
            const double bass = shaped(sub_phase, triangle, 0) *
                                amplitude(i, frames(12), frames(25), frames(650), decay_shape) * 0.75 * body_trim;
            const double sum = (punch * 0.7 + click.sample(i) * 0.2) * main_trim + bass;
            worst = std::max(worst, std::abs(sum - main[j] - direct[j]));
            assert(std::abs(direct[j] - (direct_on ? bass : 0)) < 0.0001);
            punch_phase += f1 * sweep.ratio(i) / rate;
            sub_phase += f1 / rate;
        }
    }
    assert(!voice.sounding && worst < 0.0001);
    voice.trigger(entry, live, float(f1));
    live.highpass = slate::prepare_filter(slate::filter_bilinear_g(12000), slate::filter_butterworth_damping);
    voice.active.update(live);
    split = voice;
    voice.render(main, direct, work, nullptr, 32, silence);
    split.render(split_main, split_direct, work, nullptr, 11, silence);
    split.render(split_main + 11, split_direct + 11, work, nullptr, 21, silence);
    for (int i = 0; i < 32; ++i) assert(main[i] == split_main[i]);
    assert(voice.active.click.hp.hp_wet == 1);
    live.highpass = {};
    voice.active.update(live);
    voice.render(main, direct, work, nullptr, 32, silence);
    assert(voice.active.click.hp.hp_wet == 0 && voice.active.click.hp.high.within_bounds(silence));
    voice = {};
    entry.delay = frames(12);
    voice.trigger(entry, live, float(f1));
    voice.render(main, direct, work, nullptr, 1, silence);
    assert(main[0] == 0 && direct[0] == 0 && voice.sounding);
    for (int i = 0; i < 64; ++i) {
        voice.trigger(entry, live, float(f1));
        voice.render(main, direct, work, nullptr, 11, silence);
        assert(voice.overlap == 21);
    }
    voice.render(main, direct, work, nullptr, 21, silence);
    assert(!voice.overlap);
}

double landing_energy(float hz, bool align) {
    using namespace slate::kick;
    Oscillators wave{};
    wave.start(hz, 0, align, 36, 0.33f, slate::FallingCurve::prepare(3), frames(4), frames(40));
    double energy = 0;
    for (int i = 0; i < frames(220); ++i) {
        if (i == frames(44)) {
            const double degrees = double(uint32_t(wave.punch - wave.body)) * 360 / phase_words;
            if (!align) assert(std::abs(degrees - (hz < 50 ? 345 : 156)) < 2);
        }
        if (i >= frames(60)) {
            const double gain = amplitude(i, frames(3), 0, frames(900), decay_shape);
            const double sum = gain * (layer_wave<false, false>(wave.punch, 0) + layer_wave<false, false>(wave.body, 0));
            energy += sum * sum;
        }
        uint32_t phase;
        wave.render_punch(&phase, hz, nullptr, 1);
        wave.render_body(&phase, hz, nullptr, 1);
    }
    return energy;
}

SLATE_TEST(rapid_retrigger) {
    using namespace slate::kick;
    Entry entry{};
    entry.phase_degrees = 90;
    entry.tone = ClickTone::prepare(3000, 1, 0.2f);
    entry.curve = slate::FallingCurve::prepare(3);
    Live live{};
    live.punch_decay = Segment::prepare(frames(4000), slate::FallingCurve::prepare(6.9f));
    live.body_decay = Segment::prepare(frames(10000), slate::FallingCurve::prepare(6.9f));
    live.levels = {1, 1, 1, 1, 1};
    live.direct = false;
    float main[32]{}, direct[32]{};
    Workspace work{};
    for (float route : {0.f, 1.f}) {
        live.direct = route != 0;
        Generator previous{}, incoming{};
        previous.trigger(entry, live, 265);
        previous.render(main, direct, work, nullptr, 19, 1e-6f);
        const auto last = previous.last;
        assert(last.main == main[18] && last.direct == direct[18]);
        auto combined = previous;
        auto replacement = live;
        replacement.levels.punch = 0.3f;
        replacement.direct = route == 0;
        // A second hit on the same frame fades the same output.
        combined.trigger(entry, live, 60);
        combined.trigger(entry, replacement, 30);
        incoming.trigger(entry, replacement, 30);
        float new_main[32]{}, new_direct[32]{};
        incoming.render(new_main, new_direct, work, nullptr, 32, 1e-6f);
        combined.render(main, direct, work, nullptr, 32, 1e-6f);
        for (int i = 0; i < 32; ++i) {
            const float weight = (32 - i) / 32.f;
            assert(std::fabs(main[i] - new_main[i] - weight * last.main) < 1e-6f);
            assert(std::fabs(direct[i] - new_direct[i] - weight * last.direct) < 1e-6f);
        }
        assert(!combined.overlap);
        for (int spacing : {1, 2, 4, 8, 16, 31, 32}) {
            Generator voice{};
            for (int hit = 0; hit < 128; ++hit) {
                voice.trigger(entry, live, 265);
                voice.render(main, direct, work, nullptr, spacing, 1e-6f);
                for (int i = 0; i < spacing; ++i) {
                    assert(std::fabs(main[i]) <= slate::filter_source_input_limit);
                    assert(std::fabs(direct[i]) <= 2 * body_trim);
                }
            }
            voice.render(main, direct, work, nullptr, 32, 1e-6f);
            assert(!voice.overlap);
        }
    }
}

SLATE_TEST(layer_peaks) {
    Sweep sweep{36, 0.33, 3, frames(4), frames(40)};
    Click click{3000, 4, 1, Strike::tap, 0.25, 0, 0, 0x9e3779b9u};
    double punch_phase = 0, sub_phase = f1 * sweep.excess_seconds();
    double main_peak = 0, sub_peak = 0;
    for (int i = 0; i < frames(700); ++i) {
        const double punch = shaped(punch_phase, false, 0.2) * amplitude(i, 0, 0, frames(120), decay_shape);
        const double sub = shaped(sub_phase, false, 0) *
                           amplitude(i, frames(12), frames(25), frames(650), decay_shape);
        main_peak = std::max(main_peak, std::abs(0.7 * punch + 0.2 * click.sample(i)));
        sub_peak = std::max(sub_peak, std::abs(sub));
        punch_phase += f1 * sweep.ratio(i) / rate;
        sub_phase += f1 / rate;
    }
    constexpr double lane_peak = 0.25;
    // The firmware trims are binary32 constants of these reference values.
    constexpr double trim_tolerance = 1e-6;
    const double main = lane_peak / main_peak, sub = lane_peak / sub_peak;
    std::printf("Layer trims main %.10f Sub %.10f\n", main, sub);
    assert(main_peak > 0 && sub_peak > 0.999);
    assert(std::abs(slate::kick::main_trim / main - 1) <= trim_tolerance);
    assert(std::abs(slate::kick::body_trim / sub - 1) <= trim_tolerance);
}
}

SLATE_TEST(aligned_landing_carries_more_energy) {
    constexpr float c2 = 65.40639f;
    assert(landing_energy(c2, true) > landing_energy(c2, false));
}

SLATE_TEST(every_source_shape_matches_reference) {
    for (bool triangle : {false, true})
        for (bool direct : {false, true}) compare_source(triangle, direct);
}

SLATE_TEST(prepared_click_curve_matches_runtime_preparation) {
    const auto prepared_click_curve = slate::FallingCurve::prepare(slate::kick::click_decay_curve);
    assert(slate::kick::click_decay_curve_prepared.curvature == prepared_click_curve.curvature &&
           std::abs(slate::kick::click_decay_curve_prepared.inverse_span - prepared_click_curve.inverse_span) <= 1e-6f &&
           std::abs(slate::kick::click_decay_curve_prepared.mean - prepared_click_curve.mean) <= 1e-6f);
}
