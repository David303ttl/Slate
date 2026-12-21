/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "shared_pitch.h"
#include "pitch_math.h"
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include "parameters.h"
#include "scales.h"
#include <cmath>
#include <cstring>

namespace {
constexpr float frequency_tolerance_hz = 0.01f;

void assert_name(uint8_t key, const char* expected) {
    char output[5]{};
    assert(slate::SharedPitchService::write_scientific_name(key, output, sizeof(output)));
    assert(std::strcmp(output, expected) == 0);
}
}

SLATE_TEST(octave_ratio_accuracy) {
    constexpr double tolerance = 2.5e-7;
    for (int32_t step = -20000; step <= 20000; ++step) {
        const float octaves = static_cast<float>(step) * 0.00137f;
        const double reference = std::exp2(static_cast<double>(octaves));
        assert(std::fabs(slate::octave_ratio(octaves) / reference - 1.0) < tolerance);
    }
    assert(slate::octave_ratio(0.0f) == 1.0f && slate::octave_ratio(1.0f) == 2.0f &&
           slate::octave_ratio(-1.0f) == 0.5f);
    assert(slate::octave_ratio(-200.0f) > 0.0f && std::isfinite(slate::octave_ratio(200.0f)));
    constexpr double octave_tolerance = 2.5e-7;
    for (int32_t step = -20000; step <= 20000; ++step) {
        const float ratio = std::exp2(static_cast<float>(step) * 0.00631f);
        const double reference = std::log2(static_cast<double>(ratio));
        assert(std::fabs(slate::octave_count(ratio) - reference) <=
               octave_tolerance * std::fmax(1.0, std::fabs(reference)));
    }
    assert(slate::octave_count(1.0f) == 0.0f && slate::octave_count(2.0f) == 1.0f &&
           slate::octave_count(0.25f) == -2.0f);
    assert(std::fabs(slate::octave_count(1.0e-40f) - std::log2(1.0e-40)) < 1.0e-4);
}

SLATE_TEST(key_norm_endpoints_and_reference) {
    using namespace slate;
    assert(midi_key_norm(midi_key_min) == -1.0f);
    assert(midi_key_norm(midi_key_max) == 1.0f);
    assert(std::fabs(midi_key_norm(60) - (-7.0f / 127.0f)) < pitch_key_norm_match_tolerance);
    assert(std::fabs(midi_key_norm(midi_reference_key) - (11.0f / 127.0f)) <
           pitch_key_norm_match_tolerance);
}

SLATE_TEST(key_frequencies_follow_equal_temperament) {
    using namespace slate;
    const ResolvedPitch reference = SharedPitchService::from_key(midi_reference_key);
    assert(reference.key == midi_reference_key);
    assert(reference.reference_hz == midi_reference_pitch_hz);
    assert(reference.key_norm == midi_key_norm(midi_reference_key));
    for (uint16_t key = midi_key_min; key <= midi_key_max; ++key) {
        const double semitone_offset = static_cast<double>(static_cast<int32_t>(key) -
            midi_reference_key) / midi_keys_per_octave;
        const double expected_hz = std::exp2(semitone_offset) * midi_reference_pitch_hz;
        assert(std::fabs(SharedPitchService::from_key(static_cast<uint8_t>(key)).reference_hz -
                         expected_hz) < frequency_tolerance_hz);
    }
    assert(SharedPitchService::from_key(midi_key_min).reference_hz > 0.0f);
    assert(std::fabs(SharedPitchService::from_key(midi_key_max).reference_hz - 12543.854f) <
           frequency_tolerance_hz);
}

SLATE_TEST(scientific_names_and_buffer_bounds) {
    using namespace slate;
    assert_name(midi_key_min, "C-1");
    assert_name(60, "C4");
    assert_name(midi_key_max, "G9");
    char short_name[4]{};
    assert(!SharedPitchService::write_scientific_name(midi_key_max, short_name, sizeof(short_name)));
    assert(!SharedPitchService::write_scientific_name(midi_key_max, nullptr, 5));
}

