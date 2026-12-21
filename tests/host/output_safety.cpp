/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "output_safety.h"
#include <cassert>
#include <limits>
#include <cmath>
#include <initializer_list>

namespace slate {
struct OutputSafetyTestAccess {
    static void counters(OutputSafety& safety, OutputSafetyCounters counters) { safety.counters_ = counters; }
    static uint32_t conversion(OutputSafety& safety, uint32_t magnitude, uint32_t span) {
        return safety.guard_conversion(magnitude, span);
    }
};
}
using Access = slate::OutputSafetyTestAccess;

SLATE_TEST(conversion_codes_and_fault_counters) {
    slate::OutputSafety safety;
    safety.initialize();
    assert(safety.convert(0.0f) == SLATE_AUDIO_SILENCE);
    assert(safety.convert(1.0f) == SLATE_AUDIO_CODE_MAX);
    assert(safety.convert(-1.0f) == 0);

    const float positive_half_code =
        slate::output_rounding_offset / static_cast<float>(slate::output_positive_code_span);
    const float negative_half_code =
        -slate::output_rounding_offset / static_cast<float>(slate::output_negative_code_span);
    assert(safety.convert(positive_half_code) == SLATE_AUDIO_SILENCE + 1);
    assert(safety.convert(negative_half_code) == SLATE_AUDIO_SILENCE - 1);

    assert(safety.convert(2.0f) == SLATE_AUDIO_CODE_MAX);
    assert(safety.convert(-2.0f) == 0);
    assert(safety.convert(std::numeric_limits<float>::quiet_NaN()) == SLATE_AUDIO_SILENCE);
    assert(safety.convert(std::numeric_limits<float>::infinity()) == SLATE_AUDIO_SILENCE);
    assert(safety.convert(-std::numeric_limits<float>::infinity()) == SLATE_AUDIO_SILENCE);
    const auto counters = safety.counters();
    assert(counters.clipped_samples == 2);
    assert(counters.non_finite_samples == 3);
    assert(counters.conversion_saturations == 0);
}

SLATE_TEST(half_scale_codes_and_clipping) {
    slate::OutputSafety safety;
    safety.initialize();
    assert(safety.convert(-0.0f) == SLATE_AUDIO_SILENCE);
    assert(safety.convert(.5f) == 196607);
    assert(safety.convert(-.5f) == 65535);
    assert(safety.convert(.25f) == 163839);
    assert(safety.convert(-.25f) == 98303);
    assert(safety.convert(std::nextafter(1.0f, 2.0f)) == SLATE_AUDIO_CODE_MAX);
    assert(safety.convert(std::nextafter(-1.0f, -2.0f)) == 0);
    assert(safety.convert(std::numeric_limits<float>::max()) == SLATE_AUDIO_CODE_MAX);
    assert(safety.convert(-std::numeric_limits<float>::max()) == 0);
    assert(safety.counters().clipped_samples == 4);
    assert(safety.counters().non_finite_samples == 0 && safety.counters().conversion_saturations == 0);
}

SLATE_TEST(counters_saturate_at_maximum) {
    slate::OutputSafety safety;
    safety.initialize();
    Access::counters(safety, {UINT32_MAX - 1, 17, 29});
    for (unsigned i = 0; i < 4; ++i) assert(safety.convert(2) == SLATE_AUDIO_CODE_MAX);
    assert(safety.counters().clipped_samples == UINT32_MAX &&
        safety.counters().non_finite_samples == 17 && safety.counters().conversion_saturations == 29);
    Access::counters(safety, {13, UINT32_MAX - 1, 29});
    for (const float fault : {std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()})
        assert(safety.convert(fault) == SLATE_AUDIO_SILENCE);
    assert(safety.counters().clipped_samples == 13 &&
        safety.counters().non_finite_samples == UINT32_MAX && safety.counters().conversion_saturations == 29);
    Access::counters(safety, {13, 17, UINT32_MAX - 1});
    // Guarded finite samples cannot invoke the defensive integer clamp. Exercise
    // that same private operation directly, with no duplicate conversion path.
    for (const uint32_t span : {slate::output_negative_code_span, slate::output_positive_code_span}) {
        assert(Access::conversion(safety, span, span) == span);
        assert(Access::conversion(safety, span + 1, span) == span);
        assert(Access::conversion(safety, UINT32_MAX, span) == span);
    }
    assert(safety.counters().clipped_samples == 13 && safety.counters().non_finite_samples == 17 &&
        safety.counters().conversion_saturations == UINT32_MAX);
}

SLATE_TEST(mono_conversion_doubles_separate_counters) {
    for (const float sample : {0.0f, -0.0f, .25f, -.5f, 1.0f, -1.0f, 2.0f, -2.0f,
            std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity()}) {
        for (const uint32_t initial : {0u, UINT32_MAX - 1}) {
            slate::OutputSafety separate, mono;
            Access::counters(separate, {initial, initial, initial});
            Access::counters(mono, {initial, initial, initial});
            const auto expected = separate.convert(sample);
            const auto actual = mono.convert_mono(sample);
            assert(actual == expected);
            const auto a = separate.counters(), b = mono.counters();
            const auto doubled = [](uint32_t value) { return value > UINT32_MAX / 2 ? UINT32_MAX : value * 2; };
            assert(b.clipped_samples == slate_saturating_add(initial, doubled(a.clipped_samples - initial)));
            assert(b.non_finite_samples == slate_saturating_add(initial, doubled(a.non_finite_samples - initial)));
            assert(b.conversion_saturations == slate_saturating_add(initial, doubled(a.conversion_saturations - initial)));
        }
    }
}
