/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "fat32_presets.h"
#include "preset_storage.h"
#include "preset_storage_workspace.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace {
using namespace slate;
using namespace slate::fat32_test;
using preset::Candidate;
using preset::StorageJob;
constexpr uint8_t second_project = 1;

struct Exercise {
    explicit Exercise(unsigned cluster_sectors = 2) : disk(cluster_sectors) {}
    Device disk;
    Fat32 fs;
    FatHandle h{};
    uint32_t now = UINT32_MAX - 9000;
    void step() { now += 100; fs.step(disk, now); }
    FatStatus run() {
        step();
        for (unsigned i = 0; i < 400000 && fs.status() == FatStatus::pending; ++i) step();
        return fs.status();
    }
    void mount() { assert(run() == FatStatus::ready); }
    FatStatus browse(Kind kind = Kind::program, unsigned slot = 1, uint8_t project = 0, uint8_t bank = 0) {
        fs.browse(disk.media.epoch, kind, uint16_t(slot), now, h, project, bank);
        return run();
    }
    FatStatus open(Kind kind, unsigned slot, uint8_t project = 0, uint8_t bank = 0) {
        fs.open(disk.media.epoch, kind, uint16_t(slot), now, h, project, bank);
        return run();
    }
    void file(Kind kind, unsigned slot, uint8_t project = 0, uint8_t bank = 0) {
        assert(open(kind, slot, project, bank) == FatStatus::bytes);
        std::vector<uint8_t> bytes;
        while (fs.status() == FatStatus::bytes) {
            uint8_t part[73]{};
            auto n = fs.read(h, part, sizeof(part));
            assert(n && n <= sizeof(part));
            bytes.insert(bytes.end(), part, part + n);
            run();
        }
        assert(fs.status() == FatStatus::end && bytes == synthetic(kind, slot, project, bank));
        assert(fs.close(h) && !fs.close(h));
    }
};

SLATE_TEST(mount_media_readiness) {
    Exercise x;
    x.disk.failed_reads_remaining = 3;
    x.step();
    x.step();
    x.step();
    assert(x.fs.status() == FatStatus::pending && x.disk.requests.size() == 1);
    x.mount();
    assert(x.disk.failed_reads_remaining == 0 && x.disk.writes == 0);
    x.disk.failed_reads_remaining = 1;
    assert(x.browse() == FatStatus::io);

    Exercise unavailable;
    unavailable.disk.failed_reads_remaining = 100;
    const auto start = unavailable.now;
    assert(unavailable.run() == FatStatus::timeout);
    assert(unavailable.now - start <= fat::mount_us && unavailable.disk.writes == 0);
    ++unavailable.disk.media.epoch;
    unavailable.disk.failed_reads_remaining = 0;
    unavailable.mount();
}

void full_key(unsigned cluster_sectors) {
    Exercise x(cluster_sectors);
    x.mount();
    for (auto kind : {Kind::program, Kind::config, Kind::acid_pattern}) {
        const unsigned slots = kind == Kind::config ? 1 : 128;
        for (unsigned offset = 0; offset < slots; offset += 16) {
            const unsigned slot = kind == Kind::config ? 0 : offset + 1;
            const auto status = x.browse(kind, slot);
            if (status != FatStatus::page)
                std::fprintf(stderr, "browse failed: cluster_sectors=%u kind=%u slot=%u status=%u\n",
                             cluster_sectors, static_cast<unsigned>(kind), slot, static_cast<unsigned>(status));
            assert(status == FatStatus::page);
            FatPage p{};
            assert(x.fs.page(x.h, p));
            assert(p.occupied == (kind == Kind::config ? 1 : 0xffff));
        }
    }
    // A Project file holds its one record, addressed by slot one.
    assert(x.browse(Kind::project, 1) == FatStatus::page);
    FatPage record{};
    assert(x.fs.page(x.h, record) && record.occupied == 1);
    x.file(Kind::program, 128);
    x.file(Kind::project, 1);
    x.file(Kind::config, 0);
    x.file(Kind::acid_pattern, 128);
    // The second project's Program bank is separate content, and its other files are absent.
    x.file(Kind::program, 128, second_project);
    x.file(Kind::program, 1, second_project);
    assert(x.open(Kind::acid_pattern, 1, second_project) == FatStatus::missing);
    assert(x.open(Kind::project, 1, second_project) == FatStatus::missing);
    assert(x.open(Kind::program, 1, preset::project_count - 1) == FatStatus::missing);
    // A browse of an absent file reports an empty page.
    FatPage absent{};
    assert(x.browse(Kind::acid_pattern, 1, second_project) == FatStatus::page && x.fs.page(x.h, absent) &&
           absent.occupied == 0);
    x.disk.install(Kind::program, 128, {}, true);
    assert(x.browse(Kind::program, 113) == FatStatus::page);
    FatPage sparse{};
    assert(x.fs.page(x.h, sparse) && sparse.occupied == 0x7fff);
    assert(x.open(Kind::program, 128) == FatStatus::missing);
}

