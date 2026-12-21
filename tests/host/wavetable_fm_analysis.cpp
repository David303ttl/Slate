/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
// Production FM row-hint render against binary64 references; prints one CSV row per case.
#include "wavetable_assets.h"
#include "wavetable_source.h"
#include "wavetable_view_file.h"
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using namespace slate;
using Complex = std::complex<double>;

constexpr double pi = 3.141592653589793238462643;
constexpr double native_rate_hz = 48000.0;
constexpr double phase_units_per_cycle = 4294967296.0;
constexpr double pcm_full_scale = 32768.0;
// Two-lane mix gain (expected / 4 in the source tests).
constexpr double production_mix_gain = 0.25;
constexpr uint32_t oversampling = 16;
constexpr uint32_t window_frames = 4096;
constexpr uint32_t warmup_blocks = 32;
constexpr uint32_t analysis_blocks = window_frames / SLATE_AUDIO_BLOCK_FRAMES;
constexpr uint32_t total_blocks = warmup_blocks + analysis_blocks;
constexpr uint32_t window_start_frame = warmup_blocks * SLATE_AUDIO_BLOCK_FRAMES;
constexpr uint32_t high_window_start = window_start_frame * oversampling;
constexpr uint32_t nyquist_bin = window_frames / 2;
// 12 kHz on the native 11.72 Hz grid.
constexpr uint32_t high_band_bin = window_frames / 4;
constexpr uint32_t ideal_table_points = 16384;

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "wavetable_fm_analysis: %s\n", message);
        std::exit(1);
    }
}

double wrap_cycle(double phase) { return phase - std::floor(phase); }

// Stored cycle of an absolute row; 1-based frame, as the source selects it.
double code_at(const uint8_t* cycle, uint32_t index) {
    const auto raw = static_cast<uint16_t>(cycle[2 * index] | (cycle[2 * index + 1] << 8));
    return static_cast<int16_t>(raw) / pcm_full_scale;
}

double linear_cycle(const uint8_t* cycle, uint32_t samples, double phase) {
    const double position = phase * samples;
    const auto index = static_cast<uint32_t>(position);
    const double fraction = position - index;
    return (1 - fraction) * code_at(cycle, index % samples) +
        fraction * code_at(cycle, (index + 1) % samples);
}

std::vector<double> trigonometric_table(const uint8_t* cycle, uint32_t samples) {
    const uint32_t harmonics = samples / 2;
    std::vector<Complex> coefficients(harmonics + 1);
    for (uint32_t k = 0; k <= harmonics; ++k) {
        Complex sum = 0;
        for (uint32_t n = 0; n < samples; ++n) {
            const double angle = -2 * pi * k * n / samples;
            sum += code_at(cycle, n) * Complex(std::cos(angle), std::sin(angle));
        }
        coefficients[k] = sum / static_cast<double>(samples);
    }
    std::vector<double> table(ideal_table_points);
    for (uint32_t point = 0; point < ideal_table_points; ++point) {
        const double phase = static_cast<double>(point) / ideal_table_points;
        double value = coefficients[0].real();
        for (uint32_t k = 1; k <= harmonics; ++k) {
            const double weight = k == harmonics ? 1.0 : 2.0;
            const double angle = 2 * pi * k * phase;
            value += weight * (coefficients[k] * Complex(std::cos(angle), std::sin(angle))).real();
        }
        table[point] = value;
    }
    return table;
}

double table_lookup(const std::vector<double>& table, double phase) {
    const double position = phase * ideal_table_points;
    const auto index = static_cast<uint32_t>(position);
    const double fraction = position - index;
    return (1 - fraction) * table[index % ideal_table_points] +
        fraction * table[(index + 1) % ideal_table_points];
}

// FM with `factor` steps per native sample.
template <typename Carrier, typename Modulator>
void fm_reference(uint32_t factor, double base_cycles, double modulator_cycles, double index, Carrier carrier,
                  Modulator modulator, std::vector<double>& out) {
    const uint32_t block_frames = SLATE_AUDIO_BLOCK_FRAMES * factor;
    out.assign(total_blocks * block_frames, 0.0);
    const double step = 1.0 / factor;
    double carrier_phase = 0;
    double modulator_phase = 0;
    for (uint32_t j = 0; j < out.size(); ++j) {
        const uint32_t block = j / block_frames;
        const double m = modulator(block, modulator_phase);
        out[j] = production_mix_gain * carrier(block, carrier_phase);
        const double native_cycles = base_cycles + index * modulator_cycles * m;
        carrier_phase = wrap_cycle(carrier_phase + native_cycles * step);
        modulator_phase = wrap_cycle(modulator_phase + modulator_cycles * step);
    }
}

