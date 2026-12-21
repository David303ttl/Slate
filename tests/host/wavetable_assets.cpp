/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "wavetable_assets.h"
#include "byte_order.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace {
namespace wt = slate::wavetable_format;
using Bytes = std::vector<uint8_t>;

Bytes load(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    assert(stream.good());
    return Bytes(std::istreambuf_iterator<char>(stream), {});
}

bool parse(const Bytes& data, uint8_t number, slate::WavetableBankMetadata& metadata,
           uint32_t available = wt::header_bytes, uint32_t file_bytes = 0) {
    return slate::parse_wavetable_bank_header(data.data(), available,
        file_bytes ? file_bytes : static_cast<uint32_t>(data.size()), number, metadata);
}

uint32_t expected_pcm_bytes(const slate::WavetableBankMetadata& metadata) {
    return metadata.kind == wt::morph_kind ? metadata.pcm_bytes : metadata.frame_bytes;
}

uint32_t chunk_size(uint32_t index, bool exhaustive) {
    if (exhaustive) return index % slate::sha256_block_bytes + 1u;
    constexpr std::array<uint8_t, 12> chunks{{64, 1, 63, 2, 47, 3, 32, 7, 61, 4, 17, 9}};
    return chunks[index % chunks.size()];
}

bool feed(slate::WavetableBankDecoder& decoder, const Bytes& source, uint32_t source_offset,
          uint32_t count, bool directory, bool exhaustive) {
    uint32_t offset = 0;
    uint32_t split = 0;
    while (offset < count) {
        const uint32_t amount = std::min(chunk_size(split++, exhaustive), count - offset);
        assert(amount > 0 && amount <= slate::sha256_block_bytes);
        const uint8_t* bytes = source.data() + source_offset + offset;
        const bool accepted = directory ? decoder.feed_directory(bytes, amount) : decoder.feed_pcm(bytes, amount);
        if (!accepted) return false;
        offset += amount;
    }
    return true;
}

bool decode(const Bytes& source, const slate::WavetableBankMetadata& metadata,
            uint8_t authored_frame, bool exhaustive, slate::WavetableBank* decoded = nullptr) {
    const uint32_t required = expected_pcm_bytes(metadata);
    Bytes destination(required, 0xA5);
    slate::WavetableBankDecoder decoder;
    if (!decoder.begin(metadata, authored_frame, destination.data(), static_cast<uint32_t>(destination.size())))
        return false;
    assert(decoder.directory_offset() == metadata.directory_offset);
    assert(decoder.directory_bytes() == metadata.directory_bytes);
    if (!feed(decoder, source, decoder.directory_offset(), decoder.directory_bytes(), true, false) ||
        !decoder.finish_directory()) return false;
    const uint32_t pcm_offset = decoder.pcm_offset();
    const uint32_t pcm_bytes = decoder.pcm_bytes();
    assert(pcm_offset <= source.size() && pcm_bytes <= source.size() - pcm_offset);
    if (!feed(decoder, source, pcm_offset, pcm_bytes, false, exhaustive)) return false;
    slate::WavetableBank bank{};
    if (!decoder.finish(bank)) return false;

    const uint8_t effective = metadata.kind == wt::single_kind
        ? slate::effective_wavetable_frame(authored_frame, metadata.frames) : 0;
    assert(bank.number == metadata.number && bank.kind == metadata.kind);
    assert(bank.frames == (effective ? 1 : metadata.frames));
    assert(bank.source_frame == effective && bank.source_frames == metadata.frames);
    assert(bank.start_level == metadata.first_row && bank.pcm == destination.data() && bank.resolved);
    uint8_t digest[slate::sha256_digest_bytes];
    slate::Sha256 hash;
    slate::sha256_init(hash);
    slate::sha256_update(hash, bank.pcm,
                         bank.frames * slate::wavetable_stored_samples(metadata.first_row) * wt::pcm_sample_bytes);
    slate::sha256_finish(hash, digest);
    assert(bank.tag == slate::le32(digest));
    const uint32_t expected_offset = metadata.kind == wt::single_kind
        ? metadata.pcm_offset + (effective - 1u) * metadata.frame_bytes : metadata.pcm_offset;
    assert(std::equal(destination.begin(), destination.end(), source.begin() + expected_offset));

    for (uint8_t row = 0; row < wt::row_count; ++row) {
        assert(bank.row_samples(row) == wt::row_samples[row]);
        const uint8_t stored = row < metadata.first_row ? metadata.first_row : row;
        const uint32_t row_offset = bank.frames * slate::wavetable_stored_samples(metadata.first_row, stored) *
                                    wt::pcm_sample_bytes;
        assert(bank.stored_row(row) == stored);
        assert(bank.row_pcm(row) == bank.pcm + row_offset);
    }
    if (decoded) *decoded = bank;
    return true;
}

