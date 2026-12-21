/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include "noise_generator.h"
#include "oscillator_waveforms.h"
#include "wavetable_frame_reader.h"

namespace {
using namespace slate;

constexpr float tolerance = 1.0e-6f;
constexpr uint32_t quarter_cycle_word = UINT32_C(1) << (oscillator_phase_word_bits - 2);
constexpr uint32_t cycle_end_word = UINT32_MAX;
constexpr uint8_t test_cycle_samples = 4;
constexpr uint8_t test_phase_shift = oscillator_phase_word_bits - 2;
constexpr uint8_t test_fraction_shift = oscillator_phase_word_bits - test_phase_shift;

SLATE_TEST(saw_word_matches_cycle_saw) {
    for (uint32_t phase : {UINT32_C(0), quarter_cycle_word, oscillator_half_cycle_phase_word,
                           oscillator_half_cycle_phase_word + quarter_cycle_word, cycle_end_word}) {
        const float expected = raw_bipolar_saw(static_cast<float>(phase) * oscillator_phase_to_cycles);
        assert(std::fabs(oscillator_saw_word(phase) - expected) < 1.0e-3f);
    }
}

/* xorshift32 (13, 17, 5) from seed 1, and the period-wide nonzero guarantee over a long prefix. */
SLATE_TEST(noise_generator_follows_xorshift32) {
    constexpr uint32_t first = 270369;
    constexpr uint32_t second = 67634689;
    constexpr uint32_t third = UINT32_C(2647435461);
    constexpr uint32_t probe_steps = UINT32_C(1) << 20;
    assert(noise_advance(1) == first && noise_advance(first) == second && noise_advance(second) == third);
    assert(noise_seed(0) == noise_fallback_seed && noise_seed(first) == first);
    uint32_t word = noise_seed(0);
    for (uint32_t step = 0; step < probe_steps; ++step) {
        word = noise_advance(word);
        assert(word != 0);
        const float sample = oscillator_saw_word(word);
        assert(sample >= oscillator_bipolar_negative && sample < oscillator_bipolar_positive);
    }
}

SLATE_TEST(frame_reader_interpolates_one_cycle) {
    const int16_t cycle[test_cycle_samples] = {0, 1000, 0, -1000};
    const auto* pcm = reinterpret_cast<const uint8_t*>(cycle);
    const auto exact = wavetable_phase_taps(quarter_cycle_word, test_phase_shift,
                                            test_fraction_shift, test_cycle_samples - 1);
    assert(exact.index == 1 && exact.next == 2 && exact.fraction == 0);
    assert(wavetable_cycle_sample(pcm, exact.index, exact.next, exact.fraction) ==
           1000 * pcm_interpolation_scale);
    const auto wrap = wavetable_phase_taps(cycle_end_word, test_phase_shift,
                                           test_fraction_shift, test_cycle_samples - 1);
    assert(wrap.index == test_cycle_samples - 1 && wrap.next == 0);
    const auto middle = wavetable_phase_taps(quarter_cycle_word + (quarter_cycle_word >> 1),
                                             test_phase_shift, test_fraction_shift,
                                             test_cycle_samples - 1);
    const int32_t halfway = wavetable_cycle_sample(pcm, middle.index, middle.next, middle.fraction);
    assert(std::abs(halfway - 500 * pcm_interpolation_scale) <= pcm_interpolation_scale);
}
}
