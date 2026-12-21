/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FAT32_PRESETS_H
#define SLATE_FAT32_PRESETS_H
#include "fat32_test_device.h"
#include "preset_storage.h"
#include <cassert>

namespace slate::fat32_test {
using preset::Candidate;
using preset::StorageJob;

inline Device blank_key(unsigned cluster_sectors = 1) {
    Device disk(cluster_sectors);
    const auto mbr = disk.blocks.at(0), boot = disk.blocks.at(start);
    disk.blocks.clear();
    disk.blocks[0] = mbr;
    disk.blocks[start] = boot;
    disk.link(0, 0x0ffffff8);
    disk.link(1, end);
    disk.link(root, end);
    return disk;
}

inline Bytes encode(const Candidate& candidate, Kind kind, uint16_t slot) {
    preset::Codec codec;
    assert(codec.begin_write({kind, preset::Frame::local, slot}, candidate) == preset::Result::working);
    while (!codec.prepare(32)) assert(codec.result() == preset::Result::working);
    Bytes result(codec.encoded_size());
    assert(codec.write(result.data(), result.size()) == result.size() && codec.result() == preset::Result::complete);
    return result;
}

struct Presets {
    Device& disk;
    Fat32 fs;
    StorageJob job;
    uint32_t now = UINT32_MAX - 9000;
    explicit Presets(Device& media) : disk(media) {
        do { tick(); } while (fs.status() == FatStatus::pending);
        assert(fs.status() == FatStatus::ready);
    }
    void tick() {
        now += 100;
        fs.step(disk, now);
        job.step(fs, now);
    }
    FatStatus run() {
        while (job.active()) tick();
        return job.status();
    }
    static uint16_t slot_of(Kind kind, uint16_t slot) { return kind == Kind::project ? uint16_t{1} : slot; }
    FatStatus save(Kind kind, uint16_t slot, const Candidate& candidate, uint8_t project = 0, uint8_t bank = 0) {
        assert(job.save(fs, fs.epoch(), kind, slot_of(kind, slot), now, candidate, project, bank) == FatStatus::pending);
        return run();
    }
    FatStatus recall(Kind kind, uint16_t slot, Candidate& candidate, uint8_t project = 0, uint8_t bank = 0) {
        assert(job.recall(fs, fs.epoch(), kind, slot_of(kind, slot), now, candidate, project, bank) ==
               FatStatus::pending);
        return run();
    }
    FatStatus check(Kind kind, uint16_t slot, uint8_t project = 0, uint8_t bank = 0) {
        assert(job.check_slot(fs, fs.epoch(), kind, slot_of(kind, slot), now, project, bank) == FatStatus::pending);
        return run();
    }
    FatStatus delete_pattern(uint16_t slot, uint8_t project = 0, uint8_t bank = 0) {
        assert(job.delete_pattern(fs, fs.epoch(), Kind::acid_pattern, slot, now, project, bank) == FatStatus::pending);
        return run();
    }
};
}
#endif