void check_valid_header(const std::filesystem::path& root, const char* filename, uint8_t number,
                        uint8_t kind, uint8_t frames, uint8_t first_row, uint16_t cycle,
                        const char* name) {
    const Bytes data = load(root / filename);
    slate::WavetableBankMetadata metadata{};
    assert(parse(data, number, metadata));
    assert(metadata.number == number && metadata.kind == kind && metadata.frames == frames);
    assert(metadata.first_row == first_row && metadata.row_count == wt::row_count - first_row);
    assert(metadata.cycle_samples == cycle && metadata.file_bytes == data.size());
    assert(metadata.directory_offset == wt::header_bytes);
    assert(metadata.frame_bytes == slate::wavetable_stored_samples(first_row) * wt::pcm_sample_bytes);
    assert(metadata.directory_bytes == (kind == wt::single_kind ? frames * wt::frame_digest_bytes : 0u));
    assert(metadata.pcm_offset == wt::header_bytes + metadata.directory_bytes);
    assert(metadata.pcm_bytes == metadata.frame_bytes * frames);
    assert(data.size() == metadata.pcm_offset + metadata.pcm_bytes);
    assert(std::string(metadata.name) == name);
    assert(std::memcmp(metadata.content_sha256, data.data() + wt::header_content_sha256_offset,
                       wt::header_content_sha256_bytes) == 0);

    slate::WavetableBankMetadata whole_sector{};
    assert(parse(data, number, whole_sector, static_cast<uint32_t>(data.size())));
    assert(whole_sector.file_bytes == metadata.file_bytes && whole_sector.pcm_offset == metadata.pcm_offset);
    const uint8_t wrong_number = number == wt::max_banks - 1u
        ? static_cast<uint8_t>(number - 1u) : static_cast<uint8_t>(number + 1u);
    slate::WavetableBankMetadata wrong_identity{};
    assert(parse(data, wrong_number, wrong_identity));
    assert(wrong_identity.number == wrong_number);

    slate::WavetableBankMetadata invalid{};
    assert(!parse(data, number, invalid, wt::header_bytes - 1u));
    assert(invalid.file_bytes == 0);
    assert(!slate::parse_wavetable_bank_header(nullptr, wt::header_bytes,
        static_cast<uint32_t>(data.size()), number, invalid));
    assert(!parse(data, number, invalid, wt::header_bytes, static_cast<uint32_t>(data.size() - 1u)));
    assert(invalid.file_bytes == 0);
}

