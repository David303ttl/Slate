/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "wavetable_assets.h"
#include "bytes_equal.h"
#include "byte_order.h"
#include <cstring>

namespace slate {
namespace {
static_assert(wavetable_format::frame_digest_bytes == sha256_digest_bytes &&
              wavetable_format::header_header_sha256_bytes == sha256_digest_bytes &&
              wavetable_format::header_content_sha256_bytes == sha256_digest_bytes);

bool valid_geometry(const WavetableBankMetadata& m) {
    if (m.first_row >= wavetable_format::row_count || m.row_count != wavetable_format::row_count - m.first_row) return false;
    const bool morph = m.kind == wavetable_format::morph_kind;
    if (morph) {
        if (m.frames != wavetable_format::morph_frames || m.cycle_samples != wavetable_format::morph_cycle_samples ||
            m.first_row < wavetable_format::morph_minimum_first_row) return false;
    } else if (m.kind != wavetable_format::single_kind || m.frames < wavetable_format::single_minimum_frame_count ||
               m.frames > wavetable_format::single_maximum_frame_count || m.cycle_samples != wavetable_format::single_cycle_samples)
        return false;
    const auto stride = wavetable_stored_samples(m.first_row) * wavetable_format::pcm_sample_bytes;
    const auto directory = morph ? 0u : m.frames * sha256_digest_bytes;
    return m.frame_bytes == stride && m.directory_offset == wavetable_format::header_bytes &&
           m.directory_bytes == directory && m.pcm_offset == wavetable_format::header_bytes + directory &&
           m.pcm_bytes == stride * m.frames && m.file_bytes == m.pcm_offset + m.pcm_bytes;
}

bool matches(Sha256& hash, const uint8_t* expected) {
    uint8_t actual[sha256_digest_bytes];
    sha256_finish(hash, actual);
    return bytes_equal(actual, expected, sizeof(actual));
}
}

bool parse_wavetable_bank_header(const uint8_t* data, uint32_t available, uint32_t file_bytes,
                                 uint8_t number, WavetableBankMetadata& result) {
    result = {};
    if (!data || available < wavetable_format::header_bytes || file_bytes < wavetable_format::header_bytes ||
        file_bytes > wavetable_format::maximum_bank_file_bytes ||
        !bytes_equal(data + wavetable_format::header_magic_offset, reinterpret_cast<const uint8_t*>(wavetable_format::magic),
                     wavetable_format::header_magic_bytes) ||
        le32(data + wavetable_format::header_format_offset) != wavetable_format::version ||
        le32(data + wavetable_format::header_file_length_offset) != file_bytes ||
        !all_zero(data + wavetable_format::header_reserved_a_offset, wavetable_format::header_reserved_a_bytes) ||
        !all_zero(data + wavetable_format::header_reserved_b_offset, wavetable_format::header_reserved_b_bytes)) return false;
    WavetableBankMetadata m{};
    m.number = number;
    m.kind = data[wavetable_format::header_kind_offset];
    m.frames = data[wavetable_format::header_frame_count_offset];
    m.first_row = data[wavetable_format::header_first_row_offset];
    m.row_count = data[wavetable_format::header_row_count_offset];
    m.cycle_samples = le16(data + wavetable_format::header_cycle_samples_offset);
    m.file_bytes = file_bytes;
    m.directory_offset = wavetable_format::header_bytes;
    m.directory_bytes = m.kind == wavetable_format::single_kind ? m.frames * sha256_digest_bytes : 0;
    m.pcm_offset = le32(data + wavetable_format::header_pcm_offset_offset);
    m.pcm_bytes = le32(data + wavetable_format::header_pcm_bytes_offset);
    m.frame_bytes = wavetable_stored_samples(m.first_row) * wavetable_format::pcm_sample_bytes;
    if (!valid_geometry(m)) return false;

    const auto* name = data + wavetable_format::header_name_offset;
    uint32_t length = 0;
    while (length < wavetable_format::header_name_bytes && name[length]) {
        if (name[length] < wavetable_format::name_min_codepoint || name[length] > wavetable_format::name_max_codepoint) return false;
        ++length;
    }
    if (!length || !all_zero(name + length, wavetable_format::header_name_bytes - length)) return false;
    Sha256 hash;
    sha256_init(hash);
    sha256_update(hash, data, wavetable_format::header_header_sha256_offset);
    if (!matches(hash, data + wavetable_format::header_header_sha256_offset)) return false;
    std::memcpy(m.name, name, length);
    std::memcpy(m.content_sha256, data + wavetable_format::header_content_sha256_offset, sha256_digest_bytes);
    result = m;
    return true;
}

uint8_t effective_wavetable_frame(uint8_t authored, uint8_t frames) {
    return authored < frames ? authored : frames;
}

bool WavetableBankDecoder::begin(const WavetableBankMetadata& m, uint8_t authored,
                                  uint8_t* destination, uint32_t capacity) {
    if (!destination || !valid_geometry(m)) return reject();
    const bool single = m.kind == wavetable_format::single_kind;
    if (single && (!authored || authored > wavetable_format::single_maximum_frame_count)) return reject();
    expected_pcm_bytes_ = single ? m.frame_bytes : m.pcm_bytes;
    if (capacity < expected_pcm_bytes_) return reject();
    effective_frame_ = single ? effective_wavetable_frame(authored, m.frames) : 0;
    selected_pcm_offset_ = m.pcm_offset + (single ? (effective_frame_ - 1u) * m.frame_bytes : 0u);
    metadata_ = m;
    destination_ = destination;
    seen_ = 0;
    sha256_init(hash_);
    phase_ = Phase::directory;
    return true;
}

bool WavetableBankDecoder::feed_directory(const uint8_t* data, uint32_t count) {
    if (phase_ != Phase::directory || !data || !count || count > sha256_block_bytes ||
        count > metadata_.directory_bytes - seen_) return reject();
    const auto start = (effective_frame_ - 1u) * sha256_digest_bytes;
    for (uint32_t i = 0; i < count; ++i) {
        const auto offset = seen_ + i;
        if (offset >= start && offset - start < sha256_digest_bytes)
            selected_digest_[offset - start] = data[i];
    }
    sha256_update(hash_, data, count);
    seen_ += count;
    return true;
}

bool WavetableBankDecoder::finish_directory() {
    if (phase_ != Phase::directory || seen_ != metadata_.directory_bytes ||
        (seen_ && !matches(hash_, metadata_.content_sha256))) return reject();
    sha256_init(hash_);
    seen_ = 0;
    phase_ = Phase::pcm;
    return true;
}

bool WavetableBankDecoder::feed_pcm(const uint8_t* data, uint32_t count) {
    if (phase_ != Phase::pcm || !data || !count || count > sha256_block_bytes ||
        count > expected_pcm_bytes_ - seen_) return reject();
    sha256_update(hash_, data, count);
    std::memcpy(destination_ + seen_, data, count);
    seen_ += count;
    return true;
}

bool WavetableBankDecoder::finish(WavetableBank& result) {
    result = {};
    if (phase_ != Phase::pcm || seen_ != expected_pcm_bytes_ ||
        !matches(hash_, effective_frame_ ? selected_digest_ : metadata_.content_sha256)) return reject();
    result.number = metadata_.number;
    result.kind = metadata_.kind;
    result.frames = effective_frame_ ? 1 : metadata_.frames;
    result.source_frame = effective_frame_;
    result.source_frames = metadata_.frames;
    result.start_level = metadata_.first_row;
    result.resolved = true;
    result.tag = le32(effective_frame_ ? selected_digest_ : metadata_.content_sha256);
    result.pcm = destination_;
    phase_ = Phase::inactive;
    return true;
}
}
