/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_TEST_BANKS_H
#define SLATE_WAVETABLE_TEST_BANKS_H

#include "wavetable_set.h"
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace slate::test {
// One resident MORPH sweep or SINGLE cycle storing rows start..6 of `code(frame, row, sample)`.
class ResidentBank {
public:
    template<class Code>
    ResidentBank(uint8_t number, bool morph, Code code, uint8_t start, size_t misalignment = 0) {
        using namespace wavetable_format;
        view_.number = number;
        view_.kind = morph ? morph_kind : single_kind;
        view_.frames = view_.source_frames = morph ? morph_frames : 1;
        view_.source_frame = morph ? 0 : 1;
        view_.start_level = start;
        view_.resolved = true;
        bytes_.resize(misalignment);
        view_.tag = UINT32_C(2166136261);
        for (uint8_t row = start; row < row_count; ++row)
            for (uint32_t frame = 0; frame < view_.frames; ++frame)
                for (uint32_t sample = 0; sample < row_samples[row]; ++sample) {
                    const auto value = static_cast<uint16_t>(code(frame, row, sample));
                    bytes_.push_back(static_cast<uint8_t>(value));
                    bytes_.push_back(static_cast<uint8_t>(value >> 8));
                    view_.tag = (view_.tag ^ value) * UINT32_C(16777619);
                }
        misalignment_ = misalignment;
    }
    WavetableBank view() const {
        auto bank = view_;
        bank.pcm = bytes_.data() + misalignment_;
        return bank;
    }

    // Stands for a buffer that its owner fills with another bank.
    void recycle() { for (auto& byte : bytes_) byte = static_cast<uint8_t>(byte * 5 + 85); }

private:
    std::vector<uint8_t> bytes_;
    size_t misalignment_{};
    WavetableBank view_{};
};

// Distinct rows differ by a fixed code offset. `offset` selects other PCM under the same number.
inline ResidentBank stepped_bank(uint8_t number, bool morph, int32_t offset = 0) {
    return {number, morph, [=](uint32_t frame, uint8_t row, uint32_t sample) {
        return (sample < wavetable_format::row_samples[row] / (2 + frame) ? 15000 : -15000) + offset + row * 300;
    }, static_cast<uint8_t>(morph ? wavetable_format::morph_minimum_first_row : 0)};
}

inline WavetableSet resident_set(std::initializer_list<WavetableBank> banks) {
    WavetableSet set{};
    uint8_t slot = 0;
    for (const auto& bank : banks) set.banks[slot++] = bank;
    return set;
}

// The default sound of the Wavetable engine: bank W000 on both oscillators.
inline const WavetableSet& default_wavetable_set() {
    static const auto bank = stepped_bank(0, true);
    static const auto set = resident_set({bank.view(), bank.view()});
    return set;
}
}
#endif