void check_invalid_phases(const Bytes& single, const slate::WavetableBankMetadata& metadata) {
    uint8_t destination[wt::single_pcm_max_bytes]{};
    slate::WavetableBank result{};

    slate::WavetableBankDecoder fresh;
    assert(!fresh.feed_directory(single.data() + metadata.directory_offset, 1));
    assert(!fresh.feed_pcm(single.data() + metadata.pcm_offset, 1));
    assert(!fresh.finish_directory());
    assert(!fresh.finish(result));

    slate::WavetableBankDecoder before_directory;
    assert(before_directory.begin(metadata, 1, destination, sizeof(destination)));
    assert(!before_directory.feed_pcm(single.data() + metadata.pcm_offset, 1));

    slate::WavetableBankDecoder early_directory;
    assert(early_directory.begin(metadata, 1, destination, sizeof(destination)));
    assert(!early_directory.finish_directory());

    slate::WavetableBankDecoder zero_directory_chunk;
    assert(zero_directory_chunk.begin(metadata, 1, destination, sizeof(destination)));
    assert(!zero_directory_chunk.feed_directory(single.data() + metadata.directory_offset, 0));

    slate::WavetableBankDecoder short_directory;
    assert(short_directory.begin(metadata, 1, destination, sizeof(destination)));
    assert(feed(short_directory, single, metadata.directory_offset, metadata.directory_bytes - 1u, true, false));
    assert(!short_directory.finish_directory());

    slate::WavetableBankDecoder overlong_directory;
    assert(overlong_directory.begin(metadata, 1, destination, sizeof(destination)));
    assert(!overlong_directory.feed_directory(single.data() + metadata.directory_offset,
                                               metadata.directory_bytes + 1u));

    slate::WavetableBankDecoder early_pcm;
    assert(early_pcm.begin(metadata, 1, destination, sizeof(destination)));
    assert(feed(early_pcm, single, metadata.directory_offset, metadata.directory_bytes, true, false));
    assert(early_pcm.finish_directory());
    assert(!early_pcm.feed_pcm(single.data() + metadata.pcm_offset, 0));

    slate::WavetableBankDecoder short_pcm;
    assert(short_pcm.begin(metadata, 1, destination, sizeof(destination)));
    assert(feed(short_pcm, single, metadata.directory_offset, metadata.directory_bytes, true, false));
    assert(short_pcm.finish_directory());
    assert(feed(short_pcm, single, metadata.pcm_offset, metadata.frame_bytes - 1u, false, false));
    assert(!short_pcm.finish(result));

    slate::WavetableBankDecoder overlong_pcm;
    assert(overlong_pcm.begin(metadata, 1, destination, sizeof(destination)));
    assert(feed(overlong_pcm, single, metadata.directory_offset, metadata.directory_bytes, true, false));
    assert(overlong_pcm.finish_directory());
    assert(feed(overlong_pcm, single, metadata.pcm_offset, metadata.frame_bytes - 1u, false, false));
    assert(!overlong_pcm.feed_pcm(single.data() + metadata.pcm_offset + metadata.frame_bytes - 1u, 2));

    slate::WavetableBankDecoder short_buffer;
    assert(!short_buffer.begin(metadata, 1, destination, metadata.frame_bytes - 1u));
    assert(!short_buffer.begin(metadata, 0, destination, sizeof(destination)));
    assert(!short_buffer.begin(metadata, wt::single_maximum_frame_count + 1u,
                               destination, sizeof(destination)));

    slate::WavetableBankDecoder wrong_order;
    assert(wrong_order.begin(metadata, 1, destination, sizeof(destination)));
    assert(feed(wrong_order, single, metadata.directory_offset, metadata.directory_bytes, true, false));
    assert(wrong_order.finish_directory());
    assert(feed(wrong_order, single, metadata.pcm_offset, metadata.frame_bytes, false, false));
    assert(wrong_order.finish(result));
    assert(!wrong_order.finish(result));
    assert(!wrong_order.feed_pcm(single.data() + metadata.pcm_offset, 1));
}

void check_morph_zero_directory(const Bytes& morph, const slate::WavetableBankMetadata& metadata) {
    uint8_t destination[wt::morph_pcm_max_bytes]{};
    slate::WavetableBankDecoder decoder;
    assert(decoder.begin(metadata, wt::single_maximum_frame_count, destination, sizeof(destination)));
    assert(decoder.directory_bytes() == 0);
    assert(decoder.finish_directory());
    assert(!decoder.feed_directory(morph.data() + metadata.directory_offset, 1));
}

