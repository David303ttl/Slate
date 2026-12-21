/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
// Renders production oscillator arithmetic over input files for the offline scorers in
// tools/slate_tools/waveform. Every file is a raw little-endian array.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "acid_square_waveform.h"
#include "oscillator_rows.h"
#include "oscillator_waveforms.h"
#include "wavetable_frame_reader.h"

namespace {
using namespace slate;

template <typename T>
bool read_array(const char* path, std::vector<T>& values) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return false;
    T value;
    while (std::fread(&value, sizeof(value), 1, file) == 1) values.push_back(value);
    std::fclose(file);
    return true;
}

template <typename T>
bool write_array(const char* path, const std::vector<T>& values) {
    std::FILE* file = std::fopen(path, "wb");
    if (file == nullptr) return false;
    const bool complete = std::fwrite(values.data(), sizeof(T), values.size(), file) == values.size();
    return std::fclose(file) == 0 && complete;
}

bool render_folded(bool sine, const char* words_path, const char* output_path) {
    std::vector<uint32_t> words;
    std::vector<float> samples;
    if (!read_array(words_path, words)) return false;
    for (const uint32_t word : words)
        samples.push_back(sine ? oscillator_sine_word(word) : oscillator_triangle_word(word));
    return write_array(output_path, samples);
}

bool render_pcm16(const char* cycle_path, const char* words_path, const char* output_path) {
    std::vector<int16_t> cycle;
    std::vector<uint32_t> words;
    std::vector<int32_t> samples;
    if (!read_array(cycle_path, cycle) || !read_array(words_path, words) || cycle.size() < 2 ||
        (cycle.size() & (cycle.size() - 1)) != 0) return false;
    uint8_t index_bits = 0;
    while ((static_cast<size_t>(1) << index_bits) < cycle.size()) ++index_bits;
    const auto* pcm = reinterpret_cast<const uint8_t*>(cycle.data());
    for (const uint32_t word : words) {
        const auto taps = wavetable_phase_taps(word, oscillator_phase_word_bits - index_bits,
                                               index_bits, static_cast<uint32_t>(cycle.size() - 1));
        samples.push_back(wavetable_cycle_sample(pcm, taps.index, taps.next, taps.fraction));
    }
    return write_array(output_path, samples);
}

// Shaped saw at each frame's increment, starting from phase zero.
bool render_acid(const char* increments_path, const char* output_path) {
    std::vector<uint32_t> increments;
    std::vector<float> samples;
    if (!read_array(increments_path, increments)) return false;
    uint32_t phase = 0;
    for (const uint32_t increment : increments) {
        samples.push_back(raw_acid_saw_derived_square(oscillator_saw_word(phase),
                                                      acid_saw_square_shape_for_increment(increment)));
        phase += increment;
    }
    return write_array(output_path, samples);
}

// Built-in saw row read at each phase word of a stream; rows come first in the file as uint8 indices.
bool render_saw_rows(const char* rows_path, const char* words_path, const char* output_path) {
    std::vector<uint8_t> rows;
    std::vector<uint32_t> words;
    std::vector<float> samples;
    if (!read_array(rows_path, rows) || !read_array(words_path, words) || rows.size() != words.size()) return false;
    for (size_t index = 0; index < words.size(); ++index) {
        if (rows[index] >= builtin_saw_row_count) return false;
        samples.push_back(builtin_saw_row(rows[index]).sample(words[index]));
    }
    return write_array(output_path, samples);
}

// Production span path from phase zero: one decision per 32-frame block from the block's largest
// increment. Writes saw, bounded pulse of the duty word and Acid band-limited square per frame.
bool render_spans(const char* duty_text, const char* increments_path, const char* output_path) {
    std::vector<uint32_t> increments;
    std::vector<float> samples;
    if (!read_array(increments_path, increments)) return false;
    const auto duty = static_cast<uint32_t>(std::strtoul(duty_text, nullptr, 10));
    RowLevel level = row_level_unheld;
    uint32_t phase = 0;
    for (size_t start = 0; start < increments.size(); start += row_fade_frames) {
        const auto frames = static_cast<uint16_t>(std::min<size_t>(row_fade_frames, increments.size() - start));
        uint32_t magnitude = 0;
        for (uint16_t frame = 0; frame < frames; ++frame) magnitude = std::max(magnitude, increments[start + frame]);
        const PackedRowBlend rows = builtin_saw_span(level, {magnitude, true}, frames);
        for (uint16_t frame = 0; frame < frames; ++frame) {
            const float position = static_cast<float>(frame);
            const float saw = rows.sample(phase, position);
            samples.push_back(saw);
            samples.push_back(row_unit_bound(row_pulse(rows, phase, duty, position, saw)));
            samples.push_back(acid_band_limited_square(
                phase, saw, acid_saw_square_shape_for_increment(increments[start + frame])));
            phase += increments[start + frame];
        }
    }
    return write_array(output_path, samples);
}

// Selector states per decision magnitude: current, retiring and progress after each decision and its block.
bool render_levels(const char* magnitudes_path, const char* output_path) {
    std::vector<uint32_t> magnitudes;
    std::vector<uint8_t> states;
    if (!read_array(magnitudes_path, magnitudes) || magnitudes.empty()) return false;
    RowLevel level = row_level_adopt(builtin_saw_row_upper_increment, builtin_saw_row_count, magnitudes[0]);
    for (const uint32_t magnitude : magnitudes) {
        row_level_decide(level, builtin_saw_row_upper_increment, builtin_saw_row_count, magnitude);
        states.push_back(level.current);
        states.push_back(level.retiring);
        states.push_back(level.progress);
        row_level_advance(level, row_fade_frames);
    }
    return write_array(output_path, states);
}
}

int main(int argc, char** argv) {
    const bool ok =
        (argc == 4 && std::strcmp(argv[1], "sine") == 0 && render_folded(true, argv[2], argv[3])) ||
        (argc == 4 && std::strcmp(argv[1], "triangle") == 0 && render_folded(false, argv[2], argv[3])) ||
        (argc == 5 && std::strcmp(argv[1], "pcm16") == 0 && render_pcm16(argv[2], argv[3], argv[4])) ||
        (argc == 4 && std::strcmp(argv[1], "acid") == 0 && render_acid(argv[2], argv[3])) ||
        (argc == 5 && std::strcmp(argv[1], "saw") == 0 && render_saw_rows(argv[2], argv[3], argv[4])) ||
        (argc == 4 && std::strcmp(argv[1], "levels") == 0 && render_levels(argv[2], argv[3])) ||
        (argc == 5 && std::strcmp(argv[1], "spans") == 0 && render_spans(argv[2], argv[3], argv[4]));
    if (!ok) {
        std::fputs("usage: waveform_signals sine|triangle <words> <out> | pcm16 <cycle> <words> <out> | "
                   "acid <increments> <out> | saw <rows> <words> <out> | levels <magnitudes> <out> | "
                   "spans <duty word> <increments> <out>\n", stderr);
        return 1;
    }
    return 0;
}