SLATE_TEST(ranges) {
    Exercise x;
    x.mount();
    FatHandle handle{};
    const auto epoch = x.disk.media.epoch;
    assert(x.fs.open(epoch, Kind::program, 0, x.now, handle) == FatStatus::range);
    assert(x.fs.open(epoch, Kind::program, preset::slot_max + 1, x.now, handle) == FatStatus::range);
    assert(x.fs.open(epoch, Kind::project, 2, x.now, handle) == FatStatus::range);
    assert(x.fs.open(epoch, Kind::config, 1, x.now, handle) == FatStatus::range);
    assert(x.fs.open(epoch, Kind::program, 1, x.now, handle, preset::project_count) == FatStatus::range);
    for (const auto kind : {Kind::program, Kind::acid_pattern})
        assert(x.fs.open(epoch, kind, 1, x.now, handle, 0, preset::bank_count) == FatStatus::range);
    // Project and Config admit bank zero only.
    for (const auto kind : {Kind::project, Kind::config})
        assert(x.fs.open(epoch, kind, kind == Kind::config ? 0 : 1, x.now, handle, 0, 1) == FatStatus::range);
    assert(x.fs.scan_banks(epoch, Kind::project, 0, x.now, handle, nullptr) == FatStatus::range);
    assert(x.fs.scan_banks(epoch, Kind::acid_pattern, preset::project_count, x.now, handle, nullptr) ==
           FatStatus::range);
    assert(x.fs.open(epoch, static_cast<Kind>(0), 1, x.now, handle) == FatStatus::range);
    assert(x.disk.writes == 0);
}

SLATE_TEST(damaged) {
    for (unsigned fault = 0; fault < 16; ++fault) {
        Exercise x;
        auto& d = x.disk;
        auto* p = d.entry(project_dir(0), project_entries - 1 - static_cast<unsigned>(Kind::project));
        switch (fault) {
        case 0: dword(d.blocks[0].data() + 458, UINT32_MAX); break;
        case 1: d.blocks[start][13] = 3; break;
        case 2: dword(d.blocks[start].data() + 36, UINT32_MAX); break;
        case 3: dword(d.blocks[start].data() + 36, 1); break;
        case 4: d.blocks[0][466] = 12; break;
        case 5: d.link(1, 0, 1); break;
        case 6: d.link(root, root); break;
        case 7: d.link(slate_dir, slate_dir + 6, 1); break;
        case 8: d.link(head(Kind::project), end); break;
        case 9: d.link(head(Kind::project), head(Kind::project)); break;
        case 10: d.link(head(Kind::project), config_head); break;
        case 11: d.link(head(Kind::project), clusters + 2); break;
        case 12: dword(p + 28, capacity(Kind::project) * 512 + 1); break;
        case 13: word(p + 26, slate_dir); break;
        case 14: std::memcpy(d.entry(project_dir(0), 2), p, 32); break;
        case 15: word(d.entry(projects_dir, projects_entries - 1) + cluster_low_offset, slate_dir); break;
        }
        if (fault < 7) {
            assert(x.run() == (fault < 5 ? FatStatus::unsupported : FatStatus::damaged));
        } else {
            x.mount();
            assert(x.open(Kind::project, 1) == FatStatus::damaged);
        }
    }
    Exercise pattern_size;
    auto* pattern_entry = pattern_size.disk.entry(bank_dir(0, 0),
                                                  bank_entries - 1 - static_cast<unsigned>(Kind::acid_pattern));
    dword(pattern_entry + 28, capacity(Kind::acid_pattern) * msc_sector_bytes + 1);
    pattern_size.mount();
    assert(pattern_size.open(Kind::acid_pattern, 128) == FatStatus::damaged);
    // Every directory level stops at its scan bound.
    struct Level { uint32_t first; unsigned entries; Kind kind; uint8_t project; };
    for (const auto level : {Level{root, root_entries, Kind::program, 0}, Level{slate_dir, slate_entries, Kind::config, 0},
                             Level{projects_dir, projects_entries, Kind::program, 0},
                             Level{project_dir(0), project_entries, Kind::program, 0},
                             Level{group_dir(0, 0), group_entries, Kind::acid_pattern, 0},
                             Level{bank_dir(0, 0), bank_entries, Kind::acid_pattern, 0}}) {
        Exercise x;
        const unsigned last = level.entries / x.disk.entries_per_cluster() - 1;
        x.disk.link(dir_cluster(level.first, last), 899);
        if (level.first == root) assert(x.run() == FatStatus::limit);
        else {
            x.mount();
            assert(x.browse(level.kind, level.kind == Kind::config ? 0 : 1, level.project) == FatStatus::limit);
        }
        FatPage p{};
        assert(!x.fs.page(x.h, p));
    }
}

SLATE_TEST(supported_geometry) {
    Device disk;
    FatVolume volume{};
    auto& mbr = disk.blocks[0];
    auto& boot = disk.blocks[start];
    mbr[450] = 11;
    for (uint8_t sectors : {1, 2, 4, 8, 16, 32, 64}) {
        const uint32_t total = data - start + sectors * clusters;
        dword(mbr.data() + 458, total);
        dword(boot.data() + 32, total);
        boot[13] = sectors;
        assert(volume.partition_table(mbr.data(), start + total - 1));
        assert(volume.boot_sector(boot.data()));
        assert(volume.cluster_lba(clusters + 1) + sectors - 1 == start + total - 1);
        assert(!volume.contains(clusters + 2));
    }
}

SLATE_TEST(replace_during_read) {
    for (const auto kind : {Kind::project, Kind::acid_pattern}) {
        Exercise x;
        x.mount();
        x.fs.open(1, kind, 1, x.now, x.h);
        x.step();
        assert(x.disk.command.identity);
        x.disk.wait = true;
        x.disk.media.state = MediaState::absent;
        x.step();
        ++x.disk.media.epoch;
        x.disk.media.state = MediaState::ready;
        x.disk.entry(root, 0)[0] = 0;
        x.step();
        uint8_t byte{};
        assert(!x.fs.read(x.h, &byte, 1));
        x.disk.wait = false;
        x.mount();
        assert(x.open(kind, 1) == FatStatus::missing);
    }
}

