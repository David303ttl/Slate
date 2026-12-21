/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "shared_pitch.h"
#include <cstring>
#include "scales.h"

namespace {
constexpr uint8_t pitch_class_count = slate::midi_keys_per_octave;
constexpr int32_t scientific_octave_offset = 1;
/* One correctly rounded octave, 440 * 2^(semitone/12). Multiplication by
 * powers of two preserves the reference rounding throughout MIDI 0..127. */
constexpr float pitch_class_reference_hz[slate::midi_keys_per_octave] = {
    440.0f, 466.163757f, 493.883301f, 523.25116f, 554.365234f, 587.329529f,
    622.253967f, 659.255127f, 698.456482f, 739.988831f, 783.990845f, 830.609375f
};
constexpr float octave_frequency_multiplier = 2.0f;
constexpr float inverse_octave_frequency_multiplier = 0.5f;
constexpr size_t midi_key_count = static_cast<size_t>(slate::midi_key_max) + 1;
struct PitchFrequencyTable { float hertz[midi_key_count]; };
constexpr PitchFrequencyTable make_pitch_frequency_table() {
    PitchFrequencyTable table{};
    for (size_t key = 0; key < midi_key_count; ++key) {
        const int32_t offset = static_cast<int32_t>(key) - slate::midi_reference_key;
        int32_t octave = offset / slate::midi_keys_per_octave;
        int32_t semitone = offset % slate::midi_keys_per_octave;
        if (semitone < 0) { semitone += slate::midi_keys_per_octave; --octave; }
        float frequency = pitch_class_reference_hz[semitone];
        while (octave > 0) { frequency *= octave_frequency_multiplier; --octave; }
        while (octave < 0) { frequency *= inverse_octave_frequency_multiplier; ++octave; }
        table.hertz[key] = frequency;
    }
    return table;
}
constexpr PitchFrequencyTable pitch_frequency_table = make_pitch_frequency_table();
constexpr uint8_t scientific_pitch_name_column_count = 3;
constexpr size_t scientific_pitch_natural_name_characters = 1;
constexpr size_t scientific_pitch_sharp_name_characters = 2;
constexpr char scientific_pitch_names[pitch_class_count][scientific_pitch_name_column_count] = {
    {'C', '\0', '\0'}, {'C', '#', '\0'}, {'D', '\0', '\0'}, {'D', '#', '\0'},
    {'E', '\0', '\0'}, {'F', '\0', '\0'}, {'F', '#', '\0'}, {'G', '\0', '\0'},
    {'G', '#', '\0'}, {'A', '\0', '\0'}, {'A', '#', '\0'}, {'B', '\0', '\0'}
};

constexpr uint8_t no_scale_member = UINT8_MAX;

bool scale_member(uint16_t mask, uint8_t relative_pitch_class) {
    return (mask & (UINT16_C(1) << relative_pitch_class)) != 0;
}

void build_quantization(uint8_t* quantized, size_t key_count, uint8_t root, uint16_t mask) {
    uint8_t relative = static_cast<uint8_t>((pitch_class_count - root) % pitch_class_count);
    uint8_t lower = no_scale_member;
    for (size_t key = 0; key < key_count; ++key) {
        if (scale_member(mask, relative)) lower = static_cast<uint8_t>(key);
        quantized[key] = lower;
        if (++relative == pitch_class_count) relative = 0;
    }
    uint8_t upper = no_scale_member;
    for (size_t index = key_count; index-- > 0;) {
        relative = relative == 0 ? pitch_class_count - 1 : static_cast<uint8_t>(relative - 1);
        const auto key = static_cast<uint8_t>(index);
        if (scale_member(mask, relative)) upper = key;
        const uint8_t below = quantized[index];
        quantized[index] = below == no_scale_member ? upper :
                           upper == no_scale_member || key - below <= upper - key ? below : upper;
    }
}

bool valid_shape(slate::PitchShape shape) {
    return shape.scale_root < pitch_class_count && shape.scale < slate::scale_count;
}
}

void slate::SharedPitchService::initialize() {
    for (uint8_t timbre = 0; timbre < shared_pitch_timbre_count; ++timbre)
        (void)set_shape(timbre, PitchShape{});
}

bool slate::SharedPitchService::set_shape(uint8_t timbre_id, PitchShape shape) {
    if (timbre_id >= shared_pitch_timbre_count || !valid_shape(shape)) return false;
    shapes_[timbre_id] = shape;
    build_quantization(quantized_[timbre_id], key_count, shape.scale_root, scale_pitch_class_masks[shape.scale]);
    return true;
}

slate::PitchShape slate::SharedPitchService::shape(uint8_t timbre_id) const {
    return timbre_id < shared_pitch_timbre_count ? shapes_[timbre_id] : PitchShape{};
}

bool slate::SharedPitchService::resolve(uint8_t timbre_id, int32_t key, ResolvedPitch& result) const {
    if (timbre_id >= shared_pitch_timbre_count) return false;
    const auto& shape = shapes_[timbre_id];
    const int64_t shifted = static_cast<int64_t>(key) +
        static_cast<int32_t>(shape.transpose_octaves) * midi_keys_per_octave + shape.transpose_semitones;
    const uint8_t bounded = shifted < midi_key_min ? midi_key_min :
                            shifted > midi_key_max ? midi_key_max : static_cast<uint8_t>(shifted);
    result = from_key(quantized_[timbre_id][bounded]);
    return true;
}

slate::ResolvedPitch slate::SharedPitchService::from_key(uint8_t key) {
    if (key > midi_key_max) key = midi_key_max;
    const float normalized = key_norm(key);
    return {key, {}, pitch_frequency_table.hertz[key], normalized};
}

float slate::SharedPitchService::key_norm(uint8_t key) {
    return midi_key_norm(key);
}

bool slate::SharedPitchService::write_scientific_name(uint8_t key, char* output, size_t capacity) {
    constexpr size_t maximum_name_characters = 4;
    constexpr size_t maximum_name_bytes = maximum_name_characters + 1;
    if (output == nullptr || capacity < maximum_name_bytes || key > midi_key_max) return false;
    const uint8_t pitch_class = static_cast<uint8_t>(key % pitch_class_count);
    const int32_t octave = static_cast<int32_t>(key / pitch_class_count) - scientific_octave_offset;
    const char* pitch_name = scientific_pitch_names[pitch_class];
    size_t name_length = pitch_name[1] == '\0' ? scientific_pitch_natural_name_characters
                                                : scientific_pitch_sharp_name_characters;
    std::memcpy(output, pitch_name, name_length);
    if (octave < 0) {
        output[name_length++] = '-';
        output[name_length++] = '1';
    } else {
        output[name_length++] = static_cast<char>('0' + octave);
    }
    output[name_length] = '\0';
    return true;
}