SLATE_TEST(resolve_clamps_keys_and_timbres) {
    using namespace slate;
    SharedPitchService pitch{};
    pitch.initialize();
    ResolvedPitch resolved{};
    for (int32_t key = -1; key <= midi_key_max + 1; ++key) {
        assert(pitch.resolve(0, key, resolved));
        assert(resolved.key == (key < midi_key_min ? midi_key_min : key > midi_key_max ? midi_key_max : key));
    }
    assert(!pitch.resolve(shared_pitch_timbre_count, 60, resolved));
    assert(pitch.resolve(0, INT32_MIN, resolved) && resolved.key == midi_key_min);
    assert(pitch.resolve(0, INT32_MAX, resolved) && resolved.key == midi_key_max);
}

SLATE_TEST(pitch_shape_transposes_and_quantizes) {
    using namespace slate;
    SharedPitchService pitch{};
    pitch.initialize();
    ResolvedPitch resolved{};
    const PitchShape c_major{0, 0, 0, SLATE_PARAMETER_PITCH_SCALE_MAJOR};
    assert(pitch.set_shape(0, c_major));
    assert(pitch.resolve(0, 61, resolved) && resolved.key == 60); // Equidistant C/D tie resolves down.
    assert(pitch.resolve(1, 61, resolved) && resolved.key == 61); // Shapes are per timbre.
    assert(pitch.set_shape(0, {0, 0, 2, SLATE_PARAMETER_PITCH_SCALE_MAJOR}));
    assert(pitch.resolve(0, 61, resolved) && resolved.key == 61); // C# is the leading tone of D major.
    assert(pitch.set_shape(0, {1, 2, 0, SLATE_PARAMETER_PITCH_SCALE_CHROMATIC}));
    assert(pitch.resolve(0, 60, resolved) && resolved.key == 74);
    assert(pitch.resolve(0, 130, resolved) && resolved.key == midi_key_max); // Transpose precedes the clamp.
    assert(pitch.set_shape(0, {-1, 0, 0, SLATE_PARAMETER_PITCH_SCALE_CHROMATIC}));
    assert(pitch.resolve(0, 130, resolved) && resolved.key == 118);
    assert(!pitch.set_shape(0, {0, 0, midi_keys_per_octave, SLATE_PARAMETER_PITCH_SCALE_MAJOR}));
    assert(!pitch.set_shape(0, {0, 0, 0, scale_count}));
    assert(pitch.shape(0).transpose_octaves == -1);
}

SLATE_TEST(every_scale_root_and_transpose_matches_reference) {
    using namespace slate;
    SharedPitchService pitch{};
    pitch.initialize();
    ResolvedPitch resolved{};
    constexpr PitchShape transposes[] = {{-3, -11, 0, 0}, {0, 0, 0, 0}, {1, 2, 0, 0}, {3, 11, 0, 0}};
    for (uint8_t scale = 0; scale < scale_count; ++scale)
        for (uint8_t root = 0; root < midi_keys_per_octave; ++root) {
            uint8_t expected[midi_key_max + 1];
            for (int32_t key = midi_key_min; key <= midi_key_max; ++key) {
                int32_t best = -1;
                for (int32_t candidate = midi_key_min; candidate <= midi_key_max; ++candidate) {
                    const int32_t relative = (candidate % midi_keys_per_octave + midi_keys_per_octave - root) %
                                             midi_keys_per_octave;
                    if ((scale_pitch_class_masks[scale] & (1u << relative)) == 0) continue;
                    if (best < 0 || std::abs(candidate - key) < std::abs(best - key)) best = candidate;
                }
                expected[key] = static_cast<uint8_t>(best);
            }
            for (auto shape : transposes) {
                shape.scale_root = root;
                shape.scale = scale;
                assert(pitch.set_shape(1, shape));
                const int32_t shift = shape.transpose_octaves * midi_keys_per_octave + shape.transpose_semitones;
                for (int32_t key = -64; key <= midi_key_max + 64; ++key) {
                    const int32_t bounded = std::min<int32_t>(std::max<int32_t>(key + shift, midi_key_min),
                                                              midi_key_max);
                    assert(pitch.resolve(1, key, resolved) && resolved.key == expected[bounded]);
                }
            }
        }
    assert(SharedPitchService::from_key(UINT8_MAX).key == midi_key_max);
}
