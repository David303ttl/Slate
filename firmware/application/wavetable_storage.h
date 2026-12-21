/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_STORAGE_H
#define SLATE_WAVETABLE_STORAGE_H

#include "fat32.h"
#include "public_sysex_format.h"
#include "wavetable_assets.h"

namespace slate {
// Opens a bank and validates its header (located), then loads the whole MORPH or one SINGLE frame (loaded).
// The caller owns the unpublished destination until the job ends.
class WavetableReadJob {
public:
    FatStatus begin(Fat32&, uint32_t epoch, uint8_t number, uint32_t now_us);
    FatStatus load(Fat32&, uint8_t frame, uint8_t* destination, uint32_t capacity);
    void step(Fat32&);
    void cancel(Fat32&);
    FatStatus status() const { return status_; }
    // Valid from located until the next begin.
    const WavetableBankMetadata& metadata() const { return metadata_; }
    const WavetableBank* bank() const { return status_ == FatStatus::loaded ? &bank_ : nullptr; }
private:
    WavetableBankMetadata metadata_{};
    WavetableBankDecoder decoder_{};
    WavetableBank bank_{};
    FatHandle handle_{};
    FatStatus status_{};
    uint32_t directory_left_{};
    uint8_t number_{};
    bool directory_ended_{};
    void finish(Fat32&, FatStatus);
    void select_pcm(Fat32&);
};

struct WavetablePageEntry {
    uint8_t number, kind, frames;
    char name[wavetable_format::header_name_bytes + 1];
};

struct WavetablePage {
    uint32_t epoch;
    uint8_t first, scanned, count;
    WavetablePageEntry entries[public_sysex::asset_list_max_count];
};

class WavetablePageJob {
public:
    FatStatus begin(Fat32&, uint32_t epoch, uint8_t first, uint8_t count, uint32_t now_us);
    void step(Fat32&, uint32_t now_us);
    void cancel(Fat32&);
    FatStatus status() const { return status_; }
    uint32_t epoch() const { return page_.epoch; }
    const WavetablePage* page(const Fat32& fs) const {
        return status_ == FatStatus::page && page_.epoch == fs.epoch() ? &page_ : nullptr;
    }
    bool known(const Fat32& fs) const { return scanned_epoch_ != 0 && scanned_epoch_ == fs.epoch(); }
    bool present(uint8_t number) const { return present_[number / CHAR_BIT] & (1u << (number % CHAR_BIT)); }
    uint8_t neighbor(uint8_t number, int32_t detents) const;
private:
    WavetablePage page_{};
    uint8_t present_[wavetable_format::max_banks / CHAR_BIT]{};
    FatHandle handle_{};
    FatStatus status_{};
    uint32_t started_{}, scanned_epoch_{};
    uint8_t cursor_{};
    bool scanning_{};
    void finish(Fat32&, FatStatus);
    void next(Fat32&, uint32_t now_us);
};
}
#endif
