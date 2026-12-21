/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "synthesis_filter.h"
#include "utility_filter.h"
#include "filter_frequency.h"
#include <cassert>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <cstdio>
#include <cstring>

namespace slate {
struct SynthesisFilterTestAccess {
    static FilterHistory history(const SynthesisFilter& filter) { return filter.history_; }
    static void history(SynthesisFilter& filter, FilterHistory history) { filter.history_ = history; }
};
}

namespace {
using namespace slate;
constexpr double pi = 3.14159265358979323846;
constexpr double amplitude = 0.25;
constexpr double minimum_damping = 0.125;
constexpr float resonances[] = {0.0f, 0.5f, 0.75f, 0.9f, 1.0f};

double damping(double resonance) {
    return std::sqrt(2.0) + resonance * (minimum_damping - std::sqrt(2.0));
}

SLATE_TEST(bilinear_frequency_bound) {
    constexpr unsigned intervals = 8192;
    constexpr double relative_error_limit = 3e-5;
    float previous = 0;
    for (unsigned index = 0; index <= intervals; ++index) {
        const float hz = filter_native_ceiling_hz * static_cast<float>(index) / intervals;
        const float actual = filter_bilinear_g(hz);
        const double reference = std::tan(pi * hz / audio_native_rate_hz);
        assert(std::isfinite(actual) && actual >= previous);
        if (index == 0) assert(actual == 0);
        else assert(std::fabs(actual / reference - 1) <= relative_error_limit);
        previous = actual;
    }
}

SLATE_TEST(common_storage_bound) {
    constexpr double pmax = 17.0 / 16, pmin = 15.0 / 16, dissipation = 7.0 / 64;
    double minimum_gap = 1;
    for (unsigned frequency = 0; frequency <= 256; ++frequency) {
        SynthesisFilterPrepared prepared{};
        for (float resonance : resonances) {
            assert(prepared.prepare({frequency / 256.0f, resonance}));
            const double k = prepared.coefficients().damping;
            const double g = filter_bilinear_g(prepared.cutoff_hz());
            const double determinant = (-16 * k * k + 128 * k - 15) / 4096;
            assert(2 * k - 15.0 / 64 > 0 && determinant > 0);
            const double frobenius_squared = (1 + g * k) * (1 + g * k) + 2 * g * g + 1;
            const double gap = g * dissipation / (pmax * frobenius_squared);
            minimum_gap = std::fmin(minimum_gap, gap);
            const double exact_bound = 8 * pmax * utility_lowpass_state_limit * (g + 1) /
                                       (dissipation * std::sqrt(pmin));
            assert(synthesis_filter_state_limit > 2 * exact_bound);
        }
    }
    // Each coefficient and recurrence operation contributes at most a few ulps;
    // 32 eps bounds their absolute perturbation per unit state/input magnitude.
    const double rounding_allowance = 32 * std::numeric_limits<float>::epsilon();
    assert(rounding_allowance < minimum_gap / 16);
    std::printf("Common-storage minimum contraction gap %.8g, binary32 allowance %.8g\n",
                minimum_gap, rounding_allowance);
}

SLATE_TEST(state_boundaries) {
    for (float limit : {utility_highpass_state_limit, utility_highpass_output_limit,
                       utility_lowpass_state_limit, synthesis_filter_state_limit}) {
        const float beyond = std::nextafter(limit, std::numeric_limits<float>::infinity());
        for (float value : {0.0f, -0.0f, std::numeric_limits<float>::denorm_min(),
                -std::numeric_limits<float>::denorm_min(), limit, -limit, beyond, -beyond,
                INFINITY, -INFINITY, std::numeric_limits<float>::quiet_NaN(),
                std::numeric_limits<float>::signaling_NaN()}) {
            const bool accepted = std::fabs(value) <= limit;
            const FilterHistory band{value, 0}, low{0, value};
            assert(filter_within_limit(value, limit) == accepted);
            assert(band.within_bounds(limit) == accepted && low.within_bounds(limit) == accepted);
        }
    }
}

double magnitude(double hz, double cutoff, double damping) {
    const double ratio = std::tan(pi * hz / audio_native_rate_hz) /
                         std::tan(pi * cutoff / audio_native_rate_hz);
    const double real = 1 - ratio * ratio;
    return 1 / std::sqrt(real * real + damping * damping * ratio * ratio);
}

SLATE_TEST(frequency_response) {
    double maximum_error = 0;
    for (float cutoff : {0.0f, 0.35f, 0.65f, 0.85f, 1.0f}) for (float resonance : resonances) {
        SynthesisFilterPrepared prepared{};
        assert(prepared.prepare({cutoff, resonance}));
        const double cutoff_hz = 20 * std::pow(18900.0 / 20, cutoff);
        assert(std::fabs(prepared.cutoff_hz() - cutoff_hz) < cutoff_hz * 2e-6);
        assert(std::fabs(prepared.coefficients().damping - damping(resonance)) < 2e-7);
        for (double ratio : {0.2, 0.9, 1.0, 1.1, 2.0}) {
            constexpr uint32_t measurement_frames = 65536;
            const double requested_hz = std::atan(std::tan(pi * cutoff_hz / audio_native_rate_hz) * ratio) *
                                        audio_native_rate_hz / pi;
            const double hz = std::round(requested_hz * measurement_frames / audio_native_rate_hz) *
                              audio_native_rate_hz / measurement_frames;
            const double phase_step = 2 * pi * hz / audio_native_rate_hz;
            SynthesisFilter filter;
            assert(filter.initialize(prepared));
            double sine = 0, cosine = 0, sum = 0;
            float signal[SLATE_AUDIO_BLOCK_FRAMES];
            for (uint32_t origin = 0; origin < measurement_frames * 2; origin += SLATE_AUDIO_BLOCK_FRAMES) {
                for (uint16_t i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i)
                    signal[i] = static_cast<float>(amplitude * std::sin(phase_step * (origin + i)));
                assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
                if (origin < measurement_frames) continue;
                for (uint16_t i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i) {
                    const double phase = phase_step * (origin + i);
                    sine += signal[i] * std::sin(phase);
                    cosine += signal[i] * std::cos(phase);
                    sum += signal[i] * signal[i];
                }
            }
            const double expected = magnitude(hz, cutoff_hz, damping(resonance));
            const double measured = 2 * std::hypot(sine, cosine) / (measurement_frames * amplitude);
            maximum_error = std::fmax(maximum_error, std::fabs(measured - expected));
            assert(std::fabs(measured - expected) < 0.001 + expected * 0.001);
            assert(sum > 0 && filter.faults() == 0);
        }
    }
    std::printf("Synthesis low-pass maximum response error: %.6g\n", maximum_error);
    for (float resonance : resonances)
        std::printf("Resonance %.0f%%: Q %.6f\n", resonance * 100, 1 / damping(resonance));
}

SLATE_TEST(ringing_and_continuity) {
    for (float cutoff : {0.0f, 0.5f, 1.0f}) {
        SynthesisFilterPrepared prepared{};
        assert(prepared.prepare({cutoff, 1}));
        SynthesisFilter whole, split;
        assert(whole.initialize(prepared) && split.initialize(prepared));
        double initial_energy = 0, late_energy = 0;
        constexpr unsigned ringing_blocks = 4096;
        for (unsigned block = 0; block < ringing_blocks; ++block) {
            float a[SLATE_AUDIO_BLOCK_FRAMES]{}, b[SLATE_AUDIO_BLOCK_FRAMES]{};
            if (block == 0) a[0] = b[0] = 1;
            assert(whole.begin_block(prepared) && split.begin_block(prepared));
            assert(whole.render(a, a, SLATE_AUDIO_BLOCK_FRAMES));
            assert(split.render(b, b, 7) && split.render(b + 7, b + 7, SLATE_AUDIO_BLOCK_FRAMES - 7));
            assert(std::memcmp(a, b, sizeof(a)) == 0);
            for (float sample : a) {
                assert(std::isfinite(sample));
                if (block < ringing_blocks / 8) initial_energy += sample * sample;
                if (block >= ringing_blocks * 7 / 8) late_energy += sample * sample;
            }
        }
        assert(initial_energy > 0 && late_energy < initial_energy * 1e-12);
        assert(whole.faults() == 0 && split.faults() == 0);
    }
    SynthesisFilterPrepared prepared{};
    assert(prepared.prepare({0.5f, 1}));
    SynthesisFilter filter;
    assert(filter.initialize(prepared));
    float signal[SLATE_AUDIO_BLOCK_FRAMES];
    for (auto& sample : signal) sample = 0.25f;
    assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
    const auto before = SynthesisFilterTestAccess::history(filter);
    assert(before.band != 0 && before.low != 0);
    assert(prepared.prepare({0.75f, 0.9f}) && filter.begin_block(prepared));
    const auto after = SynthesisFilterTestAccess::history(filter);
    assert(before.band == after.band && before.low == after.low);
    const auto coefficients = prepared.coefficients();
    for (SynthesisFilterRequest invalid : {SynthesisFilterRequest{NAN, 1}, {0.5f, NAN},
            {-0.01f, 1}, {1.01f, 1}, {0.5f, -0.01f}, {0.5f, 1.01f}}) {
        assert(!prepared.prepare(invalid));
        const auto retained = prepared.coefficients();
        assert(std::memcmp(&coefficients, &retained, sizeof(coefficients)) == 0);
        assert(filter.begin_block(prepared));
        const auto history = SynthesisFilterTestAccess::history(filter);
        assert(before.band == history.band && before.low == history.low);
    }
}

SLATE_TEST(sustained_resonance) {
    for (float cutoff : {0.0f, 0.5f, 1.0f}) for (float resonance : resonances) {
        SynthesisFilterPrepared prepared{};
        assert(prepared.prepare({cutoff, resonance}));
        SynthesisFilter filter;
        assert(filter.initialize(prepared));
        constexpr unsigned sustained_frames = 262144;
        double peak = 0;
        for (unsigned origin = 0; origin < sustained_frames; origin += SLATE_AUDIO_BLOCK_FRAMES) {
            float signal[SLATE_AUDIO_BLOCK_FRAMES];
            for (unsigned frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame)
                signal[frame] = static_cast<float>(2 * std::sin(2 * pi * prepared.cutoff_hz() *
                                                               (origin + frame) / audio_native_rate_hz));
            assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
            for (float sample : signal) {
                assert(std::isfinite(sample));
                peak = std::fmax(peak, std::fabs(sample));
            }
        }
        if (!(peak > 0.25 && peak < synthesis_filter_state_limit && filter.faults() == 0))
            std::fprintf(stderr, "Sustained cutoff %.6g resonance %.6g peak %.6g faults %u\n",
                         cutoff, resonance, peak, filter.faults());
        assert(peak > 0.25 && peak < synthesis_filter_state_limit && filter.faults() == 0);
    }
    SynthesisFilterPrepared prepared{};
    assert(prepared.prepare({1, 1}));
    SynthesisFilter filter;
    assert(filter.initialize(prepared));
    for (unsigned origin = 0; origin < 8192; origin += SLATE_AUDIO_BLOCK_FRAMES) {
        float signal[SLATE_AUDIO_BLOCK_FRAMES];
        for (unsigned frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame)
            signal[frame] = static_cast<float>(2 * std::sin(2 * pi * prepared.cutoff_hz() *
                                                           (origin + frame) / audio_native_rate_hz));
        assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
        for (float sample : signal) assert(std::isfinite(sample) && std::fabs(sample) <= synthesis_filter_state_limit);
    }
    assert(filter.faults() == 0);
    std::printf("Maximum-cutoff Q=8 full-input resonant drive: %u guarded state resets in 8192 samples\n", filter.faults());
}

SLATE_TEST(coefficient_slew_preserves_render_spans) {
    constexpr auto frames = SLATE_AUDIO_BLOCK_FRAMES;
    SynthesisFilterPrepared low, high;
    assert(low.prepare({0, 1}) && high.prepare({1, 1}));
    SynthesisFilter whole, split;
    assert(whole.initialize(low) && split.initialize(low));
    assert(whole.begin_block(high, frames) && split.begin_block(high, frames));
    float a[frames]{1}, b[frames]{1};
    assert(whole.render(a, a, frames));
    assert(split.render(b, b, 7) && split.render(b + 7, b + 7, frames - 7));
    assert(std::memcmp(a, b, sizeof(a)) == 0);
    const float before = low.coefficients().a3;
    const float after = high.coefficients().a3;
    assert(std::fabs(a[0] - (before + (after - before) / frames)) < 1e-6f);
    assert(whole.faults() == 0 && split.faults() == 0);
}

void retained_history_reference(float full_input_bound) {
    // Independently solve the two simultaneous trapezoidal ODE equations.
    double band = 0, low = 0, peak_state = 0, maximum_error = 0;
    SynthesisFilterPrepared prepared{};
    assert(prepared.prepare({0, 1}));
    SynthesisFilter filter;
    assert(filter.initialize(prepared));
    uint32_t random = 1;
    constexpr unsigned blocks = 16384;
    for (unsigned block = 0; block < blocks; ++block) {
        random = random * 1664525u + 1013904223u;
        const float cutoff = block % 3 == 0 ? static_cast<float>(random >> 8) / 16777215.0f :
            static_cast<float>(block % 257) / 256;
        const float resonance = block % 2 ? 1.0f : static_cast<float>(block % 101) / 100;
        assert(prepared.prepare({cutoff, resonance}) && filter.begin_block(prepared));
        const double g = std::tan(pi * prepared.cutoff_hz() / audio_native_rate_hz);
        const double k = damping(resonance);
        float signal[SLATE_AUDIO_BLOCK_FRAMES], expected[SLATE_AUDIO_BLOCK_FRAMES];
        for (unsigned frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame) {
            const double input = block % 4 == 0 ? (band >= 0 ? full_input_bound : -full_input_bound) :
                2 * std::sin(2 * pi * prepared.cutoff_hz() * (block * SLATE_AUDIO_BLOCK_FRAMES + frame) /
                             audio_native_rate_hz);
            signal[frame] = static_cast<float>(input);
            const double next_low = ((1 + g * k - g * g) * low + 2 * g * band + 2 * g * g * input) /
                                    (1 + g * k + g * g);
            const double next_band = (next_low - low) / g - band;
            expected[frame] = static_cast<float>((next_low + low) / 2);
            band = next_band;
            low = next_low;
            peak_state = std::fmax(peak_state, std::fmax(std::fabs(band), std::fabs(low)));
        }
        assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
        for (unsigned frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame) {
            assert(std::isfinite(signal[frame]));
            maximum_error = std::fmax(maximum_error, std::fabs(signal[frame] - expected[frame]));
        }
        assert(filter.faults() == 0);
        const auto history = SynthesisFilterTestAccess::history(filter);
        assert(std::isfinite(history.band) && std::isfinite(history.low));
    }
    assert(maximum_error < 0.02 + full_input_bound * 0.001 && peak_state < synthesis_filter_state_limit / 2);
    std::printf("Retained-control input %.8g, peak state %.8g, maximum output error %.8g, guard %.8g, resets %u\n",
                full_input_bound, peak_state, maximum_error, synthesis_filter_state_limit, filter.faults());
    for (const float invalid : {NAN, INFINITY, -INFINITY, 16 * synthesis_filter_state_limit}) {
        for (const bool band_lane : {false, true}) {
            SynthesisFilterTestAccess::history(filter, {band_lane ? invalid : 0, band_lane ? 0 : invalid});
            float zero = 0;
            const auto faults = filter.faults();
            assert(filter.render(&zero, &zero, 1) && zero == 0 && filter.faults() == faults + 1);
        }
    }
}

SLATE_TEST(stress_and_recovery) {
    SynthesisFilterPrepared prepared{};
    assert(prepared.prepare({0, 1}));
    SynthesisFilter a, b;
    assert(a.initialize(prepared) && b.initialize(prepared));
    uint32_t random = 1;
    for (unsigned block = 0; block < 3000; ++block) {
        const float cutoff = static_cast<float>(block % 103) / 102;
        const float resonance = static_cast<float>(block % 101) / 100;
        assert(prepared.prepare({cutoff, resonance}) && a.begin_block(prepared));
        float signal[SLATE_AUDIO_BLOCK_FRAMES];
        for (auto& sample : signal) {
            random = random * 1664525u + 1013904223u;
            sample = random & 0x80000000u ? 2.0f : -2.0f;
        }
        assert(a.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
        for (float sample : signal) assert(std::isfinite(sample) && std::fabs(sample) <= synthesis_filter_state_limit);
    }
    assert(a.faults() == 0 && b.faults() == 0);
    const float cutoff_before = prepared.cutoff_hz();
    assert(!prepared.prepare({NAN, 1}) && prepared.cutoff_hz() == cutoff_before);
    float signal[] = {NAN, 1, std::numeric_limits<float>::infinity(), 1};
    assert(a.render(signal, signal, 4));
    assert(signal[0] == 0 && signal[2] == 0 && signal[1] == signal[3]);
    assert(a.faults() == 2 && b.faults() == 0);
    assert(prepared.prepare({0.5f, 1}));
    for (float invalid : {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
                         NAN, INFINITY, -INFINITY}) {
        float fault_signal[] = {0.25f, invalid, 0, 0.25f};
        const auto faults = a.faults();
        assert(a.render(fault_signal, fault_signal, 4));
        assert(std::isfinite(fault_signal[0]) && fault_signal[1] == 0 &&
               fault_signal[2] == 0 && fault_signal[3] > 0);
        assert(a.faults() == faults + 1);
        float silent[SLATE_AUDIO_BLOCK_FRAMES]{};
        assert(b.render(silent, silent, SLATE_AUDIO_BLOCK_FRAMES));
        for (float sample : silent) assert(sample == 0);
        assert(b.faults() == 0);
    }
}

SynthesisFilterRequest character_request(CharacterFilterType type, float cutoff, float resonance,
                                         bool compensation = false) {
    SynthesisFilterRequest request{cutoff, resonance};
    request.type = type;
    request.bass_compensation = compensation;
    return request;
}

/* Sets the post-filter Drive through the public per-block path. */
void set_drive_amount(SynthesisFilter& filter, const SynthesisFilterRequest& request,
                      const SynthesisFilterPrepared& prepared, float drive_amount,
                      DriveType drive_type = DriveType::soft) {
    SynthesisFilterControls controls{};
    controls.authored = request;
    controls.drive_amount = drive_amount;
    controls.drive = prepare_drive_saturator(drive_amount, drive_type);
    SynthesisFilterPrepared resolved{};
    assert(prepared.matches(request));
    assert(filter.begin_block(controls, prepared, resolved, 0, 0, 0));
}

double reference_saturate(double u) {
    const double clamp = 1.5 * character_saturation_level;
    if (!(u < clamp)) u = clamp;
    if (!(u > -clamp)) u = -clamp;
    return u - 4.0 / (27.0 * character_saturation_level * character_saturation_level) * u * u * u;
}

/* Input scale and output scale of each character loop, derived in binary64 from the named levels. */
double output_scale(double oscillation_rms) { return character_oscillation_rms / oscillation_rms; }
double oscillation_trim(double resonance) {
    const double over = std::fmin(std::fmax((resonance - character_oscillation_onset) /
                                            (1 - character_oscillation_onset), 0.0), 1.0);
    return 1 - character_oscillation_level_droop * over * over;
}
double diode_gain(double g, double resonance, bool compensation) {
    return compensation ? diode_compensated_passband_gain :
        1 + diode_uncompensated_loss * resonance / std::fmax(g, diode_uncompensated_cutoff_floor_g);
}

double ladder_openness(double g) {
    return std::fmin(g / std::tan(pi * ladder_full_makeup_cutoff_hz / audio_native_rate_hz), 1.0);
}
double ladder_makeup(double g, double loss) {
    const double share = ladder_makeup_minimum_share + ladder_openness(g) *
        (ladder_makeup_maximum_share - ladder_makeup_minimum_share);
    return 1 / (1 - share * loss);
}

/* Independent binary64 trajectories solve each linear loop directly. */
struct ReferenceLadder {
    double s[4]{}, input_highpass = 0;
    double process(double x, double hz, double resonance, bool compensation) {
        const double g = std::tan(pi * hz / audio_native_rate_hz), G = g / (1 + g);
        const double k = resonance * 4.4;
        const double open_corner = std::tan(pi * ladder_bass_open_corner_hz / audio_native_rate_hz);
        const double gh = std::fmin(g * ladder_bass_highpass_ratio,
                                    open_corner * (ladder_bass_corner_range - ladder_openness(g)));
        const double scale = output_scale(ladder_oscillation_rms);
        const double input = (1 + k) * oscillation_trim(resonance) / scale * x;
        const double low = gh / (1 + gh) * (input - input_highpass) + input_highpass;
        input_highpass = 2 * low - input_highpass;
        const double loss = ladder_bass_loss_slope * k / (1 + ladder_bass_loss_slope * k);
        const double fed = compensation ? input : ladder_makeup(g, loss) * (input - loss * low);
        double sigma = 0, gain = 1;
        for (int stage = 3; stage >= 0; --stage) {
            sigma += gain * (1 - G) * s[stage];
            gain *= G;
        }
        const double u = reference_saturate((fed - k * sigma) / (1 + k * gain));
        double y = u;
        for (double& state : s) {
            const double v = (y - state) * G;
            y = v + state;
            state = y + v;
        }
        return y * scale;
    }
};
struct ReferenceMs20 {
    double s1 = 0, s2 = 0, s3 = 0;
    double process(double x, double hz, double resonance) {
        const double g = std::tan(pi * hz / audio_native_rate_hz), G = g / (1 + g);
        const double k = resonance * 2.2;
        const double scale = output_scale(ms20_oscillation_rms);
        const double drive = ms20_passband_gain * oscillation_trim(resonance) / scale;
        const double y1 = G * x + (1 - G) * s1;
        s1 = 2 * y1 - s1;
        // u = d y1 + HP(k y2(u)), with y2 = G u + (1-G) s2 and HP = (1-G)(in - s3).
        const double linear = (drive * y1 + (1 - G) * (k * (1 - G) * s2 - s3)) / (1 - k * G * (1 - G));
        const double u = reference_saturate(linear);
        const double y2 = G * u + (1 - G) * s2;
        s2 = 2 * y2 - s2;
        const double lowpass3 = G * (k * y2) + (1 - G) * s3;
        s3 = 2 * lowpass3 - s3;
        return y2 * scale;
    }
};

struct ReferenceDiode {
    double s[3]{}, highpass = 0, input_highpass = 0;
    double process(double x, double hz, double resonance, bool compensation) {
        const double g = std::tan(pi * hz / audio_native_rate_hz), G = g / (1 + g);
        const double gh = g * std::sqrt(3.0) / 8, H = 1 - gh / (1 + gh);
        const double k = resonance * 9.89 * 1.1;
        const double scale = output_scale(diode_oscillation_rms);
        const double input = diode_gain(g, resonance, compensation) * oscillation_trim(resonance) / scale * x;
        const double low = gh / (1 + gh) * (input - input_highpass) + input_highpass;
        input_highpass = 2 * low - input_highpass;
        const double fed = compensation ? input + k * (input - low) : input;
        // y3 = a u + b; u = input - k H (y3 - highpass).
        double a = 1, b = 0;
        for (double state : s) {
            a *= G;
            b = G * b + (1 - G) * state;
        }
        const double u = reference_saturate((fed - k * H * (b - highpass)) / (1 + k * H * a));
        double y = u;
        for (double& state : s) {
            const double v = (y - state) * G;
            y = v + state;
            state = y + v;
        }
        const double vh = (y - highpass) * gh / (1 + gh);
        highpass += 2 * vh;
        return y * scale;
    }
};

SLATE_TEST(character_reference_trajectories) {
    double maximum_error = 0;
    for (auto type : {CharacterFilterType::ladder24, CharacterFilterType::ms20, CharacterFilterType::diode18})
    for (float cutoff : {0.2f, 0.55f, 0.8f, 1.0f}) for (float resonance : {0.0f, 0.5f, 0.85f, 0.95f})
    for (bool compensation : {false, true}) {
        SynthesisFilterPrepared prepared{};
        assert(prepared.prepare(character_request(type, cutoff, resonance, compensation)));
        SynthesisFilter filter;
        assert(filter.initialize(prepared));
        ReferenceLadder ladder;
        ReferenceMs20 ms20;
        ReferenceDiode diode;
        const double hz = prepared.cutoff_hz();
        uint32_t phase = 0;
        for (unsigned block = 0; block < 64; ++block) {
            float signal[SLATE_AUDIO_BLOCK_FRAMES];
            double expected[SLATE_AUDIO_BLOCK_FRAMES];
            for (unsigned i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i, phase += 47721859u) {
                signal[i] = 0.5f * (static_cast<float>(phase >> 8) / 8388608.0f - 1);
                expected[i] = type == CharacterFilterType::ladder24 ?
                    ladder.process(signal[i], hz, resonance, compensation) :
                    type == CharacterFilterType::ms20 ? ms20.process(signal[i], hz, resonance) :
                    diode.process(signal[i], hz, resonance, compensation);
            }
            assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
            for (unsigned i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i) {
                assert(std::isfinite(signal[i]));
                maximum_error = std::fmax(maximum_error, std::fabs(signal[i] - expected[i]));
            }
        }
        assert(filter.faults() == 0);
    }
    std::printf("Character filter binary64 maximum absolute deviation %.3g\n", maximum_error);
    assert(maximum_error < 2e-3);
}

double settled_gain(CharacterFilterType type, float resonance, bool compensation) {
    constexpr float level = 0.02f;
    SynthesisFilterPrepared prepared{};
    assert(prepared.prepare(character_request(type, 0.6f, resonance, compensation)));
    SynthesisFilter filter;
    assert(filter.initialize(prepared));
    float signal[SLATE_AUDIO_BLOCK_FRAMES];
    for (unsigned block = 0; block < 400; ++block) {
        for (auto& sample : signal) sample = level;
        assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
    }
    return signal[SLATE_AUDIO_BLOCK_FRAMES - 1] / level;
}

/* Sine level at a quarter of the cutoff, inside the feedback high-pass passband. */
double passband_gain(bool compensation) {
    constexpr float cutoff = 0.7f, resonance = 0.9f, level = 0.02f;
    SynthesisFilterPrepared prepared{};
    assert(prepared.prepare(character_request(CharacterFilterType::diode18, cutoff, resonance, compensation)));
    SynthesisFilter filter;
    assert(filter.initialize(prepared));
    const double step = 2 * pi * prepared.cutoff_hz() / 4 / audio_native_rate_hz;
    double peak = 0;
    for (unsigned block = 0, frame = 0; block < 2000; ++block) {
        float signal[SLATE_AUDIO_BLOCK_FRAMES];
        for (auto& sample : signal) sample = static_cast<float>(level * std::sin(step * frame++));
        assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
        if (block >= 1000) for (float sample : signal) peak = std::fmax(peak, std::fabs(sample));
    }
    return peak / level;
}

/* Check each type's low-frequency gain at the same cutoff as settled_gain. */
SLATE_TEST(character_passband_levels) {
    SynthesisFilterPrepared probe{};
    assert(probe.prepare(character_request(CharacterFilterType::diode18, 0.6f, 0.9f)));
    const double g = std::tan(pi * probe.cutoff_hz() / audio_native_rate_hz);
    for (float resonance : {0.0f, 0.5f, 0.9f}) {
        const double k = resonance * ladder_maximum_feedback;
        const double loss = ladder_bass_loss_slope * k / (1 + ladder_bass_loss_slope * k);
        assert(std::fabs(settled_gain(CharacterFilterType::ladder24, resonance, false) -
                         (1 - loss) * ladder_makeup(g, loss)) < 5e-3);
        assert(std::fabs(settled_gain(CharacterFilterType::ladder24, resonance, true) - 1) < 5e-3);
    }
    assert(std::fabs(settled_gain(CharacterFilterType::ms20, 0.5f, false) - ms20_passband_gain) < 5e-3);
    assert(std::fabs(settled_gain(CharacterFilterType::diode18, 0.9f, false) - diode_gain(g, 0.9, false)) < 5e-2);
    assert(std::fabs(settled_gain(CharacterFilterType::diode18, 0.9f, true) - diode_compensated_passband_gain) < 5e-3);
    const double thin = passband_gain(false), compensated = passband_gain(true);
    std::printf("Diode 18 passband at 90%% resonance: %.2f dB, compensated %.2f dB\n",
                20 * std::log10(thin), 20 * std::log10(compensated));
    assert(thin < compensated);
}

double ringing_tail(CharacterFilterType type, float resonance) {
    SynthesisFilterPrepared prepared{};
    assert(prepared.prepare(character_request(type, 0.55f, resonance)));
    SynthesisFilter filter;
    assert(filter.initialize(prepared));
    double tail = 0;
    for (unsigned block = 0; block < 3000; ++block) {
        float signal[SLATE_AUDIO_BLOCK_FRAMES]{};
        if (block == 0) signal[0] = 0.25f;
        assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
        for (float sample : signal) {
            assert(std::isfinite(sample) && std::fabs(sample) <= 2 * character_saturation_level * diode_output_scale);
            if (block >= 2900) tail = std::fmax(tail, std::fabs(sample));
        }
    }
    assert(filter.faults() == 0);
    return tail;
}

SLATE_TEST(self_oscillation_onset) {
    for (auto type : {CharacterFilterType::ladder24, CharacterFilterType::ms20, CharacterFilterType::diode18}) {
        assert(ringing_tail(type, 0.85f) < 1e-6);
        const double sustained = ringing_tail(type, 1.0f);
        std::printf("Character type %u sustained oscillation peak %.4f\n", static_cast<unsigned>(type), sustained);
        assert(sustained > 0.01);
    }
}

constexpr DriveType drive_types[] = {DriveType::soft, DriveType::warm, DriveType::hard,
                                     DriveType::fuzz, DriveType::fold, DriveType::square};

/* Free oscillation survives the whole Drive range: the post-filter saturator never chokes the loop. */
double driven_oscillation(CharacterFilterType type, float drive_amount, DriveType drive_type) {
    SynthesisFilterPrepared prepared{};
    const auto request = character_request(type, 0.55f, 1);
    assert(prepared.prepare(request));
    SynthesisFilter filter;
    assert(filter.initialize(prepared));
    set_drive_amount(filter, request, prepared, drive_amount, drive_type);
    float low = INFINITY, high = -INFINITY;
    for (unsigned block = 0; block < 3000; ++block) {
        float signal[SLATE_AUDIO_BLOCK_FRAMES]{};
        if (block == 0) signal[0] = 0.25f;
        assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
        if (block < 2900) continue;
        for (float sample : signal) {
            low = std::fmin(low, sample);
            high = std::fmax(high, sample);
        }
    }
    return high - low;
}

SLATE_TEST(drive_keeps_oscillation) {
    constexpr double minimum_swing = 0.1;
    for (auto type : {CharacterFilterType::ladder24, CharacterFilterType::ms20, CharacterFilterType::diode18})
        for (auto drive_type : drive_types)
            for (float drive_amount : {0.0f, 0.25f, 0.50f, 1.0f})
                assert(driven_oscillation(type, drive_amount, drive_type) > minimum_swing);
}

/* Independent binary64 reference for the C2-quintic dry + wet Drive transfer, ratio bounds,
 * exact settled bypass, non-finite propagation, and split-block ramp invariance. */
double reference_drive_sample(double x, double amount) {
    if (!(amount > 0.0)) return x;
    const double a = std::fmin(amount, 1.0);
    const double mix = drive_maximum_wet_mix * a;
    const double slope = 1.0 + (drive_maximum_wet_slope - 1.0) * a;
    const double t = (8.0 / 15.0) * slope * x / drive_wet_ceiling;
    double q = 0.0;
    if (std::fabs(t) >= 1.0) q = t < 0.0 ? -(8.0 / 15.0) : (8.0 / 15.0);
    else q = t * (1.0 - t * t * (2.0 / 3.0 - 0.2 * t * t));
    return (1.0 - mix) * x + mix * drive_wet_ceiling * (15.0 / 8.0) * q;
}

SLATE_TEST(drive_transfer_and_bounds) {
    constexpr float test_inputs[] = {0.0f, 1e-5f, 1e-3f, 0.05f, 0.18f, 0.25f, 0.50f, 1.0f, 2.5f, 4.0f};
    double max_error = 0.0;
    double observed_min_ratio = INFINITY, observed_max_ratio = -INFINITY;
    for (int step = 0; step <= 20; ++step) {
        const float amount = static_cast<float>(step) / 20.0f;
        const auto sat = prepare_drive_saturator(amount);
        for (float magnitude : test_inputs) {
            for (float sign : {1.0f, -1.0f}) {
                const float x = sign * magnitude;
                float out = x;
                render_drive_saturator(&x, &out, 1, sat);
                const double ref = reference_drive_sample(x, amount);
                max_error = std::fmax(max_error, std::fabs(out - ref));
                if (magnitude == 0.0f) {
                    assert(out == 0.0f);
                } else {
                    if (step == 0) assert(out == x);
                    const double ratio = static_cast<double>(out) / static_cast<double>(x);
                    observed_min_ratio = std::fmin(observed_min_ratio, ratio);
                    observed_max_ratio = std::fmax(observed_max_ratio, ratio);
                    assert(ratio >= drive_minimum_magnitude_ratio - 1e-5 &&
                           ratio <= drive_maximum_magnitude_ratio + 1e-5);
                }
            }
        }
        // Polarity symmetry and non-finite propagation.
        float probe[3] = {NAN, INFINITY, -INFINITY};
        render_drive_saturator(probe, probe, 3, sat);
        assert(std::isnan(probe[0]) && std::isinf(probe[1]) && probe[1] > 0 &&
               std::isinf(probe[2]) && probe[2] < 0);
    }
    std::printf("Drive binary64 max error %.3g, ratio [%.4f .. %.4f]\n",
                max_error, observed_min_ratio, observed_max_ratio);
    assert(max_error < 1e-6);

    // Block ramp bounds and split-block equivalence (0 -> 1, 1 -> 0, 0.2 -> 0.8).
    const std::pair<float, float> transitions[] = {{0.0f, 1.0f}, {1.0f, 0.0f}, {0.2f, 0.8f}};
    for (const auto& [from_amt, to_amt] : transitions) {
        const auto from = prepare_drive_saturator(from_amt);
        const auto to = prepare_drive_saturator(to_amt);
        float whole[SLATE_AUDIO_BLOCK_FRAMES], split[SLATE_AUDIO_BLOCK_FRAMES];
        for (uint16_t i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i)
            whole[i] = split[i] = (i % 2 == 0 ? 1.0f : -1.0f) * (0.01f + 0.12f * static_cast<float>(i));
        const auto end_whole = render_drive_saturator_ramp(whole, whole, SLATE_AUDIO_BLOCK_FRAMES, from, to);
        assert(end_whole == to);
        constexpr uint16_t cut = 11;
        render_drive_saturator_ramp(split, split, cut, from, to, 0, SLATE_AUDIO_BLOCK_FRAMES);
        const auto end_split = render_drive_saturator_ramp(split + cut, split + cut,
                                                           SLATE_AUDIO_BLOCK_FRAMES - cut, from, to,
                                                           cut, SLATE_AUDIO_BLOCK_FRAMES);
        assert(end_split == to);
        for (uint16_t i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i) {
            const float x = (i % 2 == 0 ? 1.0f : -1.0f) * (0.01f + 0.12f * static_cast<float>(i));
            assert(std::fabs(whole[i] - split[i]) < 1e-6f);
            const double ratio = static_cast<double>(whole[i]) / static_cast<double>(x);
            assert(ratio >= drive_minimum_magnitude_ratio - 1e-5 &&
                   ratio <= drive_maximum_magnitude_ratio + 1e-5);
        }
        if (to_amt == 0.0f) {
            const float last_x = (31 % 2 == 0 ? 1.0f : -1.0f) * (0.01f + 0.12f * 31.0f);
            assert(whole[SLATE_AUDIO_BLOCK_FRAMES - 1] == last_x);
        }
    }

    // Exact settled bypass through SynthesisFilter including resonant peaks and free oscillation.
    for (auto type : {CharacterFilterType::clean12, CharacterFilterType::ladder24,
                      CharacterFilterType::ms20, CharacterFilterType::diode18}) {
        SynthesisFilterPrepared prepared{};
        const auto request = character_request(type, 0.72f, type == CharacterFilterType::clean12 ? 0.9f : 1.0f);
        assert(prepared.prepare(request));
        SynthesisFilter dry_filter, zero_drive_filter;
        assert(dry_filter.initialize(prepared) && zero_drive_filter.initialize(prepared));
        set_drive_amount(zero_drive_filter, request, prepared, 0.0f);
        for (unsigned block = 0; block < 128; ++block) {
            float a[SLATE_AUDIO_BLOCK_FRAMES]{}, b[SLATE_AUDIO_BLOCK_FRAMES]{};
            for (unsigned i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i)
                a[i] = b[i] = block == 0 && i == 0 ? 0.5f : (block < 16 ? 0.25f * std::sin(0.1f * i) : 0.0f);
            assert(dry_filter.begin_block(prepared));
            set_drive_amount(zero_drive_filter, request, prepared, 0.0f);
            assert(dry_filter.render(a, a, SLATE_AUDIO_BLOCK_FRAMES));
            assert(zero_drive_filter.render(b, b, SLATE_AUDIO_BLOCK_FRAMES));
            for (unsigned i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i) assert(a[i] == b[i]);
        }
    }
}

/* Independent binary64 reference for the shaped transfers. */
double reference_curve(double t, DriveType type) {
    constexpr double pi = 3.14159265358979323846;
    switch (type) {
    case DriveType::warm: return t >= 1 ? 2.0 / 3.0 : (t >= 0 ? t - t * t * t / 3 : std::fmax(t, -0.25));
    case DriveType::fuzz: {
        const double magnitude = std::fabs(t);
        return std::fmin(1.0, (magnitude < 1 ? t * t : 2 * magnitude - 1) + 0.25 * t);
    }
    case DriveType::fold: return std::sin(pi / 2 * t);
    default: return std::fmax(-1.0, std::fmin(1.0, t));
    }
}

double reference_shaped_sample(double x, double amount, DriveType type) {
    const DriveShape& shape = drive_shape(type);
    const double mix = std::fmin(1.0, 2 * amount);
    const double scale = shape.minimum_gain + (static_cast<double>(shape.maximum_gain) - shape.minimum_gain) * amount;
    return (1 - mix) * x + mix * shape.makeup * reference_curve(scale * x, type);
}

SLATE_TEST(drive_shapes_match_reference) {
    for (auto type : drive_types) {
        if (type == DriveType::soft) continue;
        double error = 0;
        for (int step = 1; step <= 20; ++step) {
            const float amount = static_cast<float>(step) / 20;
            const auto state = prepare_drive_saturator(amount, type);
            float inputs[SLATE_AUDIO_BLOCK_FRAMES], steady[SLATE_AUDIO_BLOCK_FRAMES], ramped[SLATE_AUDIO_BLOCK_FRAMES];
            for (int span = 0; span < 64; ++span) {
                for (uint16_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame)
                    inputs[frame] = static_cast<float>(span * int{SLATE_AUDIO_BLOCK_FRAMES} + frame - 1024) / 512;
                render_drive_saturator(inputs, steady, SLATE_AUDIO_BLOCK_FRAMES, state);
                render_drive_saturator_ramp(inputs, ramped, SLATE_AUDIO_BLOCK_FRAMES, state, state);
                for (uint16_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame) {
                    const double x = inputs[frame], reference = reference_shaped_sample(x, amount, type);
                    error = std::fmax(error, std::fmax(std::fabs(steady[frame] - reference),
                                                       std::fabs(ramped[frame] - reference)));
                    if (x == 0) assert(steady[frame] == 0 && ramped[frame] == 0);
                }
            }
            float probe[3] = {NAN, INFINITY, -INFINITY};
            render_drive_saturator(probe, probe, 3, state);
            for (float sample : probe) assert(!std::isfinite(sample));
        }
        std::printf("Drive type %u binary64 max error %.3g\n", static_cast<unsigned>(type), error);
        assert(error < 2e-5);
        assert(prepare_drive_saturator(0, type) == prepare_drive_saturator(0));
    }
}

struct DriveSpectrum {
    double rms, dc, alias_db, harmonics[12];
};

/* Spectrum of a sine whose frequency is a whole odd number of cycles per window. */
DriveSpectrum drive_spectrum(DriveType type, float amount, double peak, double frequency) {
    constexpr int window = 4096;
    constexpr double pi = 3.14159265358979323846;
    const int cycles = static_cast<int>(frequency * window / static_cast<double>(audio_native_rate_hz)) | 1;
    const auto state = prepare_drive_saturator(amount, type);
    static float signal[window];
    for (int frame = 0; frame < window; ++frame)
        signal[frame] = static_cast<float>(peak * std::sin(2 * pi * cycles * frame / window));
    render_drive_saturator(signal, signal, window, state);
    DriveSpectrum result{};
    double power = 0;
    for (float sample : signal) result.dc += sample / window;
    for (float sample : signal) power += (sample - result.dc) * (sample - result.dc) / window;
    double harmonic_power = 0;
    for (int order = 1; order * cycles < window / 2; ++order) {
        double real = 0, imaginary = 0;
        for (int frame = 0; frame < window; ++frame) {
            const double angle = 2 * pi * (static_cast<long long>(order) * cycles * frame % window) / window;
            real += signal[frame] * std::cos(angle);
            imaginary += signal[frame] * std::sin(angle);
        }
        const double magnitude = 2 * std::hypot(real, imaginary) / window;
        harmonic_power += magnitude * magnitude / 2;
        if (order <= 12) result.harmonics[order - 1] = magnitude;
    }
    result.rms = std::sqrt(power);
    result.alias_db = 10 * std::log10(std::fmax(power - harmonic_power, 1e-12) / power);
    return result;
}

SLATE_TEST(drive_types_are_distinct_and_bounded) {
    constexpr double nominal_peak = drive_shaped_calibration_peak, low_pitch = 200;
    constexpr double level_tolerance_db = 3, makeup_tolerance_db = 0.1, dc_limit = 0.03;
    constexpr double alias_limit_db = -25, fuzz_alias_limit_db = -20, square_alias_limit_db = -15;
    constexpr double minimum_profile_distance_db = 4, profile_floor_db = -60;
    const auto decibels = [](double ratio) { return 20 * std::log10(std::fmax(ratio, 1e-9)); };
    const double input_rms = nominal_peak / std::sqrt(2.0);
    const auto profile = [&](const DriveSpectrum& tone, double* levels) {
        double total = 0;
        for (double magnitude : tone.harmonics) total += magnitude * magnitude;
        for (unsigned order = 0; order < 12; ++order)
            levels[order] = std::fmax(profile_floor_db, decibels(tone.harmonics[order] / std::sqrt(total)));
    };
    for (float amount : {0.25f, 0.5f, 0.75f, 1.0f}) {
        double profiles[std::size(drive_types)][12];
        for (unsigned index = 0; index < std::size(drive_types); ++index) {
            const auto type = drive_types[index];
            const auto tone = drive_spectrum(type, amount, nominal_peak, low_pitch);
            profile(tone, profiles[index]);
            const double level = decibels(tone.rms / input_rms);
            const double alias = drive_spectrum(type, amount, nominal_peak, 3000).alias_db;
            std::printf("Drive type %u %3.0f%%: level %+5.2f dB, DC %.4f, H2 %4.0f H3 %4.0f H5 %4.0f dB, "
                        "alias 1/3/5 kHz %4.0f %4.0f %4.0f dB\n", static_cast<unsigned>(type), amount * 100.0f, level,
                        tone.dc, decibels(tone.harmonics[1] / tone.harmonics[0]),
                        decibels(tone.harmonics[2] / tone.harmonics[0]), decibels(tone.harmonics[4] / tone.harmonics[0]),
                        drive_spectrum(type, amount, nominal_peak, 1000).alias_db, alias,
                        drive_spectrum(type, amount, nominal_peak, 5000).alias_db);
            const double alias_limit = type == DriveType::square ? square_alias_limit_db
                                     : (type == DriveType::fuzz ? fuzz_alias_limit_db : alias_limit_db);
            /* Asymmetric types leave DC for the filter's blocker (drive_dc_is_blocked). */
            assert(std::fabs(level) <= level_tolerance_db && alias <= alias_limit &&
                   (drive_adds_dc(type) || std::fabs(tone.dc) <= dc_limit));
            if (amount == 1.0f && type != DriveType::soft) assert(std::fabs(level) <= makeup_tolerance_db);
        }
        if (amount != 1.0f) continue;
        for (unsigned a = 0; a < std::size(drive_types); ++a)
            for (unsigned b = a + 1; b < std::size(drive_types); ++b) {
                double sum = 0;
                for (unsigned order = 0; order < 12; ++order)
                    sum += (profiles[a][order] - profiles[b][order]) * (profiles[a][order] - profiles[b][order]);
                const double distance = std::sqrt(sum / 12);
                std::printf("Drive types %u/%u profile distance %.1f dB\n", a, b, distance);
                assert(distance >= minimum_profile_distance_db);
            }
    }
}

/* A type change passes through bypass over two blocks and ends exactly on the new transfer. */
SLATE_TEST(drive_type_change_is_continuous) {
    constexpr float level = 0.2f, maximum_step = 0.02f;
    SynthesisFilterPrepared prepared{};
    const auto request = character_request(CharacterFilterType::clean12, 0.9f, 0);
    assert(prepared.prepare(request));
    // Constant input: the DC blocker of asymmetric types removes it, so those pairs run on a sine below.
    for (auto from : drive_types)
        for (auto to : drive_types) {
            if (drive_adds_dc(from) || drive_adds_dc(to)) continue;
            SynthesisFilter filter;
            assert(filter.initialize(prepared));
            float previous = 0;
            for (unsigned block = 0; block < 40; ++block) {
                set_drive_amount(filter, request, prepared, 1, block < 30 ? from : to);
                float signal[SLATE_AUDIO_BLOCK_FRAMES];
                for (float& sample : signal) sample = level;
                assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
                for (float sample : signal) {
                    if (block >= 20) assert(std::fabs(sample - previous) < maximum_step);
                    previous = sample;
                }
                if (block == 30 && from != to) assert(std::fabs(previous - level) < 1e-5f);
            }
            float expected = level;
            render_drive_saturator(&expected, &expected, 1, prepare_drive_saturator(1, to));
            assert(std::fabs(previous - expected) < 1e-5f);
        }
}

/* Asymmetric types leave no DC on a sustained tone, and switching to or from them stays continuous. */
SLATE_TEST(drive_dc_is_blocked) {
    constexpr float level = 0.5f, tone_hz = 110.0f, maximum_dc_ratio = 1e-2f, maximum_step = 0.05f;
    constexpr unsigned settle_blocks = 2600, measure_blocks = 1300;
    SynthesisFilterPrepared prepared{};
    const auto request = character_request(CharacterFilterType::clean12, 0.9f, 0);
    assert(prepared.prepare(request));
    const float phase_step = 2.0f * filter_pi * tone_hz / audio_native_rate_hz;
    for (auto type : drive_types) {
        if (!drive_adds_dc(type)) continue;
        SynthesisFilter filter;
        assert(filter.initialize(prepared));
        set_drive_amount(filter, request, prepared, 1, type);
        double sum = 0, power = 0;
        float phase = 0;
        for (unsigned block = 0; block < settle_blocks + measure_blocks; ++block) {
            float signal[SLATE_AUDIO_BLOCK_FRAMES];
            for (float& sample : signal) {
                sample = level * std::sin(phase);
                phase = std::fmod(phase + phase_step, 2.0f * filter_pi);
            }
            assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
            if (block < settle_blocks) continue;
            for (float sample : signal) {
                sum += sample;
                power += double(sample) * sample;
            }
        }
        const double count = double(measure_blocks) * SLATE_AUDIO_BLOCK_FRAMES;
        assert(std::fabs(sum / count) < maximum_dc_ratio * std::sqrt(power / count));
    }
    for (auto from : drive_types)
        for (auto to : drive_types) {
            if (from == to || (!drive_adds_dc(from) && !drive_adds_dc(to))) continue;
            SynthesisFilter filter;
            assert(filter.initialize(prepared));
            float previous = 0, phase = 0;
            for (unsigned block = 0; block < 400; ++block) {
                set_drive_amount(filter, request, prepared, 1, block < 300 ? from : to);
                float signal[SLATE_AUDIO_BLOCK_FRAMES];
                for (float& sample : signal) {
                    sample = level * std::sin(phase);
                    phase = std::fmod(phase + phase_step, 2.0f * filter_pi);
                }
                assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
                for (float sample : signal) {
                    if (block >= 290) assert(std::fabs(sample - previous) < maximum_step);
                    previous = sample;
                }
            }
        }
}

/* A Drive edit ramps across the block including bypass exit/entry and concurrent type crossfades. */
SLATE_TEST(drive_edit_is_continuous) {
    SynthesisFilterPrepared prepared{};
    const auto request = character_request(CharacterFilterType::clean12, 0.9f, 0);
    assert(prepared.prepare(request));
    SynthesisFilter filter;
    assert(filter.initialize(prepared));
    set_drive_amount(filter, request, prepared, 0.0f);
    float signal[SLATE_AUDIO_BLOCK_FRAMES];
    float previous = 0;
    double largest_step = 0;
    for (unsigned block = 0; block < 400; ++block) {
        if (block == 200) set_drive_amount(filter, request, prepared, 1.0f);
        if (block == 300) set_drive_amount(filter, request, prepared, 0.0f);
        for (unsigned i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i)
            signal[i] = 0.2f * static_cast<float>(std::sin(2 * pi * 440 * (block * SLATE_AUDIO_BLOCK_FRAMES + i) /
                                                           audio_native_rate_hz));
        assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
        for (float sample : signal) {
            if (block >= 190) largest_step = std::fmax(largest_step, std::fabs(sample - previous));
            previous = sample;
        }
    }
    std::printf("Drive edit largest sample step %.4f\n", largest_step);
    assert(largest_step < 0.08);

    // Concurrent filter type crossfade and Drive edit stay bounded and continuous.
    SynthesisFilterPrepared clean{}, ladder{};
    const auto clean_req = character_request(CharacterFilterType::clean12, 0.65f, 0.5f);
    const auto ladder_req = character_request(CharacterFilterType::ladder24, 0.65f, 0.5f, true);
    assert(clean.prepare(clean_req) && ladder.prepare(ladder_req));
    SynthesisFilter cross;
    assert(cross.initialize(clean));
    set_drive_amount(cross, clean_req, clean, 0.0f);
    for (unsigned block = 0; block < 40; ++block) {
        for (auto& s : signal) s = 0.15f;
        assert(cross.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
    }
    previous = signal[SLATE_AUDIO_BLOCK_FRAMES - 1];
    set_drive_amount(cross, ladder_req, ladder, 1.0f);
    for (unsigned half = 0; half < 2; ++half) {
        for (auto& s : signal) s = 0.15f;
        assert(cross.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES / 2));
        for (unsigned i = 0; i < SLATE_AUDIO_BLOCK_FRAMES / 2; ++i) {
            assert(std::isfinite(signal[i]) && std::fabs(signal[i] - previous) < 0.05f);
            previous = signal[i];
        }
    }
    assert(cross.faults() == 0);
}

SLATE_TEST(character_recovery_and_crossfade) {
    for (auto type : {CharacterFilterType::ladder24, CharacterFilterType::ms20, CharacterFilterType::diode18}) {
        SynthesisFilterPrepared prepared{};
        assert(prepared.prepare(character_request(type, 0.7f, 1)));
        SynthesisFilter filter;
        assert(filter.initialize(prepared));
        uint32_t random = 7;
        for (unsigned block = 0; block < 2000; ++block) {
            float signal[SLATE_AUDIO_BLOCK_FRAMES];
            for (auto& sample : signal) {
                random = random * 1664525u + 1013904223u;
                sample = random & 0x80000000u ? 2.0f : -2.0f;
            }
            assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
            for (float sample : signal) assert(std::isfinite(sample) && std::fabs(sample) <= 4 * character_saturation_level * diode_output_scale);
        }
        assert(filter.faults() == 0);
        float invalid[] = {NAN, INFINITY, -INFINITY, std::numeric_limits<float>::max(), 0.25f};
        assert(filter.render(invalid, invalid, 5));
        for (float sample : invalid) assert(std::isfinite(sample));
        float next[SLATE_AUDIO_BLOCK_FRAMES]{};
        assert(filter.render(next, next, SLATE_AUDIO_BLOCK_FRAMES));
        for (float sample : next) assert(std::isfinite(sample));
        assert(filter.faults() <= 1);
    }
    SynthesisFilterPrepared clean{}, ladder{};
    assert(clean.prepare({0.6f, 0.5f}) && ladder.prepare(character_request(CharacterFilterType::ladder24, 0.6f, 0.5f)));
    SynthesisFilter filter;
    assert(filter.initialize(clean));
    float signal[SLATE_AUDIO_BLOCK_FRAMES];
    for (unsigned block = 0; block < 100; ++block) {
        for (auto& sample : signal) sample = 0.1f;
        assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES));
    }
    float previous = signal[SLATE_AUDIO_BLOCK_FRAMES - 1];
    assert(filter.begin_block(ladder));
    for (unsigned half = 0; half < 2; ++half) {
        for (auto& sample : signal) sample = 0.1f;
        assert(filter.render(signal, signal, SLATE_AUDIO_BLOCK_FRAMES / 2));
        for (unsigned i = 0; i < SLATE_AUDIO_BLOCK_FRAMES / 2; ++i) {
            assert(std::fabs(signal[i] - previous) < 0.01f);
            previous = signal[i];
        }
    }
    assert(filter.faults() == 0);
}
}
SLATE_TEST(retained_history_references) {
    retained_history_reference(16);
    retained_history_reference(utility_lowpass_state_limit);
}