SLATE_TEST(media_changes) {
    Exercise x;
    x.disk.media.state = MediaState::absent;
    assert(x.run() == FatStatus::absent);
    x.disk.media.state = MediaState::ready;
    x.mount();
    assert(x.browse() == FatStatus::page);
    auto old_page = x.h;
    x.fs.open(1, Kind::project, 1, x.now, x.h);
    x.step();
    const auto old = x.h;
    x.disk.wait = true;
    FatHandle concurrent{};
    assert(x.fs.browse(1, Kind::config, 0, x.now, concurrent) == FatStatus::busy);
    x.now += Fat32::job_duration_us;
    x.step();
    assert(x.fs.status() == FatStatus::timeout);
    ++x.disk.media.epoch;
    x.disk.entry(root, 0)[0] = 0;
    x.disk.wait = false;
    x.mount();
    FatPage p{};
    assert(!x.fs.page(old_page, p) && !x.fs.close(old));
    assert(x.browse() == FatStatus::page && x.fs.page(x.h, p) && !p.occupied);
    assert(x.open(Kind::project, 1) == FatStatus::missing);
    ++x.disk.media.epoch;
    x.disk.entry(root, 0)[0] = 0xe5;
    x.mount();
    x.fs.open(x.fs.epoch(), Kind::program, 1, x.now, x.h);
    x.step();
    x.disk.stale = true;
    assert(x.run() == FatStatus::stale);
    x.disk.stale = false;
    assert(x.open(Kind::project, 1) == FatStatus::bytes);
    x.disk.media.state = MediaState::absent;
    x.step();
    uint8_t byte{};
    assert(!x.fs.read(x.h, &byte, 1) && !x.fs.close(x.h));
    x.disk.media.state = MediaState::ready;
    ++x.disk.media.epoch;
    x.now = UINT32_MAX - 500000;
    x.disk.wait = true;
    x.step();
    x.now += 2500000;
    x.step();
    assert(x.fs.status() == FatStatus::timeout);
}


SLATE_TEST(separate_projects) {
    Candidate sub{}, acid{}, recalled{};
    assert(preset::initialize_candidate(sub, Kind::program));
    assert(preset::initialize_candidate(acid, Kind::program, EngineId::acid));
    Device disk(1);
    constexpr uint16_t slot = 128;
    const auto first = encode(sub, Kind::program, slot);
    const auto second = encode(acid, Kind::program, slot);
    disk.install(Kind::program, slot, first, true, 0);
    disk.install(Kind::program, slot, second, true, second_project);
    const auto metadata = disk.blocks[data];
    Presets jobs(disk);
    assert(jobs.recall(Kind::program, slot, recalled, second_project) == FatStatus::loaded);
    assert(recalled.sounds[0].engine == EngineId::acid);
    {
        const auto started = jobs.now;
        assert(jobs.recall(Kind::project, 1, recalled, second_project) == FatStatus::missing);
        assert(jobs.now - started < Fat32::job_duration_us && jobs.fs.status() == FatStatus::ready);
        assert(encode(recalled, Kind::program, slot) == second && disk.writes == 0);
    }
    assert(jobs.save(Kind::program, slot, sub, second_project) == FatStatus::saved);
    assert(disk.blocks[data] == metadata);
    Presets rebooted(disk);
    assert(rebooted.recall(Kind::program, slot, recalled) == FatStatus::loaded);
    assert(encode(recalled, Kind::program, slot) == first);
    assert(rebooted.recall(Kind::program, slot, recalled, second_project) == FatStatus::loaded);
    assert(recalled.sounds[0].engine == EngineId::subtractive);
    FatHandle handle{};
    assert(rebooted.fs.open(rebooted.fs.epoch(), Kind::program, slot, rebooted.now, handle,
                            preset::project_count) == FatStatus::range);
}

// A recall reads each FAT sector of a long record chain a bounded number of times. Both copies answer for every link.
SLATE_TEST(record_chain_links) {
    Candidate program{}, recalled{};
    assert(preset::initialize_candidate(program, Kind::program));
    Device disk(1);
    constexpr uint8_t project = preset::project_count - 1;
    disk.project_folder(project);
    const auto fat = [&](uint32_t cluster, unsigned copy) {
        return disk.blocks[first_fat + copy * fat_size + cluster / 128].data() + 4 * (cluster % 128);
    };
    std::vector<uint32_t> chain;
    std::vector<bool> used(fat_size * 128);
    for (uint32_t c = 0; c < used.size(); ++c) used[c] = le32(fat(c, 0)) != 0;
    Presets jobs(disk);
    assert(jobs.save(Kind::program, 1, program, project) == FatStatus::saved);
    for (uint32_t c = 0; c < used.size(); ++c) if (!used[c] && le32(fat(c, 0)) != 0) chain.push_back(c);
    assert(chain.size() > 256);
    disk.requests.clear();
    assert(jobs.recall(Kind::program, 1, recalled, project) == FatStatus::loaded);
    // Two reads per cluster would exceed this bound.
    assert(disk.requests.size() < chain.size());
    for (size_t i = 0; i < chain.size(); i += 17) {
        auto* mirror = fat(chain[i], 1);
        const auto link = le32(mirror);
        dword(mirror, link == chain[0] ? chain[1] : chain[0]);
        assert(jobs.recall(Kind::program, 1, recalled, project) == FatStatus::damaged);
        dword(mirror, link);
    }
    assert(jobs.recall(Kind::program, 1, recalled, project) == FatStatus::loaded);
}

