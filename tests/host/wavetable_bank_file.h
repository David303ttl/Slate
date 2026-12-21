/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_BANK_FILE_H
#define SLATE_WAVETABLE_BANK_FILE_H

#include "sha256.h"
#include "wavetable_assets.h"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <vector>

namespace slate::test {
// Wnnn.BIN contents for tests that resolve banks through storage. `seed` selects distinct PCM.
class BankFile {
public:
    static BankFile morph(int seed) { return {wavetable_format::morph_kind, wavetable_format::morph_frames, seed}; }
    static BankFile single(uint8_t frames, int seed) { return {wavetable_format::single_kind, frames, seed}; }

    // Whether a resident view holds this file's sweep, or the given one-based frame of a SINGLE file.
    bool resident(const WavetableBank& bank, uint8_t frame = 0) const {
        const size_t size = bank.frames * wavetable_stored_samples(bank.start_level) * wavetable_format::pcm_sample_bytes;
        const size_t offset = pcm_ + (frame ? frame - 1u : 0u) * size;
        return bank.pcm != nullptr && bank.kind == kind_ && bank.source_frames == frames_ &&
            bank.source_frame == frame && offset + size <= bytes.size() &&
            std::equal(bank.pcm, bank.pcm + size, bytes.begin() + static_cast<std::ptrdiff_t>(offset));
    }
    std::vector<uint8_t> bytes;

private:
    uint8_t kind_, frames_;
    size_t pcm_;

    BankFile(uint8_t kind, uint8_t frames, int seed) : kind_(kind), frames_(frames) {
        using namespace wavetable_format;
        const bool morph = kind == morph_kind;
        const auto start = static_cast<uint8_t>(morph ? morph_minimum_first_row : 0);
        const size_t directory = morph ? 0 : size_t{frames} * frame_digest_bytes;
        const size_t frame_bytes = wavetable_stored_samples(start) * pcm_sample_bytes;
        pcm_ = header_bytes + directory;
        bytes.resize(pcm_);
        const auto append = [&](unsigned frame, uint8_t row) {
            for (unsigned sample = 0; sample < row_samples[row]; ++sample) {
                const int code = (sample < row_samples[row] / (2u + frame % 4u) ? 12000 : -12000) +
                    seed * 100 + static_cast<int>(frame) * 40 + row * 3;
                bytes.push_back(static_cast<uint8_t>(code));
                bytes.push_back(static_cast<uint8_t>(static_cast<unsigned>(code) >> 8));
            }
        };
        if (morph) {
            for (uint8_t row = start; row < row_count; ++row)
                for (unsigned frame = 0; frame < frames; ++frame) append(frame, row);
        } else {
            for (unsigned frame = 0; frame < frames; ++frame)
                for (uint8_t row = start; row < row_count; ++row) append(frame, row);
        }
        auto* header = bytes.data();
        std::memcpy(header + header_magic_offset, magic, header_magic_bytes);
        store(header_format_offset, wavetable_format::version, header_format_bytes);
        store(header_file_length_offset, bytes.size(), header_file_length_bytes);
        header[header_kind_offset] = kind;
        header[header_frame_count_offset] = frames;
        store(header_cycle_samples_offset, row_samples[morph ? morph_minimum_first_row : 0], header_cycle_samples_bytes);
        header[header_first_row_offset] = start;
        header[header_row_count_offset] = static_cast<uint8_t>(row_count - start);
        store(header_pcm_offset_offset, pcm_, header_pcm_offset_bytes);
        store(header_pcm_bytes_offset, bytes.size() - pcm_, header_pcm_bytes_bytes);
        header[header_name_offset] = 'T';
        for (unsigned frame = 0; frame < directory / frame_digest_bytes; ++frame)
            digest(header_bytes + frame * frame_digest_bytes, pcm_ + frame * frame_bytes, frame_bytes);
        digest(header_content_sha256_offset, morph ? pcm_ : header_bytes, morph ? bytes.size() - pcm_ : directory);
        digest(header_header_sha256_offset, 0, header_header_sha256_offset);
    }
    void store(size_t offset, size_t value, size_t width) {
        for (size_t i = 0; i < width; ++i, value >>= 8) bytes[offset + i] = static_cast<uint8_t>(value);
    }
    void digest(size_t output, size_t input, size_t size) {
        Sha256 hash{};
        sha256_init(hash);
        sha256_update(hash, bytes.data() + input, static_cast<uint32_t>(size));
        sha256_finish(hash, bytes.data() + output);
    }
};
}
#endif
