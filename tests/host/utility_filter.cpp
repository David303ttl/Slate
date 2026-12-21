/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "utility_filter.h"
#include "filter_frequency.h"
#include <cassert>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <utility>

namespace {
using namespace slate;
constexpr uint16_t block = SLATE_AUDIO_BLOCK_FRAMES;
constexpr double pi = 3.14159265358979323846;
SLATE_TEST(bypass_and_split_transition) {
    using SampleBlock = float[block];
    UtilityFilterPrepared open{}, band{};
    assert(open.prepare({0, 1}) && open.bypass());
    assert(band.prepare({0.45f, 0.65f}) && !band.bypass());
    UtilityFilter whole, split;
    assert(whole.initialize(open) && split.initialize(open));
    assert(whole.bypassed() && split.bypassed());
    SampleBlock original, a, b;
    for (uint16_t i = 0; i < block; ++i) original[i] = std::sin(i * 0.1f);
    assert(whole.render(original, a, block));
    assert(std::memcmp(original, a, sizeof(a)) == 0);
    for (const auto* target : {&band, &open}) {
        assert(whole.begin_block(*target) && split.begin_block(*target));
        assert(whole.transitioning() && split.transitioning());
        assert(!whole.bypassed() && !split.bypassed());
        assert(whole.render(original, a, block));
        assert(split.render(original, b, 7) && split.render(original + 7, b + 7, block - 7));
        assert(std::memcmp(a, b, sizeof(a)) == 0);
        assert(!whole.transitioning() && !split.transitioning());
    }
    assert(whole.bypassed() && split.bypassed());
    assert(a[block - 1] == original[block - 1]);
    assert(whole.render(original, a, block) && std::memcmp(original, a, sizeof(a)) == 0);
}
SLATE_TEST(reversed_transition_with_dry_tail) {
    constexpr uint16_t rise_frames = 11;
    constexpr uint16_t split_frame = 7;
    UtilityFilterPrepared open{}, band{};
    assert(open.prepare({0, 1}) && band.prepare({0.45f, 0.65f}));
    UtilityFilter filter, split, wet;
    assert(filter.initialize(open) && split.initialize(open) && wet.initialize(band));
    assert(filter.begin_block(band) && split.begin_block(band));
    float dry[block], output[block], split_output[block], wet_output[block];
    for (uint16_t frame = 0; frame < block; ++frame) dry[frame] = std::sin(frame * 0.17f);
    assert(filter.render(dry, output, rise_frames));
    assert(split.render(dry, output, rise_frames));
    assert(wet.render(dry, wet_output, rise_frames));
    assert(filter.transitioning() && split.transitioning());

    assert(filter.begin_block(open) && split.begin_block(open));
    std::memcpy(split_output, dry, sizeof(dry));
    assert(filter.render(dry, output, block));
    assert(split.render(split_output, split_output, split_frame));
    assert(split.render(split_output + split_frame, split_output + split_frame, block - split_frame));
    assert(std::memcmp(output, split_output, sizeof(output)) == 0);
    assert(wet.render(dry, wet_output, rise_frames));
    for (uint16_t frame = 0; frame < block; ++frame) {
        const float expected = frame + 1 < rise_frames
            ? dry[frame] + (wet_output[frame] - dry[frame]) *
                (static_cast<float>(rise_frames - frame - 1) / utility_transition_frames)
            : dry[frame];
        assert(output[frame] == expected);
    }
    assert(!filter.transitioning() && !split.transitioning());

    UtilityFilter fresh;
    assert(fresh.initialize(open) && fresh.begin_block(band) && filter.begin_block(band));
    assert(fresh.render(dry, split_output, block) && filter.render(dry, output, block));
    assert(std::memcmp(output, split_output, sizeof(output)) == 0);
}
SLATE_TEST(broadband_response) {
    // A periodic broadband input lets the complex DFT ratio reject startup and window leakage.
    constexpr unsigned size = 8192;
    float dry[size], wet[size];
    uint32_t noise = 0x6D2B79F5;
    for (float& sample : dry) {
        noise ^= noise << 13;
        noise ^= noise >> 17;
        noise ^= noise << 5;
        sample = static_cast<float>(noise >> 8) / 16777216.0f - 0.5f;
    }
    constexpr struct { float base, width; } cases[] = {
        {500, 500}, {500, 1000}, {500, 2000}, {1000, 1000}, {20, 20}, {500, 18400}, {18880, 20},
    };
    constexpr auto base_id = SLATE_PARAMETER_FILTER_UTILITY_BASE;
    constexpr auto width_id = SLATE_PARAMETER_FILTER_UTILITY_WIDTH;
    for (const auto& setting : cases) {
        UtilityFilterRequest request{};
        assert(slate_parameter_from_physical(base_id, setting.base, &request.base));
        assert(slate_parameter_from_physical(width_id, setting.width, &request.width));
        UtilityFilterPrepared band{};
        assert(band.constrain(request));
        UtilityFilter filter;
        assert(band.prepare(request) && !band.bypass() && filter.initialize(band));
        const double ceiling = 18900;
        float base_hz = 0, width_hz = 0;
        assert(slate_parameter_to_physical(base_id, request.base, &base_hz));
        assert(slate_parameter_to_physical(width_id, request.width, &width_hz));
        assert(std::fabs(base_hz - setting.base) < 0.05f && std::fabs(width_hz - setting.width) < 0.05f);
        const double lower = base_hz;
        const double upper = static_cast<double>(base_hz + width_hz);
        const double hp_warp = std::tan(pi * lower / audio_native_rate_hz);
        const double lp_warp = std::tan(pi * upper / audio_native_rate_hz);
        const auto check_edge = [](const FilterCoefficients& coefficients, double expected) {
            const double g = static_cast<double>(coefficients.a2) / coefficients.a1;
            assert(std::fabs(g / expected - 1) <= 3e-5);
        };
        check_edge(band.highpass(), hp_warp);
        check_edge(band.lowpass(), lp_warp);
        for (unsigned pass = 0; pass < 2; ++pass)
            for (unsigned offset = 0; offset < size; offset += block)
                assert(filter.render(dry + offset, wet + offset, block));
        double max_error = 0;
        for (double hz : {90.0, 250.0, 500.0, 750.0, 1000.0, 1500.0, 2000.0,
                          2500.0, 4500.0, 9000.0, ceiling, 0.49 * audio_native_rate_hz}) {
            const double step = 2 * pi * std::round(hz * size / audio_native_rate_hz) / size;
            std::complex<double> x{}, y{};
            for (unsigned i = 0; i < size; ++i) {
                const auto basis = std::polar(1.0, -step * i);
                x += static_cast<double>(dry[i]) * basis;
                y += static_cast<double>(wet[i]) * basis;
            }
            assert(std::abs(x) > 1);
            const double hz_warp = std::tan(step / 2);
            const double hp_ratio = hz_warp / hp_warp;
            const double lp_ratio = hz_warp / lp_warp;
            const auto denominator = [](double ratio) {
                return std::complex<double>{1 - ratio * ratio, std::sqrt(2.0) * ratio};
            };
            const auto expected = -hp_ratio * hp_ratio /
                (denominator(hp_ratio) * denominator(lp_ratio));
            max_error = std::fmax(max_error, std::abs(y / x - expected));
        }
        std::printf("Utility BASE %.0f WIDTH %.0f: HP %.0f LP %.0f, max complex response error %.6g\n",
                    setting.base, setting.width, lower, upper, max_error);
        assert(max_error < 0.004 && filter.faults() == 0);
    }
}
SLATE_TEST(faults) {
    UtilityFilterPrepared band{};
    assert(band.prepare({0.5f, 2.0f/3}));
    UtilityFilter filter;
    assert(filter.initialize(band));
    float signal[] = {NAN, 1, INFINITY, 1};
    assert(filter.render(signal, signal, 4));
    assert(signal[0] == 0 && signal[2] == 0 && signal[1] == signal[3] && filter.faults() == 2);
}
SLATE_TEST(readout_guard) {
    UtilityFilterPrepared band;
    assert(band.prepare({0, 0}));
    UtilityFilter filter;
    assert(filter.initialize(band));
    FilterHistory highpass, lowpass;
    for (unsigned frame = 0; frame < 4096; ++frame) {
        const float input = frame < 4095 ? filter_source_input_limit : -filter_source_input_limit;
        const float high = highpass.advance<true>(input, band.highpass());
        const float expected = lowpass.advance(high, band.lowpass());
        float output = input;
        assert(filter.render(&output, &output, 1) && output == expected);
        if (frame == 4095) {
            assert(std::fabs(high) > filter_source_input_limit);
            assert(std::fabs(highpass.band) < 1 && std::fabs(highpass.band) > 0);
        }
    }
    assert(filter.faults() == 0);
    float signal[] = {1, 2 * utility_highpass_output_limit, 1};
    const float expected = lowpass.advance(highpass.advance<true>(signal[0], band.highpass()), band.lowpass());
    assert(filter.render(signal, signal, 3) && filter.faults() == 1);
    assert(signal[0] == expected && signal[1] == 0);
    UtilityFilter fresh;
    assert(fresh.initialize(band));
    float recovery = 1;
    assert(fresh.render(&recovery, &recovery, 1) && signal[2] == recovery);
}
SLATE_TEST(coupled_frequency_boundaries) {
    for (unsigned base = 0; base <= 256; ++base) for (unsigned width = 0; width <= 256; ++width) {
        UtilityFilterPrepared prepared{};
        UtilityFilterRequest request{base / 256.0f, width / 256.0f};
        assert(prepared.constrain(request));
        const auto resolved = request;
        assert(prepared.constrain(request));
        assert(request.base == resolved.base && request.width == resolved.width);
        assert(prepared.prepare(request));
        assert(prepared.bypass() == (base == 0 && width == 256));
        if (!prepared.bypass()) {
            float base_hz = 0, width_hz = 0;
            assert(slate_parameter_to_physical(SLATE_PARAMETER_FILTER_UTILITY_BASE, request.base, &base_hz));
            assert(slate_parameter_to_physical(SLATE_PARAMETER_FILTER_UTILITY_WIDTH, request.width, &width_hz));
            assert(base_hz >= 20 && width_hz >= 20 && base_hz + width_hz <= 18900);
        }
    }
    constexpr float modulated_relative_g_tolerance = 1e-5f;
    for (unsigned base = 0; base <= 256; base += 4) for (unsigned width = 0; width <= 256; width += 4) {
        const UtilityFilterRequest request{base / 256.0f, width / 256.0f};
        auto exact_request = request;
        UtilityFilterPrepared exact{}, modulated{};
        assert(exact.constrain(exact_request) && modulated.prepare_modulated(request));
        assert(modulated.matches(request) && modulated.prepare_modulated(request));
        assert(modulated.bypass() == exact.bypass());
        if (exact.bypass()) continue;
        for (const auto& pair : {std::make_pair(exact.highpass().g, modulated.highpass().g),
                                std::make_pair(exact.lowpass().g, modulated.lowpass().g)})
            assert(std::fabs(pair.first - pair.second) <= modulated_relative_g_tolerance * pair.first);
    }
    UtilityFilterPrepared prepared{};
    assert(!prepared.prepare({1, 1}));
    for (const auto request : {UtilityFilterRequest{NAN, 1}, {0, INFINITY}, {-0.01f, 1}, {0, 1.01f}}) {
        auto invalid = request;
        assert(!prepared.constrain(invalid) && !prepared.prepare(invalid));
    }
}
SLATE_TEST(sounding_control_updates) {
    UtilityFilterPrepared prepared{};
    assert(prepared.prepare({0, 1}));
    UtilityFilter filter;
    assert(filter.initialize(prepared));
    uint32_t random = 1;
    double peak = 0;
    for (unsigned index = 0; index < 8192; ++index) {
        UtilityFilterRequest request{static_cast<float>(index % 257) / 256,
                                     static_cast<float>(index % 251) / 250};
        if (index % 17 == 0) request = {0, 1};
        assert(prepared.constrain(request) && prepared.prepare(request) && filter.begin_block(prepared));
        float width_hz = 0, base_hz = 0;
        assert(slate_parameter_to_physical(SLATE_PARAMETER_FILTER_UTILITY_BASE, request.base, &base_hz));
        assert(slate_parameter_to_physical(SLATE_PARAMETER_FILTER_UTILITY_WIDTH, request.width, &width_hz));
        float signal[block];
        for (unsigned frame = 0; frame < block; ++frame) {
            random = random * 1664525u + 1013904223u;
            signal[frame] = index % 2 ? (random & 0x80000000u ? 2.0f : -2.0f) :
                static_cast<float>(2 * std::sin(2 * pi * (base_hz + width_hz) * (index * block + frame) /
                                                audio_native_rate_hz));
        }
        assert(filter.render(signal, signal, block));
        for (float sample : signal) {
            assert(std::isfinite(sample) && std::fabs(sample) <= utility_lowpass_state_limit);
            peak = std::fmax(peak, std::fabs(sample));
        }
        if (filter.faults() != 0)
            std::fprintf(stderr, "Utility fault at update %u BASE %.8g WIDTH %.8g peak %.8g\n",
                         index, base_hz, width_hz, peak);
        assert(filter.faults() == 0);
    }
    std::printf("Utility full-input live/bypass update peak %.8g, resets %u\n", peak, filter.faults());
}
}