// SLATE/PROJ holds every project folder within its scan bound; the last project keeps its own Programs.
SLATE_TEST(every_project_folder) {
    Candidate sub{}, acid{}, recalled{};
    assert(preset::initialize_candidate(sub, Kind::program));
    assert(preset::initialize_candidate(acid, Kind::program, EngineId::acid));
    Device disk(1);
    for (unsigned project = populated_projects; project < preset::project_count; ++project) disk.project_folder(project);
    constexpr uint8_t last = preset::project_count - 1;
    assert(Device::project_name(last) == "P127       ");
    Presets jobs(disk);
    assert(jobs.recall(Kind::program, 1, recalled, last) == FatStatus::missing);
    assert(jobs.save(Kind::program, 1, acid, last) == FatStatus::saved);
    assert(jobs.save(Kind::program, 1, sub, last - 1) == FatStatus::saved);
    Presets rebooted(disk);
    assert(rebooted.recall(Kind::program, 1, recalled, last) == FatStatus::loaded);
    assert(recalled.sounds[0].engine == EngineId::acid);
    assert(rebooted.recall(Kind::program, 1, recalled, last - 1) == FatStatus::loaded);
    assert(recalled.sounds[0].engine == EngineId::subtractive);
    std::puts("PASS every project folder: P000-P127 within the PROJ scan bound and separate Program libraries");
}

SLATE_TEST(first_save) {
    auto disk = blank_key();
    // A full root cluster and occupied alternating clusters force directory growth and fragmented files.
    for (unsigned i = 0; i < disk.entries_per_cluster(); ++i)
        std::memcpy(disk.entry(root, i), "UNOWNED TXT", 11);
    const auto root_data = disk.blocks[disk.sector(root)];
    for (uint32_t c = 4; c < 2000; c += 2) disk.link(c, end);
    Presets jobs(disk);
    Candidate source{}, result{};
    for (auto kind : {Kind::program, Kind::project, Kind::config, Kind::acid_pattern}) {
        assert(preset::initialize_candidate(source, kind));
        const uint16_t slot = kind == Kind::config ? 0 : kind == Kind::project ? 1 : preset::slot_max;
        assert(jobs.recall(kind, slot, result, 3) == FatStatus::missing);
        assert(jobs.save(kind, slot, source, 3) == FatStatus::saved);
        Presets rebooted(disk);
        assert(rebooted.recall(kind, slot, result, 3) == FatStatus::loaded);
        assert(encode(source, kind, slot) == encode(result, kind, slot));
        const auto writes = disk.writes;
        assert(rebooted.save(kind, slot, source, 3) == FatStatus::saved && disk.writes == writes + span(kind));
        if (slot > 1) assert(rebooted.recall(kind, slot - 1, result, 3) == FatStatus::missing);
        // Another project's file of the same kind stays absent.
        if (kind != Kind::config) assert(rebooted.recall(kind, slot, result, 4) == FatStatus::missing);
    }
    assert(disk.blocks[disk.sector(root)] == root_data);
    for (uint32_t c = 4; c < 2000; c += 2)
        assert(FatVolume::terminal(FatVolume::link(disk.blocks[first_fat + c / 128].data(), c)));
}

SLATE_TEST(desktop_volume) {
    auto disk = blank_key();
    std::map<uint32_t, Block> volume;
    for (const auto& entry : disk.blocks)
        if (entry.first >= start) volume[entry.first - start] = entry.second;
    disk.blocks.swap(volume);
    disk.media.last_lba -= start;
    auto* boot = disk.blocks[0].data();
    dword(boot + 28, 0); word(boot + 48, 1); word(boot + 50, 6);
    disk.blocks[6] = disk.blocks[0];
    Block info{};
    dword(info.data(), 0x41615252); dword(info.data() + 484, 0x61417272);
    dword(info.data() + 488, clusters - 1); dword(info.data() + 492, 3); dword(info.data() + 508, 0xaa550000);
    disk.blocks[1] = disk.blocks[7] = info;
    Candidate source{}, result{};
    assert(preset::initialize_candidate(source, Kind::config));
    Presets first(disk);
    assert(first.save(Kind::config, 0, source) == FatStatus::saved);
    dword(info.data() + 488, UINT32_MAX); dword(info.data() + 492, UINT32_MAX);
    assert(disk.blocks[1] == info && disk.blocks[7] == info && disk.blocks[0] == disk.blocks[6]);
    Presets remounted(disk);
    assert(remounted.recall(Kind::config, 0, result) == FatStatus::loaded);
    disk = blank_key();
    for (uint32_t c = 2; c < clusters + 2; ++c) disk.link(c, end);
    const auto before = disk.blocks;
    Presets full(disk);
    assert(full.save(Kind::config, 0, source) == FatStatus::full);
    assert(disk.writes == 0 && disk.blocks == before);
}

