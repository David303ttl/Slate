/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_ASSETS_H
#define SLATE_WAVETABLE_ASSETS_H

#include "sha256.h"
#include "wavetable_format.h"

namespace slate {
struct WavetableBankMetadata {
    uint8_t number{};
    uint8_t kind{};
    uint8_t frames{};
    uint8_t first_row{};
    uint8_t row_count{};
    uint16_t cycle_samples{};
    uint32_t file_bytes{};
    uint32_t directory_offset{};
    uint32_t directory_bytes{};
    uint32_t pcm_offset{};
    uint32_t pcm_bytes{};
    uint32_t frame_bytes{};
    char name[wavetable_format::header_name_bytes + 1u]{};
    uint8_t content_sha256[wavetable_format::frame_digest_bytes]{};
};

// Parses only the fixed header. available_bytes may include the rest of a sector.
bool parse_wavetable_bank_header(const uint8_t* data, uint32_t available_bytes, uint32_t file_bytes,
                                 uint8_t bank_number, WavetableBankMetadata& result);

uint8_t effective_wavetable_frame(uint8_t authored_frame, uint8_t frame_count);

constexpr uint32_t wavetable_stored_samples(uint8_t first, uint8_t end = wavetable_format::row_count) {
    uint32_t total = 0;
    for (uint8_t row = first; row < end; ++row) total += wavetable_format::row_samples[row];
    return total;
}

// A resident bank: the whole MORPH sweep, or the one selected cycle of a SINGLE bank. The view is immutable and
// valid for the lifetime of its buffer. A resolved view without PCM is a bank established as missing.
struct WavetableBank {
    uint8_t number{};
    uint8_t kind{};
    uint8_t frames{};         // resident frames
    uint8_t source_frame{};   // one-based selected frame of a SINGLE bank
    uint8_t source_frames{};  // frames in the bank file
    uint8_t start_level{};
    bool resolved{};
    uint32_t tag{};           // leading digest word of the resident PCM
    const uint8_t* pcm{};

    // Equal PCM in another buffer continues playing without a fade.
    bool same_sound(const WavetableBank& other) const {
        return (pcm == nullptr) == (other.pcm == nullptr) && tag == other.tag && kind == other.kind &&
               start_level == other.start_level;
    }
    bool answers(int32_t bank, int32_t authored_frame) const {
        return resolved && number == bank && (pcm == nullptr || kind == wavetable_format::morph_kind ||
            source_frame == effective_wavetable_frame(static_cast<uint8_t>(authored_frame), source_frames));
    }

    uint8_t stored_row(uint8_t row) const {
        return row < start_level ? start_level : row;
    }
    uint32_t row_samples(uint8_t row) const {
        return wavetable_format::row_samples[row];
    }
    const uint8_t* row_pcm(uint8_t row) const {
        return pcm + frames * wavetable_stored_samples(start_level, row) * wavetable_format::pcm_sample_bytes;
    }
};

class WavetableBankDecoder {
public:
    bool begin(const WavetableBankMetadata& metadata, uint8_t authored_frame,
               uint8_t* destination, uint32_t capacity);
    uint32_t directory_offset() const { return metadata_.directory_offset; }
    uint32_t directory_bytes() const { return metadata_.directory_bytes; }
    uint32_t pcm_offset() const { return selected_pcm_offset_; }
    uint32_t pcm_bytes() const { return expected_pcm_bytes_; }
    bool feed_directory(const uint8_t* data, uint32_t count);
    bool finish_directory();
    bool feed_pcm(const uint8_t* data, uint32_t count);
    bool finish(WavetableBank& result);

private:
    enum class Phase : uint8_t { inactive, directory, pcm };
    WavetableBankMetadata metadata_{};
    Sha256 hash_{};
    uint8_t selected_digest_[sha256_digest_bytes]{};
    uint8_t* destination_{};
    uint32_t seen_{}, expected_pcm_bytes_{}, selected_pcm_offset_{};
    uint8_t effective_frame_{};
    Phase phase_{Phase::inactive};

    bool reject() { phase_ = Phase::inactive; return false; }
};
}
#endif
