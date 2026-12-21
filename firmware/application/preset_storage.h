/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PRESET_STORAGE_H
#define SLATE_PRESET_STORAGE_H

#include "fat32.h"
#include "preset_codec.h"


namespace slate::preset {
constexpr size_t storage_sector_workspace_bytes = 2 * msc_sector_bytes;
class StorageJob {
public:
    FatStatus save(Fat32& fs, uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us,
                   const Candidate& source, uint8_t project = 0, uint8_t bank = 0);
    FatStatus delete_pattern(Fat32& fs, uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us, uint8_t project,
                             uint8_t bank);
    FatStatus recall(Fat32& fs, uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us,
                     Candidate& destination, uint8_t project = 0, uint8_t bank = 0) {
        return open(fs, epoch, kind, slot, now_us, &destination, project, bank);
    }
    FatStatus check_slot(Fat32& fs, uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us, uint8_t project,
                         uint8_t bank) {
        return open(fs, epoch, kind, slot, now_us, nullptr, project, bank);
    }
    void step(Fat32& fs, uint32_t now_us);
    void cancel_unwritten(Fat32& fs) {
        if (active() && !fs.write_started()) finish(fs, FatStatus::ready);
    }
    Codec& codec() { return codec_; }
    bool active() const { return status_ == FatStatus::pending; }
    FatStatus status() const { return status_; }
    FatHandle handle() const { return handle_; }
    uint32_t checksum() const {
        return status_ == FatStatus::saved || status_ == FatStatus::loaded ? codec_.checksum() : 0;
    }
    uint16_t bytes() const { return bytes_; }

private:
    Codec codec_{};
    FatHandle handle_{};
    FatStatus status_{};
    uint32_t started_{};
    uint16_t bytes_{};
    Candidate* destination_{};
    Identity identity_{};
    bool clearing_pattern_{};

    void finish(Fat32& fs, FatStatus status);
    FatStatus open(Fat32& fs, uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us,
                   Candidate* destination, uint8_t project, uint8_t bank);
};
}
#endif
