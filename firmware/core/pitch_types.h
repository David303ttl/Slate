/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PITCH_TYPES_H
#define SLATE_PITCH_TYPES_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace slate {
constexpr uint8_t midi_key_min = 0;
constexpr uint8_t midi_key_max = 127;
constexpr uint8_t midi_reference_key = 69;
constexpr uint8_t midi_keys_per_octave = 12;
constexpr float semitones_per_octave = static_cast<float>(midi_keys_per_octave);
constexpr float midi_reference_pitch_hz = 440.0f;
constexpr float midi_key_norm_bipolar_scale = 2.0f;
constexpr float midi_key_norm_center_offset = 1.0f;
constexpr float pitch_key_norm_minimum = -1.0f;
constexpr float pitch_key_norm_maximum = 1.0f;
constexpr float normalized_pitch_bend_minimum = -1.0f;
constexpr float normalized_pitch_bend_center = 0.0f;
constexpr float normalized_pitch_bend_maximum = 1.0f;
inline bool valid_normalized_pitch_bend(float value) {
    return std::isfinite(value) && value >= normalized_pitch_bend_minimum &&
           value <= normalized_pitch_bend_maximum;
}
constexpr uint8_t resolved_pitch_reserved_byte_count = 3;
constexpr uint8_t resolved_pitch_reserved_byte_value = 0;
constexpr float zero_reference_hz = 0.0f;
constexpr float zero_key_norm = 0.0f;
constexpr float pitch_key_norm_match_tolerance = 1.0e-5f;
constexpr size_t resolved_pitch_size_bytes = 12;
constexpr float midi_key_norm(uint8_t key) {
    return midi_key_norm_bipolar_scale * static_cast<float>(key) /
           static_cast<float>(midi_key_max) - midi_key_norm_center_offset;
}

struct ResolvedPitch {
    uint8_t key;
    uint8_t reserved[resolved_pitch_reserved_byte_count];
    float reference_hz;
    float key_norm;
};
static_assert(sizeof(ResolvedPitch) == resolved_pitch_size_bytes, "resolved pitch ABI size");
static_assert(std::is_standard_layout<ResolvedPitch>::value &&
              std::is_trivially_copyable<ResolvedPitch>::value, "resolved pitch value type");

struct PitchShape {
    int8_t transpose_octaves;
    int8_t transpose_semitones;
    uint8_t scale_root;
    uint8_t scale;
};
}
#endif