void fft(std::vector<Complex>& data) {
    const size_t size = data.size();
    for (size_t i = 1, j = 0; i < size; ++i) {
        size_t bit = size >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[i], data[j]);
    }
    for (size_t length = 2; length <= size; length <<= 1) {
        const double angle = -2 * pi / static_cast<double>(length);
        const Complex step(std::cos(angle), std::sin(angle));
        for (size_t start = 0; start < size; start += length) {
            Complex twiddle = 1;
            for (size_t k = 0; k < length / 2; ++k) {
                const Complex lower = data[start + k];
                const Complex upper = data[start + k + length / 2] * twiddle;
                data[start + k] = lower + upper;
                data[start + k + length / 2] = lower - upper;
                twiddle *= step;
            }
        }
    }
}

std::vector<Complex> windowed_spectrum(const double* samples, size_t count, double scale) {
    std::vector<Complex> data(count);
    for (size_t n = 0; n < count; ++n) {
        const double window = 0.5 - 0.5 * std::cos(2 * pi * static_cast<double>(n) / count);
        data[n] = window * samples[n];
    }
    fft(data);
    std::vector<Complex> bins(count / 2 + 1);
    for (size_t k = 0; k < bins.size(); ++k) bins[k] = data[k] * scale;
    return bins;
}

double band_power(const std::vector<Complex>& bins, uint32_t first) {
    double sum = 0;
    for (uint32_t k = first; k <= nyquist_bin; ++k) sum += std::norm(bins[k]);
    return sum;
}

double band_difference_power(const std::vector<Complex>& a, const std::vector<Complex>& b, uint32_t first) {
    double sum = 0;
    for (uint32_t k = first; k <= nyquist_bin; ++k) sum += std::norm(a[k] - b[k]);
    return sum;
}

double decibels(double ratio) { return 10 * std::log10(ratio); }

struct Rendered {
    std::vector<float> samples;
    std::vector<uint8_t> carrier_level;
    std::vector<uint8_t> modulator_level;
};

