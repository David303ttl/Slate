/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_VIEW_FILE_H
#define SLATE_WAVETABLE_VIEW_FILE_H

#include "wavetable_assets.h"
#include <cstdint>
#include <fstream>
#include <iterator>
#include <vector>

namespace slate::test {
// Analysis views written by slate_tools.waveform.view_file: {number, source frame, frames, first row} and PCM each.
// Frame counts are not limited to the bank format, so an unprojected source sweep can be rendered too.
class ViewFile {
public:
    explicit ViewFile(const char* path) {
        std::ifstream stream(path, std::ios::binary);
        bytes_.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        constexpr size_t header_bytes = 4;
        for (size_t at = 0; at < bytes_.size();) {
            const uint8_t* header = bytes_.data() + at;
            WavetableBank bank{};
            if (bytes_.size() - at < header_bytes || !header[2] || header[3] >= wavetable_format::row_count) return;
            bank.number = header[0];
            bank.source_frame = header[1];
            bank.frames = bank.source_frames = header[2];
            bank.start_level = header[3];
            bank.kind = bank.frames > 1 ? wavetable_format::morph_kind : wavetable_format::single_kind;
            bank.resolved = true;
            bank.tag = static_cast<uint32_t>(at) + 1u;
            const size_t pcm = bank.frames * wavetable_stored_samples(bank.start_level) * wavetable_format::pcm_sample_bytes;
            at += header_bytes;
            if (bytes_.size() - at < pcm) return;
            bank.pcm = bytes_.data() + at;
            at += pcm;
            views.push_back(bank);
            complete = at == bytes_.size();
        }
    }
    ViewFile(const ViewFile&) = delete;
    ViewFile& operator=(const ViewFile&) = delete;
    WavetableBank find(uint16_t number) const {
        for (const auto& view : views) if (view.number == number) return view;
        return {};
    }
    std::vector<WavetableBank> views;
    bool complete{};

private:
    std::vector<uint8_t> bytes_;
};
}
#endif