SLATE_TEST(fixed_slot_io) {
    for (auto kind : {Kind::program, Kind::project, Kind::config, Kind::acid_pattern}) {
        Device disk(1);
        Presets jobs(disk);
        Candidate source{}, result{};
        assert(preset::initialize_candidate(source, kind));
        const uint16_t slot = kind == Kind::config ? 0 : kind == Kind::project ? 1 : preset::slot_max;
        const auto before = disk.blocks;
        disk.requests.clear();
        assert(jobs.save(kind, slot, source) == FatStatus::saved);
        assert(disk.writes == span(kind));
        auto expected = before;
        const auto record = encode(source, kind, slot);
        for (unsigned i = 0; i < span(kind); ++i) {
            Block sector{};
            const auto offset = i * sector.size();
            if (offset < record.size())
                std::copy_n(record.begin() + offset, std::min(sector.size(), record.size() - offset), sector.begin());
            const auto lba = disk.file_sector(kind, slot, true, i);
            expected[lba] = sector;
            assert(disk.requests[disk.requests.size() - span(kind) + i] == std::make_pair(Device::Command::write, lba));
            assert(std::find(disk.requests.begin(), disk.requests.end(),
                             std::make_pair(Device::Command::read, lba)) == disk.requests.end());
        }
        assert(disk.blocks == expected);
        Presets rebooted(disk);
        assert(rebooted.recall(kind, slot, result) == FatStatus::loaded && encode(result, kind, slot) == record);
        if (kind == Kind::project) {
            // The first write publishes the new header. The rest of the record still contains the old phrase.
            auto& phrase = source.phrases[1];
            phrase.length = linear_phrase_capacity;
            std::fill_n(phrase.steps, phrase.length, SequencerRuntime::default_note());
            disk.fail_write = disk.writes + 2;
            assert(rebooted.save(kind, slot, source) == FatStatus::write_fail);
            Presets remounted(disk);
            assert(remounted.recall(kind, slot, result) == FatStatus::damaged);
        }
        disk.protect = true;
        assert(rebooted.save(kind, slot, source) == FatStatus::read_only);
        disk.protect = false;
        disk.fail_write = disk.writes + 1;
        assert(rebooted.save(kind, slot, source) == FatStatus::write_fail);
        disk.link(head(kind), 0);
        const auto writes = disk.writes;
        assert(rebooted.save(kind, slot, source) == FatStatus::damaged && disk.writes == writes);
    }
}

SLATE_TEST(pattern_catalog_slot_lifecycle) {
    Device disk(1);
    constexpr uint16_t slot = preset::slot_max;
    disk.install(Kind::acid_pattern, slot, {}, true);
    Presets jobs(disk);
    Candidate source{}, recalled{};
    assert(preset::initialize_candidate(source, Kind::acid_pattern));
    source.pattern_name = {"Pattern A"};
    source.pattern.pitch[0] = acid_pack_pitch(7, 2, true, true);
    assert(jobs.check(Kind::acid_pattern, slot) == FatStatus::missing);
    assert(jobs.save(Kind::acid_pattern, slot, source) == FatStatus::saved);
    assert(jobs.check(Kind::acid_pattern, slot) == FatStatus::occupied);
    assert(jobs.recall(Kind::acid_pattern, slot, recalled) == FatStatus::loaded);
    assert(std::strcmp(recalled.pattern_name.text, "Pattern A") == 0);
    assert(preset::pattern_payload_crc32(recalled.pattern) == preset::pattern_payload_crc32(source.pattern));

    const auto lba = disk.file_sector(Kind::acid_pattern, slot, true);
    const auto record = disk.blocks[lba];
    disk.fail_write = disk.writes + 1;
    assert(jobs.delete_pattern(slot) == FatStatus::write_fail);
    assert(disk.blocks[lba] == record);
    disk.fail_write = 0;
    const auto writes = disk.writes;
    assert(jobs.delete_pattern(slot) == FatStatus::deleted);
    assert(disk.writes == writes + 1 && disk.blocks[lba] == Block{});
    assert(jobs.check(Kind::acid_pattern, slot) == FatStatus::missing);
    assert(jobs.recall(Kind::acid_pattern, slot, recalled) == FatStatus::missing);

    assert(jobs.save(Kind::acid_pattern, slot, source) == FatStatus::saved);
    assert(disk.blocks[lba] == record);
}

const uint8_t* find_entry(const Device& disk, uint32_t first, const char* name) {
    const unsigned per_cluster = disk.entries_per_cluster();
    for (uint32_t cluster = first;;) {
        for (unsigned index = 0; index < per_cluster; ++index) {
            const auto block = disk.blocks.find(disk.sector(cluster) + index / 16);
            if (block == disk.blocks.end()) return nullptr;
            const auto* entry = block->second.data() + index % 16 * 32;
            if (!entry[0]) return nullptr;
            if (std::memcmp(entry, name, 11) == 0) return entry;
        }
        const auto link = le32(disk.blocks.at(first_fat + cluster / 128).data() + 4 * (cluster % 128)) & end;
        if (FatVolume::terminal(link)) return nullptr;
        cluster = link;
    }
}
uint32_t entry_cluster(const uint8_t* entry) {
    return (uint32_t{le16(entry + cluster_high_offset)} << 16) | le16(entry + cluster_low_offset);
}

// Returns the entry reached by the folder names from the root, or null.
const uint8_t* find_path(const Device& disk, std::initializer_list<const char*> names) {
    const uint8_t* found = nullptr;
    uint32_t cluster = root;
    for (const auto* folder : names) {
        found = find_entry(disk, cluster, folder);
        if (!found) return nullptr;
        cluster = entry_cluster(found);
    }
    return found;
}
constexpr const char* slate_name = "SLATE      ";