// OSC1 at unit level, OSC2 at zero level (FM only).
Rendered render_production(const WavetableBank& bank, uint32_t increment, double index,
                           bool peak) {
    WavetableSourceValues values{};
    values.oscillators[0].bank = bank;
    values.oscillators[0].level = 1;
    values.oscillators[1].bank = bank;
    values.oscillators[1].level = 0;
    values.fm_depth = static_cast<float>(index);
    WavetableSource source;
    WavetableSourceScratch scratch{};
    source.restart_phase(values);
    Rendered rendered;
    rendered.samples.resize(total_blocks * SLATE_AUDIO_BLOCK_FRAMES);
    for (uint32_t block = 0; block < total_blocks; ++block) {
        WavetableRowHint hint{};
        hint.increment[0] = peak ? fm_peak_increment(increment, increment, static_cast<float>(index)) : increment;
        hint.increment[1] = increment;
        hint.sub = increment;
        hint.decide = true;
        const WavetablePhaseFrame pitch{{increment, increment, increment}};
        require(source.begin_block(values, true, {}, hint), "source admits the block");
        require(source.render(&pitch, rendered.samples.data() + block * SLATE_AUDIO_BLOCK_FRAMES,
                              SLATE_AUDIO_BLOCK_FRAMES, 0, true, scratch, nullptr, hint), "source renders");
        rendered.carrier_level.push_back(source.committed_row(wavetable_oscillator_1));
        rendered.modulator_level.push_back(source.committed_row(wavetable_oscillator_2));
    }
    return rendered;
}

}  // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: wavetable_fm_analysis <cycle views>");
    const test::ViewFile file(argv[1]);
    require(file.complete, "view file readable");
    constexpr double pitches_hz[] = {110.0, 440.0, 1760.0};
    constexpr double indices[] = {0, 1, 3, 6, 8, -6};

    std::printf("bank,frame,hz,index,hint,row_carrier,row_modulator,gain,true_hf_pct,produced_hf_pct,"
                "row_deficit_hf_pct,alias_hf_pct,native_model_hf_pct,impl_hf_pct,alias_pct,native_model_pct,"
                "impl_pct,error_hf_pct,error_pct,level_vs_true_db,level_vs_row_db\n");
    for (const WavetableBank& bank : file.views) {
        require(bank.frames == 1, "one cycle per view");
        const std::vector<double> ideal_table = trigonometric_table(
            bank.row_pcm(bank.start_level), bank.row_samples(bank.start_level));
        for (const double hz : pitches_hz) {
            const auto increment = static_cast<uint32_t>(std::lround(hz / native_rate_hz * phase_units_per_cycle));
            const double base_cycles = increment / phase_units_per_cycle;
            for (const double index : indices) {
                for (const bool peak : {false, true}) {
                    const Rendered rendered = render_production(bank, increment, index, peak);
                    const auto carrier_row = [&](uint32_t block) { return rendered.carrier_level[block]; };
                    const auto modulator_row = [&](uint32_t block) { return rendered.modulator_level[block]; };
                    const auto row_value = [&](uint8_t level, double phase) {
                        return linear_cycle(bank.row_pcm(level), bank.row_samples(level), phase);
                    };
                    const auto true_value = [&](uint32_t, double phase) { return table_lookup(ideal_table, phase); };

                    std::vector<double> truth, row, native;
                    fm_reference(oversampling, base_cycles, base_cycles, index, true_value, true_value, truth);
                    fm_reference(oversampling, base_cycles, base_cycles, index,
                        [&](uint32_t block, double phase) { return row_value(carrier_row(block), phase); },
                        [&](uint32_t block, double phase) { return row_value(modulator_row(block), phase); }, row);
                    fm_reference(1, base_cycles, base_cycles, index,
                        [&](uint32_t block, double phase) { return row_value(carrier_row(block), phase); },
                        [&](uint32_t block, double phase) { return row_value(modulator_row(block), phase); }, native);

                    std::vector<double> produced(window_frames), sampled(window_frames), native_window(window_frames);
                    for (uint32_t n = 0; n < window_frames; ++n) {
                        produced[n] = rendered.samples[window_start_frame + n];
                        sampled[n] = row[high_window_start + n * oversampling];
                        native_window[n] = native[window_start_frame + n];
                    }
                    const auto produced_bins = windowed_spectrum(produced.data(), window_frames, 1.0);
                    const auto sampled_bins = windowed_spectrum(sampled.data(), window_frames, 1.0);
                    const auto native_bins = windowed_spectrum(native_window.data(), window_frames, 1.0);
                    const auto row_bins = windowed_spectrum(row.data() + high_window_start,
                        window_frames * oversampling, 1.0 / oversampling);
                    const auto truth_bins = windowed_spectrum(truth.data() + high_window_start,
                        window_frames * oversampling, 1.0 / oversampling);

                    const double produced_total = band_power(produced_bins, 0);
                    const double truth_total = band_power(truth_bins, 0);
                    Complex cross = 0;
                    for (uint32_t k = 0; k <= nyquist_bin; ++k) cross += std::conj(row_bins[k]) * produced_bins[k];
                    const double fitted_gain = cross.real() / band_power(row_bins, 0);
                    const auto percent = [&](double value) { return 100 * value; };

    std::printf("%u,%u,%.0f,%g,%s,%u,%u,%.4f,%.4g,%.4g,%.4g,%.4g,%.4g,%.4g,%.4g,%.4g,%.4g,%.4g,%.4g,%.3f,%.3f\n",
                        unsigned{bank.number}, unsigned{bank.source_frame}, hz, index, peak ? "peak" : "nominal",
                        unsigned{carrier_row(total_blocks - 1)}, unsigned{modulator_row(total_blocks - 1)},
                        fitted_gain,
                        percent(band_power(truth_bins, high_band_bin) / truth_total),
                        percent(band_power(produced_bins, high_band_bin) / produced_total),
                        percent(band_difference_power(truth_bins, row_bins, high_band_bin) / truth_total),
                        percent(band_difference_power(sampled_bins, row_bins, high_band_bin) / produced_total),
                        percent(band_difference_power(native_bins, sampled_bins, high_band_bin) / produced_total),
                        percent(band_difference_power(produced_bins, native_bins, high_band_bin) / produced_total),
                        percent(band_difference_power(sampled_bins, row_bins, 0) / produced_total),
                        percent(band_difference_power(native_bins, sampled_bins, 0) / produced_total),
                        percent(band_difference_power(produced_bins, native_bins, 0) / produced_total),
                        percent(band_difference_power(produced_bins, truth_bins, high_band_bin) / truth_total),
                        percent(band_difference_power(produced_bins, truth_bins, 0) / truth_total),
                        decibels(produced_total / truth_total), decibels(produced_total / band_power(row_bins, 0)));
                }
            }
        }
    }
    return 0;
}
