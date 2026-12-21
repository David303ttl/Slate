/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Level of the character filters against Clean 12 over Drive (0..100%), resonance, input level,
 * cutoff, pitch and waveform families, reporting Drive output and post-VCA output separately. */
#include "host_test.h"
#include "synthesis_filter.h"
#include "envelope.h"
#include "filter_frequency.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <vector>

namespace {
using namespace slate;

constexpr unsigned total_frames = 36000;
constexpr unsigned settle_frames = 18000;
constexpr float nominal_peak = 0.25f;
constexpr float nominal_cutoff_hz = 4000;
constexpr float nominal_pitch_hz = 130.8f;
constexpr float drive_amounts[] = {0.0f, 0.2f, 0.5f, 0.75f, 1.0f};
constexpr float resonances[] = {0.5f, 0.75f, 1.0f};
constexpr float input_offsets_db[] = {-12, 0, 12};
constexpr float cutoffs_hz[] = {1000, 4000, 9000};
constexpr float pitches_hz[] = {65.4f, 130.8f, 261.6f};
constexpr double pi = 3.14159265358979323846;
/* Nominal program level against Clean 12 at the same Drive. */
constexpr double nominal_level_band_db = 1.5;
/* Louder than Clean 12 over cutoff, pitch and input; quieter is saturation and is bounded separately. */
constexpr double grid_spike_limit_db = 4.5;
constexpr double grid_compression_limit_db = -12.0;
/* Free-oscillation RMS spread between types at one Drive. */
constexpr double oscillation_spread_limit_db = 1.0;
constexpr double oscillation_cutoff_spread_limit_db = 3.0;
constexpr double oscillation_floor_dbfs = -26.0;
constexpr float oscillation_resonance_floor = 0.95f;
constexpr float oscillation_resonance_ceiling = 1.0f;

struct Variant {
    const char* name;
    CharacterFilterType type;
    bool bass;
};
constexpr Variant variants[] = {
    {"LD24 BASS OFF", CharacterFilterType::ladder24, false}, {"LD24 BASS ON ", CharacterFilterType::ladder24, true},
    {"MS20         ", CharacterFilterType::ms20, false},
    {"DI18 BASS OFF", CharacterFilterType::diode18, false}, {"DI18 BASS ON ", CharacterFilterType::diode18, true},
};

double db(double ratio) { return 20 * std::log10(ratio); }
double rms_of(const std::vector<float>& samples, unsigned start = settle_frames) {
    double energy = 0;
    for (unsigned i = start; i < samples.size(); ++i) energy += static_cast<double>(samples[i]) * samples[i];
    return std::sqrt(energy / (samples.size() - start));
}
double peak_of(const std::vector<float>& samples, unsigned start = settle_frames) {
    double peak = 0;
    for (unsigned i = start; i < samples.size(); ++i) peak = std::fmax(peak, std::fabs(samples[i]));
    return peak;
}

float cutoff_for_hz(float hz) {
    float low = 0, high = 1;
    for (unsigned i = 0; i < 40; ++i) {
        const float mid = (low + high) / 2;
        SynthesisFilterPrepared prepared{};
        assert(prepared.prepare({mid, 0}));
        (prepared.cutoff_hz() < hz ? low : high) = mid;
    }
    return (low + high) / 2;
}

std::vector<float> render_drive_stage(const SynthesisFilterRequest& request, float drive_amount,
                                      const std::vector<float>& input) {
    SynthesisFilterPrepared prepared{};
    assert(prepared.prepare(request));
    SynthesisFilterControls controls{};
    controls.authored = request;
    controls.drive_amount = drive_amount;
    controls.drive = prepare_drive_saturator(drive_amount);
    SynthesisFilterPrepared resolved{};
    SynthesisFilter filter;
    assert(filter.initialize(prepared));
    std::vector<float> output(input.size());
    for (unsigned at = 0; at < input.size(); at += SLATE_AUDIO_BLOCK_FRAMES) {
        const uint16_t frames = static_cast<uint16_t>(std::fmin(SLATE_AUDIO_BLOCK_FRAMES, input.size() - at));
        assert(filter.begin_block(controls, prepared, resolved, 0, 0, 0));
        assert(filter.render(input.data() + at, output.data() + at, frames));
    }
    assert(filter.faults() == 0);
    return output;
}

std::vector<float> render_vca_stage(std::vector<float> signal, float amp_gain = 1.0f) {
    EnvelopeState amp{1.0f, 1.0f, 1.0f, {}, 0, EnvelopeStage::sustain_hold};
    const EnvelopeControls controls{{}, {}, {}, 1.0f};
    AmplifierGain gain{};
    gain.reset(amp_gain);
    for (unsigned at = 0; at < signal.size(); at += SLATE_AUDIO_BLOCK_FRAMES) {
        const uint16_t frames = static_cast<uint16_t>(std::fmin(SLATE_AUDIO_BLOCK_FRAMES, signal.size() - at));
        apply_amplifier_block(amp, controls, signal.data() + at, frames, gain);
    }
    return signal;
}

std::vector<float> sawtooth(float pitch_hz, float peak) {
    std::vector<float> samples(total_frames);
    double phase = 0;
    for (auto& sample : samples) {
        sample = peak * static_cast<float>(2 * phase - 1);
        phase += pitch_hz / audio_native_rate_hz;
        if (phase >= 1) phase -= 1;
    }
    return samples;
}

std::vector<float> narrow_pulse(float pitch_hz, float peak) {
    std::vector<float> samples(total_frames);
    double phase = 0;
    for (auto& sample : samples) {
        sample = peak * (phase < 0.1 ? 1.0f : -(1.0f / 9.0f));
        phase += pitch_hz / audio_native_rate_hz;
        if (phase >= 1) phase -= 1;
    }
    return samples;
}

std::vector<float> triangle(float pitch_hz, float peak) {
    std::vector<float> samples(total_frames);
    double phase = 0;
    for (auto& sample : samples) {
        sample = peak * static_cast<float>(phase < 0.5 ? 4 * phase - 1 : 3 - 4 * phase);
        phase += pitch_hz / audio_native_rate_hz;
        if (phase >= 1) phase -= 1;
    }
    return samples;
}

std::vector<float> bass_wavetable(float pitch_hz, float peak) {
    std::vector<float> samples(total_frames);
    double phase = 0;
    for (auto& sample : samples) {
        const double raw = std::sin(2 * pi * phase) + 0.18 * std::sin(4 * pi * phase) +
            0.05 * std::sin(6 * pi * phase);
        sample = static_cast<float>(peak * raw / 1.15);
        phase += pitch_hz / audio_native_rate_hz;
        if (phase >= 1) phase -= 1;
    }
    return samples;
}

SynthesisFilterRequest request_for(const Variant* variant, float cutoff, float resonance) {
    SynthesisFilterRequest request{cutoff, resonance};
    if (variant != nullptr) {
        request.type = variant->type;
        request.bass_compensation = variant->bass;
    }
    return request;
}

double program_level_db(const Variant* variant, float cutoff, float resonance, float drive_amount, float pitch_hz,
                        float input_offset_db) {
    const auto input = sawtooth(pitch_hz, nominal_peak * static_cast<float>(std::pow(10.0, input_offset_db / 20)));
    return db(rms_of(render_drive_stage(request_for(variant, cutoff, resonance), drive_amount, input)));
}

double oscillation_db(const Variant& variant, float cutoff, float resonance, float drive_amount) {
    std::vector<float> kick(total_frames, 0.0f);
    kick[0] = nominal_peak;
    return db(rms_of(render_drive_stage(request_for(&variant, cutoff, resonance), drive_amount, kick)));
}

/* The settled window spans a fractional number of cycles. Window both bins to limit leakage. */
double tone_magnitude(const std::vector<float>& samples, double hz) {
    const double phase_step = 2 * pi * hz / audio_native_rate_hz;
    const double window_step = 2 * pi / (samples.size() - settle_frames);
    double real = 0, imaginary = 0;
    for (unsigned i = settle_frames; i < samples.size(); ++i) {
        const double sample = samples[i] * (1 - std::cos(window_step * (i - settle_frames)));
        real += sample * std::cos(phase_step * i);
        imaginary -= sample * std::sin(phase_step * i);
    }
    return std::hypot(real, imaginary);
}

SLATE_TEST(ladder_bass_balance) {
    constexpr float pitch_hz = 110;
    constexpr float mid_hz = 8 * pitch_hz;
    constexpr double minimum_contrast_db = 8, minimum_open_contrast_db = 6, maximum_contrast_db = 10;
    const auto input = sawtooth(pitch_hz, nominal_peak);
    for (float hz : {1000.0f, 2000.0f, 4000.0f, 9000.0f}) {
        const float cutoff = cutoff_for_hz(hz);
        const auto render = [&](float resonance, bool bass) {
            return render_drive_stage({cutoff, resonance, CharacterFilterType::ladder24, bass}, 0, input);
        };
        assert(render(0, false) == render(0, true));
        const auto off = render(0.75f, false);
        const auto on = render(0.75f, true);
        const double bass_db = db(tone_magnitude(on, pitch_hz) / tone_magnitude(off, pitch_hz));
        const double mid_db = db(tone_magnitude(on, mid_hz) / tone_magnitude(off, mid_hz));
        const double contrast_db = bass_db - mid_db;
        std::printf("LD24 BASS ON minus OFF at %.0f Hz: fundamental %+.2f dB, H8 %+.2f dB, balance %+.2f dB\n",
                    hz, bass_db, mid_db, contrast_db);
        assert(bass_db > 0 && mid_db < 0);
        const double minimum_db = hz >= nominal_cutoff_hz ? minimum_open_contrast_db : minimum_contrast_db;
        assert(contrast_db >= minimum_db && contrast_db <= maximum_contrast_db);
    }
}

SLATE_TEST(nominal_level_over_drive) {
    const float cutoff = cutoff_for_hz(nominal_cutoff_hz);
    double worst = 0;
    for (float resonance : resonances) {
        std::printf("Nominal level against Clean 12 at the same Drive, resonance %.2f\n", resonance);
        for (const auto& variant : variants) {
            std::printf("  %s", variant.name);
            for (float drive : drive_amounts) {
                const double clean = program_level_db(nullptr, cutoff, resonance, drive, nominal_pitch_hz, 0);
                const double level = program_level_db(&variant, cutoff, resonance, drive, nominal_pitch_hz, 0);
                std::printf(" %+5.2f", level - clean);
                worst = std::fmax(worst, std::fabs(level - clean));
            }
            std::printf("\n");
        }
    }
    std::printf("Worst nominal deviation %.2f dB\n", worst);
    assert(worst <= nominal_level_band_db);
}

SLATE_TEST(level_over_cutoff_pitch_and_input) {
    double spike = -INFINITY, compression = INFINITY;
    for (float resonance : resonances) {
        if (resonance >= oscillation_resonance_floor) continue;
        double high[std::size(variants)], low[std::size(variants)];
        for (auto& value : high) value = -INFINITY;
        for (auto& value : low) value = INFINITY;
        for (float cutoff_hz : cutoffs_hz) {
            const float cutoff = cutoff_for_hz(cutoff_hz);
            for (float pitch : pitches_hz) for (float input : input_offsets_db) {
                const double clean = program_level_db(nullptr, cutoff, resonance, 0.0f, pitch, input);
                for (unsigned index = 0; index < std::size(variants); ++index) {
                    const double deviation =
                        program_level_db(&variants[index], cutoff, resonance, 0.0f, pitch, input) - clean;
                    if (deviation > high[index]) {
                        high[index] = deviation;
                        if (deviation > grid_spike_limit_db)
                            std::printf("  %s above: %.0f Hz, %.1f Hz, input %+.0f dB: %+.2f dB\n",
                                        variants[index].name, cutoff_hz, pitch, input, deviation);
                    }
                    low[index] = std::fmin(low[index], deviation);
                }
            }
        }
        for (unsigned index = 0; index < std::size(variants); ++index) {
            std::printf("Resonance %.2f %s over the grid %+.2f..%+.2f dB\n", resonance, variants[index].name,
                        low[index], high[index]);
            spike = std::fmax(spike, high[index]);
            compression = std::fmin(compression, low[index]);
        }
    }
    std::printf("Grid spike %+.2f dB, compression %+.2f dB\n", spike, compression);
    assert(spike <= grid_spike_limit_db && compression >= grid_compression_limit_db);
}

SLATE_TEST(cross_engine_drive_and_vca_report) {
    const float cutoff = cutoff_for_hz(nominal_cutoff_hz);
    const double min_bound_db = db(drive_minimum_magnitude_ratio);
    const double max_bound_db = db(drive_maximum_magnitude_ratio);
    struct Case {
        const char* name;
        SynthesisFilterRequest request;
        std::vector<float> input;
        float amp_gain;
        unsigned start;
    };
    std::vector<float> pluck_input = sawtooth(220.0f, 0.50f);
    for (unsigned i = 0; i < pluck_input.size(); ++i)
        pluck_input[i] *= static_cast<float>(std::exp(-static_cast<double>(i) / (0.06 * audio_native_rate_hz)));
    const Case cases[] = {
        {"Quiet tri    CL12", {cutoff, 0.20f, CharacterFilterType::clean12, false}, triangle(130.8f, 0.08f), 1.0f, settle_frames},
        {"Narrow pulse LD24", {cutoff, 0.75f, CharacterFilterType::ladder24, true}, narrow_pulse(130.8f, 0.25f), 1.0f, settle_frames},
        {"Nominal saw  MS20", {cutoff, 0.75f, CharacterFilterType::ms20, false}, sawtooth(130.8f, 0.25f), 1.0f, settle_frames},
        {"Accented Acid DI ", {cutoff, 0.75f, CharacterFilterType::diode18, true}, sawtooth(110.0f, 0.25f), 1.78f, settle_frames},
        {"WT bass DI18 OFF ", {cutoff, 0.75f, CharacterFilterType::diode18, false}, bass_wavetable(130.8f, 0.25f), 1.0f, settle_frames},
        {"Short pluck LD24 ", {cutoff, 0.75f, CharacterFilterType::ladder24, true}, pluck_input, 1.0f, 0},
    };
    std::printf("Paired 0%% -> 100%% Drive (Drive stage vs post-VCA stage):\n");
    for (const auto& entry : cases) {
        const auto drv0 = render_drive_stage(entry.request, 0.0f, entry.input);
        const auto drv1 = render_drive_stage(entry.request, 1.0f, entry.input);
        const auto vca0 = render_vca_stage(drv0, entry.amp_gain);
        const auto vca1 = render_vca_stage(drv1, entry.amp_gain);
        const double drv_drms = db(rms_of(drv1, entry.start) / rms_of(drv0, entry.start));
        const double drv_dpk = db(peak_of(drv1, entry.start) / peak_of(drv0, entry.start));
        const double vca_drms = db(rms_of(vca1, entry.start) / rms_of(vca0, entry.start));
        const double vca_pk0 = peak_of(vca0, entry.start);
        const double vca_pk1 = peak_of(vca1, entry.start);
        std::printf("  %s | Drive dRMS %+5.2f dPk %+5.2f | VCA dRMS %+5.2f pk0=%.3f pk1=%.3f\n",
                    entry.name, drv_drms, drv_dpk, vca_drms, vca_pk0, vca_pk1);
        assert(drv_drms >= min_bound_db - 0.05 && drv_drms <= max_bound_db + 0.05);
        assert(drv_dpk >= min_bound_db - 0.05 && drv_dpk <= max_bound_db + 0.05);
        assert(vca_pk0 <= amplifier_saturation_ceiling + 1e-6 && vca_pk1 <= amplifier_saturation_ceiling + 1e-6);
    }
}

SLATE_TEST(oscillation_is_equal_across_types) {
    for (float cutoff_hz : cutoffs_hz) {
        const float cutoff = cutoff_for_hz(cutoff_hz);
        double nominal_spread = 0, cutoff_spread = 0;
        for (float drive : drive_amounts) {
            double low = INFINITY, high = -INFINITY;
            for (const auto& variant : variants) {
                const double level = oscillation_db(variant, cutoff, 1.0f, drive);
                assert(level > oscillation_floor_dbfs);
                low = std::fmin(low, level);
                high = std::fmax(high, level);
            }
            std::printf("Oscillation %5.0f Hz Drive %3.0f%%: %.1f..%.1f dBFS\n", cutoff_hz, drive * 100.0f, low, high);
            (cutoff_hz == nominal_cutoff_hz ? nominal_spread : cutoff_spread) =
                std::fmax(cutoff_hz == nominal_cutoff_hz ? nominal_spread : cutoff_spread, high - low);
        }
        assert(cutoff_hz != nominal_cutoff_hz || nominal_spread <= oscillation_spread_limit_db);
        assert(cutoff_hz == nominal_cutoff_hz || cutoff_spread <= oscillation_cutoff_spread_limit_db);
    }
}

SLATE_TEST(oscillation_exists_near_full_resonance) {
    const float cutoff = cutoff_for_hz(nominal_cutoff_hz);
    for (const auto& variant : variants)
        for (float resonance : {oscillation_resonance_floor, oscillation_resonance_ceiling})
            for (float drive : drive_amounts)
                assert(oscillation_db(variant, cutoff, resonance, drive) > oscillation_floor_dbfs);
}
}