// Creates a pattern file in a fresh project and checks the folder chain and its parent links.
SLATE_TEST(project_folders) {
    Candidate program{}, pattern{}, recalled{};
    assert(preset::initialize_candidate(program, Kind::program));
    assert(preset::initialize_candidate(pattern, Kind::acid_pattern));
    pattern.pattern_name = {"Folder"};
    pattern.pattern.pitch[0] = acid_pack_pitch(3, 1, true, false);
    constexpr uint16_t slot = 5;
    constexpr uint8_t project = 7;
    auto disk = blank_key();
    Presets jobs(disk);
    assert(jobs.recall(Kind::acid_pattern, slot, recalled, project) == FatStatus::missing && disk.writes == 0);
    assert(jobs.save(Kind::acid_pattern, slot, pattern, project) == FatStatus::saved);

    const auto* slate = find_entry(disk, root, "SLATE      ");
    assert(slate && slate[11] == 0x10 && le32(slate + 28) == 0);
    const auto slate_cluster = entry_cluster(slate);
    const auto* projects = find_entry(disk, slate_cluster, preset::projects_folder);
    assert(projects && projects[11] == 0x10);
    const auto projects_cluster = entry_cluster(projects);
    // Each created folder links itself and its parent; the root's child records no parent cluster.
    uint32_t parent_cluster = projects_cluster;
    for (const char* level : {"P007       ", "G00        ", "B000       "}) {
        const auto* folder = find_entry(disk, parent_cluster, level);
        assert(folder && folder[11] == 0x10 && le32(folder + 28) == 0);
        const auto folder_cluster = entry_cluster(folder);
        const auto* self = find_entry(disk, folder_cluster, ".          ");
        const auto* parent = find_entry(disk, folder_cluster, "..         ");
        assert(self && parent && entry_cluster(self) == folder_cluster && entry_cluster(parent) == parent_cluster);
        parent_cluster = folder_cluster;
    }
    assert(entry_cluster(find_entry(disk, projects_cluster, "..         ")) == slate_cluster);
    assert(entry_cluster(find_entry(disk, slate_cluster, "..         ")) == 0);
    const auto* file = find_entry(disk, parent_cluster, preset::pattern_file(Kind::acid_pattern));
    assert(file && le32(file + 28) == capacity(Kind::acid_pattern) * msc_sector_bytes);
    assert(!find_entry(disk, parent_cluster, preset::program_file));

    Presets rebooted(disk);
    assert(rebooted.recall(Kind::acid_pattern, slot, recalled, project) == FatStatus::loaded);
    assert(std::strcmp(recalled.pattern_name.text, "Folder") == 0);
    assert(encode(recalled, Kind::acid_pattern, slot) == encode(pattern, Kind::acid_pattern, slot));
    assert(rebooted.recall(Kind::acid_pattern, slot, recalled, 0) == FatStatus::missing);
    assert(rebooted.recall(Kind::program, slot, recalled, project) == FatStatus::missing);
    assert(rebooted.save(Kind::program, slot, program, project) == FatStatus::saved);
    assert(rebooted.recall(Kind::program, slot, recalled, project) == FatStatus::loaded);
    assert(rebooted.delete_pattern(slot, project) == FatStatus::deleted);
    assert(rebooted.recall(Kind::acid_pattern, slot, recalled, project) == FatStatus::missing);

    // A regular file named like a folder level is damaged media, never a container.
    for (const unsigned depth : {2u, 3u, 4u, 5u}) {
        auto shadowed = blank_key();
        Presets seed(shadowed);
        assert(seed.save(Kind::acid_pattern, slot, pattern) == FatStatus::saved);
        const std::array<const char*, 5> chain{slate_name, preset::projects_folder, "P000       ", "G00        ",
                                              "B000       "};
        uint32_t cluster = root;
        const uint8_t* parent_entry = nullptr;
        for (unsigned level = 0; level < depth; ++level) {
            parent_entry = find_entry(shadowed, cluster, chain[level]);
            assert(parent_entry);
            cluster = entry_cluster(parent_entry);
        }
        const_cast<uint8_t*>(parent_entry)[11] = 0x20;
        Presets blocked(shadowed);
        const auto writes = shadowed.writes;
        assert(blocked.recall(Kind::acid_pattern, slot, recalled) == FatStatus::damaged);
        assert(blocked.save(Kind::acid_pattern, slot, pattern) == FatStatus::damaged && shadowed.writes == writes);
    }

    // LINEAR patterns use their own file; a phrase round-trips and an empty phrase is not a record.
    Candidate phrase{}, restored{};
    assert(preset::initialize_candidate(phrase, Kind::linear_pattern));
    auto linear_key = blank_key();
    Presets linear(linear_key);
    const auto empty_writes = linear_key.writes;
    assert(linear.job.save(linear.fs, linear.fs.epoch(), Kind::linear_pattern, slot, linear.now, phrase, project) ==
           FatStatus::pending);
    const auto empty_result = linear.run();
    assert(empty_result != FatStatus::saved && linear_key.writes == empty_writes);
    phrase.pattern_name = {"Walk"};
    phrase.phrases[0].length = 3;
    phrase.phrases[0].steps[0] = {LinearStepKind::note, 7, 100};
    phrase.phrases[0].steps[1] = {LinearStepKind::tie, 0, 100};
    phrase.phrases[0].steps[2] = {LinearStepKind::note, -5, 64};
    assert(linear.save(Kind::linear_pattern, slot, phrase, project) == FatStatus::saved);
    Presets reread(linear_key);
    assert(reread.recall(Kind::linear_pattern, slot, restored, project) == FatStatus::loaded);
    assert(std::strcmp(restored.pattern_name.text, "Walk") == 0 && restored.phrases[0].length == 3);
    assert(encode(restored, Kind::linear_pattern, slot) == encode(phrase, Kind::linear_pattern, slot));
    assert(reread.recall(Kind::acid_pattern, slot, recalled, project) == FatStatus::missing);
    std::puts("PASS project folders: SLATE/PROJ/Pppp creation, parent links, isolation and bounds");
}