void check_short_morph_buffer(const slate::WavetableBankMetadata& metadata) {
    uint8_t destination[wt::morph_pcm_max_bytes]{};
    slate::WavetableBankDecoder decoder;
    assert(!decoder.begin(metadata, 1, destination, metadata.pcm_bytes - 1u));
}

void check_malformed_files(const std::filesystem::path& root) {
    std::error_code error;
    std::filesystem::directory_iterator entry(root, error), end;
    assert(!error);
    uint32_t checked = 0;
    for (; entry != end; entry.increment(error)) {
        assert(!error);
        const std::string filename = entry->path().filename().string();
        if (filename.rfind("bad", 0) != 0) continue;
        ++checked;
        assert(filename.size() >= 6u && filename[3] >= '0' && filename[3] <= '9' &&
               filename[4] >= '0' && filename[4] <= '9' && filename[5] >= '0' && filename[5] <= '9');
        const Bytes data = load(entry->path());
        const uint8_t number = static_cast<uint8_t>((filename[3] - '0') * 100 +
            (filename[4] - '0') * 10 + filename[5] - '0');
        slate::WavetableBankMetadata metadata{};
        const bool accepted_header = parse(data, number, metadata);
        if (!accepted_header) {
            assert(metadata.file_bytes == 0);
            continue;
        }

        bool rejected = false;
        const uint8_t selections = metadata.kind == wt::single_kind ? metadata.frames : 1;
        for (uint8_t frame = 1; frame <= selections; ++frame)
            if (!decode(data, metadata, frame, false)) rejected = true;
        assert(rejected);
    }
    assert(!error && checked > 20u);
}

void check_valid_banks(const std::filesystem::path& root) {
    check_valid_header(root, "W000.BIN", 0, wt::morph_kind, wt::morph_frames,
                       wt::morph_minimum_first_row, wt::morph_cycle_samples, "MORPH-000");
    check_valid_header(root, "W127.BIN", 127, wt::single_kind, 1, 6,
                       wt::single_cycle_samples, "SINGLE-127");
    check_valid_header(root, "W128.BIN", 128, wt::single_kind, 1, 6,
                       wt::single_cycle_samples, "SINGLE-128");
    check_valid_header(root, "W255.BIN", 255, wt::single_kind, wt::single_maximum_frame_count, 0,
                       wt::single_cycle_samples, "SINGLE-255");

    const Bytes morph = load(root / "W000.BIN");
    slate::WavetableBankMetadata morph_metadata{};
    assert(parse(morph, 0, morph_metadata));
    check_morph_zero_directory(morph, morph_metadata);
    check_short_morph_buffer(morph_metadata);
    assert(decode(morph, morph_metadata, 1, true));
    assert(decode(morph, morph_metadata, wt::single_maximum_frame_count, false));

    const auto one_bank = [&](const char* filename, uint8_t number) {
        const Bytes data = load(root / filename);
        slate::WavetableBankMetadata metadata{};
        assert(parse(data, number, metadata));
        assert(decode(data, metadata, 1, false));
        assert(decode(data, metadata, wt::single_maximum_frame_count, false));
    };
    one_bank("W127.BIN", 127);
    one_bank("W128.BIN", 128);

    const Bytes full = load(root / "W255.BIN");
    slate::WavetableBankMetadata full_metadata{};
    assert(parse(full, 255, full_metadata));
    assert(slate::effective_wavetable_frame(1, full_metadata.frames) == 1);
    assert(slate::effective_wavetable_frame(full_metadata.frames, full_metadata.frames) == full_metadata.frames);
    for (uint8_t frame = 1; frame <= full_metadata.frames; ++frame)
        assert(decode(full, full_metadata, frame, false));
}
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    const std::filesystem::path root(argv[1]);
    check_valid_banks(root);
    const Bytes one = load(root / "W127.BIN");
    slate::WavetableBankMetadata one_metadata{};
    assert(parse(one, 127, one_metadata));
    check_invalid_phases(one, one_metadata);
    check_malformed_files(root);
    return 0;
}