constexpr unsigned bank_bitmap_bytes = preset::bank_count / CHAR_BIT;

// Scans the project's bank folders and returns the final status, bitmap and populated count.
struct BankScan {
    FatStatus status;
    std::array<uint8_t, bank_bitmap_bytes> bitmap;
    uint16_t count;
};
BankScan scan_banks(Exercise& x, Kind kind, uint8_t project, bool with_bitmap = true) {
    BankScan result{};
    assert(x.fs.scan_banks(x.disk.media.epoch, kind, project, x.now, x.h, with_bitmap ? result.bitmap.data() : nullptr) ==
           FatStatus::pending);
    result.status = x.run();
    FatPage page{};
    result.count = x.fs.page(x.h, page) ? page.occupied : 0;
    return result;
}

// One scan reports every populated bank of the project and its group folders.
SLATE_TEST(bank_scan) {
    constexpr auto kind = Kind::linear_pattern;
    constexpr unsigned index = static_cast<unsigned>(kind), duplicate = 0;
    for (const unsigned cluster_sectors : {1u, 2u}) {
        Exercise x(cluster_sectors);
        auto& d = x.disk;
        d.bank_folder(0, 1);
        d.bank_folder(0, 17);
        d.container(kind, index, true, 0, 0);
        d.container(kind, index, true, 0, 17);
        d.container(kind, index, true, second_project, 0);
        d.container(Kind::acid_pattern, static_cast<unsigned>(Kind::acid_pattern), true, 0, 17);
        x.mount();
        auto programs = scan_banks(x, Kind::program, 0);
        assert(programs.count == 1 && programs.bitmap[0] == 0x01);
        auto linear = scan_banks(x, kind, 0);
        assert(linear.status == FatStatus::page && linear.count == 2);
        assert(linear.bitmap[0] == 0x01 && linear.bitmap[2] == 0x02);
        for (unsigned i = 0; i < bank_bitmap_bytes; ++i) assert(i == 0 || i == 2 || linear.bitmap[i] == 0);
        // Bank 1 holds a folder without a file and does not count.
        auto acid = scan_banks(x, Kind::acid_pattern, 0);
        assert(acid.count == 2 && acid.bitmap[0] == 0x01 && acid.bitmap[2] == 0x02);
        assert(scan_banks(x, Kind::euclidean_pattern, 0).count == 0);
        // A null bitmap stops at the first match; another project and an unpopulated project scan separately.
        assert(scan_banks(x, kind, 0, false).count == 1);
        auto other = scan_banks(x, kind, second_project);
        assert(other.count == 1 && other.bitmap[0] == 0x01);
        auto absent = scan_banks(x, kind, 9);
        assert(absent.status == FatStatus::page && absent.count == 0);
        // A file of the wrong size is not a populated bank.
        auto* file = d.entry(bank_dir(0, 17), bank_entries - 1 - index);
        dword(file + 28, capacity(kind) * msc_sector_bytes + 1);
        auto resized = scan_banks(x, kind, 0);
        assert(resized.count == 1 && resized.bitmap[0] == 0x01 && resized.bitmap[2] == 0);
        // A duplicate file or bank folder is damaged media, never a second populated bank.
        dword(file + 28, capacity(kind) * msc_sector_bytes);
        d.container(kind, duplicate, true, 0, 17);
        assert(scan_banks(x, kind, 0).status == FatStatus::damaged);
        d.entry(bank_dir(0, 17), bank_entries - 1 - duplicate)[0] = 0xe5;
        auto* bank_entry = d.entry(group_dir(0, 0), group_entries - 1 - 1);
        auto* copy = d.entry(group_dir(0, 0), group_entries - 1 - 2);
        std::memcpy(copy, bank_entry, 32);
        assert(scan_banks(x, kind, 0).status == FatStatus::damaged);
        copy[0] = 0xe5;
        assert(scan_banks(x, kind, 0).count == 2);
        // Directories cut off at their scan bound stop the scan.
        d.link(dir_cluster(group_dir(0, 0), group_entries / d.entries_per_cluster() - 1), 899);
        assert(scan_banks(x, kind, 0).status == FatStatus::limit);
    }
    std::puts("PASS bank scan: one-pass occupancy bitmap, null bitmap, sizes, duplicates and bounds");
}

// Creates one group and bank folder per save, only for the saved bank, and never leaves orphan folders.
SLATE_TEST(bank_folders) {
    Candidate program{}, pattern{}, recalled{};
    assert(preset::initialize_candidate(program, Kind::program));
    assert(preset::initialize_candidate(pattern, Kind::acid_pattern));
    auto disk = blank_key();
    Presets jobs(disk);
    constexpr uint8_t project = 5;
    constexpr const char* chain[] = {slate_name, preset::projects_folder, "P005       "};
    const auto* acid = preset::pattern_file(Kind::acid_pattern);
    assert(jobs.recall(Kind::acid_pattern, 3, recalled, project, 17) == FatStatus::missing && disk.writes == 0);
    assert(jobs.save(Kind::acid_pattern, 3, pattern, project, 17) == FatStatus::saved);
    assert(find_path(disk, {chain[0], chain[1], chain[2], "G01        ", "B017       ", acid}));
    assert(!find_path(disk, {chain[0], chain[1], chain[2], "G00        "}));
    assert(jobs.save(Kind::acid_pattern, 4, pattern, project, 16) == FatStatus::saved);
    assert(find_path(disk, {chain[0], chain[1], chain[2], "G01        ", "B016       ", acid}));
    assert(jobs.recall(Kind::acid_pattern, 3, recalled, project, 17) == FatStatus::loaded);
    assert(jobs.recall(Kind::acid_pattern, 4, recalled, project, 16) == FatStatus::loaded);
    assert(jobs.recall(Kind::acid_pattern, 3, recalled, project, 16) == FatStatus::missing);
    assert(jobs.recall(Kind::acid_pattern, 3, recalled, project, 1) == FatStatus::missing);
    assert(jobs.check(Kind::acid_pattern, 3, project, 17) == FatStatus::occupied);
    assert(jobs.check(Kind::acid_pattern, 3, project, 16) == FatStatus::missing);
    assert(jobs.delete_pattern(3, project, 17) == FatStatus::deleted);
    assert(jobs.check(Kind::acid_pattern, 3, project, 17) == FatStatus::missing);
    // Program banks share the Pattern bank folders; the project record stays in the project folder.
    assert(jobs.save(Kind::program, 3, program, project, 17) == FatStatus::saved);
    assert(find_path(disk, {chain[0], chain[1], chain[2], "G01        ", "B017       ", preset::program_file}));
    assert(!find_path(disk, {chain[0], chain[1], chain[2], preset::program_file}));
    assert(jobs.recall(Kind::program, 3, recalled, project, 17) == FatStatus::loaded);
    assert(jobs.recall(Kind::program, 3, recalled, project, 16) == FatStatus::missing);
    assert(jobs.recall(Kind::program, 3, recalled, project) == FatStatus::missing);
    assert(jobs.save(Kind::program, 3, program, project, preset::bank_count - 1) == FatStatus::saved);
    assert(find_path(disk, {chain[0], chain[1], chain[2], "G07        ", "B127       ", preset::program_file}));
    Candidate record{};
    assert(preset::initialize_candidate(record, Kind::project));
    assert(jobs.save(Kind::project, 1, record, project) == FatStatus::saved);
    assert(find_path(disk, {chain[0], chain[1], chain[2], preset::project_file}));

    // A save that cannot allocate its folders and file writes nothing.
    for (const bool new_group : {true, false}) {
        const unsigned folders = new_group ? 5 : 1;
        for (const bool enough : {false, true}) {
            auto full = blank_key();
            Presets seed(full);
            if (!new_group) assert(seed.save(Kind::acid_pattern, 1, pattern, 0, 17) == FatStatus::saved);
            const unsigned file_clusters = capacity(Kind::acid_pattern);
            const unsigned free_clusters = folders + file_clusters - (enough ? 0 : 1);
            const unsigned first_free = 10000;
            for (uint32_t c = 2; c < clusters + 2; ++c) {
                const bool kept = c >= first_free && c < first_free + free_clusters;
                const auto link = le32(full.blocks[first_fat + c / 128].data() + 4 * (c % 128)) & end;
                if (!kept && link == 0) full.link(c, end);
                if (kept) full.link(c, 0);
            }
            const auto before = full.blocks;
            const auto writes = full.writes;
            Presets attempt(full);
            const auto result = attempt.save(Kind::acid_pattern, 1, pattern, 0, new_group ? 17 : 16);
            if (enough) assert(result == FatStatus::saved);
            else assert(result == FatStatus::full && full.writes == writes && full.blocks == before);
        }
    }
    std::puts("PASS bank folders: lazy group and bank creation, per-bank Program and Pattern files and "
              "full-media refusal");
}

SLATE_TEST(storage_workspace_leases) {
    Device disk(1);
    Presets env(disk);
    Candidate candidate{};
    assert(preset::initialize_candidate(candidate, Kind::program));
    PresetStorageWorkspace workspace;

    assert(!workspace.busy());
    assert(!workspace.acquire(StorageWorkspaceOwner::none));
    assert(workspace.borrow_codec(StorageWorkspaceOwner::object_transfer) != nullptr);
    assert(workspace.leased() && workspace.busy());
    assert(!workspace.acquire(StorageWorkspaceOwner::catalog));
    assert(workspace.borrow_codec(StorageWorkspaceOwner::lifecycle) == nullptr);
    assert(workspace.recall(StorageWorkspaceOwner::lifecycle, env.fs, env.fs.epoch(), Kind::program, 1,
                            env.now, candidate) == FatStatus::busy);
    assert(workspace.borrow_codec(StorageWorkspaceOwner::object_transfer) != nullptr);
    workspace.release(StorageWorkspaceOwner::catalog);
    assert(workspace.owner() == StorageWorkspaceOwner::object_transfer);
    workspace.release(StorageWorkspaceOwner::object_transfer);
    assert(!workspace.busy());

    assert(workspace.save(StorageWorkspaceOwner::lifecycle, env.fs, env.fs.epoch(), Kind::program, 1,
                          env.now, candidate) == FatStatus::pending);
    assert(workspace.active() && workspace.owner() == StorageWorkspaceOwner::lifecycle);
    assert(workspace.borrow_codec(StorageWorkspaceOwner::object_transfer) == nullptr);
    assert(workspace.borrow_codec(StorageWorkspaceOwner::lifecycle) == nullptr);
    workspace.release(StorageWorkspaceOwner::lifecycle);
    assert(workspace.active() && workspace.owner() == StorageWorkspaceOwner::lifecycle);
    workspace.cancel_unwritten(StorageWorkspaceOwner::object_transfer, env.fs);
    assert(workspace.active());
    workspace.cancel_unwritten(StorageWorkspaceOwner::lifecycle, env.fs);
    assert(!workspace.active() && !workspace.busy());
}
}

SLATE_TEST(full_key_with_one_and_two_sector_clusters) {
    full_key(1);
    full_key(2);
}
