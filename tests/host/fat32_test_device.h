/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_FAT32_TEST_DEVICE_H
#define SLATE_FAT32_TEST_DEVICE_H

#include "fat32.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace slate::fat32_test {
using preset::Kind;
using Block = std::array<uint8_t, 512>;
constexpr uint32_t start = 2048, reserved = 32, fat_size = 800, first_fat = start + reserved;
constexpr uint32_t data = first_fat + 2 * fat_size, clusters = 101200, end = 0x0fffffff;
constexpr uint32_t key_sectors = data + 2 * clusters;
// Directory chains: the root, SLATE, SLATE/PROJ, SLATE/WAVES, each project folder and each populated group and bank
// folder hold their full scan bound of entries, with the entries of interest at the tail.
constexpr uint32_t root = 2, slate_dir = 100, projects_dir = 200, project_dir_base = 300, project_dir_stride = 10;
constexpr uint32_t waves_dir = 1700;
constexpr uint32_t group_dir_base = 2000, bank_dir_base = 2100, leaf_dir_stride = 12;
constexpr unsigned root_entries = fat::root_limit, slate_entries = fat::slate_limit,
                   projects_entries = fat::library_limit, waves_entries = fat::library_limit, project_entries = fat::project_limit,
                   group_entries = fat::group_limit, bank_entries = fat::bank_limit;
// Project folder entries after the kind containers (indices 0..7) name the group folders.
constexpr unsigned first_group_entry = 8;
constexpr unsigned cluster_high_offset = 20, cluster_low_offset = 26;
constexpr unsigned crc_offset = 16, length_offset = 12;
// Test files hold fragmented data: every other cluster. Each project owns a data region of this many clusters.
constexpr uint32_t region_base = 5000, region_clusters = 5200, waves_data_base = 42000, waves_data_stride = 176,
                   config_head = 90000, max_wave_file_bytes = wavetable_format::maximum_bank_file_bytes;
constexpr unsigned populated_projects = 2;
// Banks a test device can hold per project: bank 0, bank 1 (group 0) and bank 17 (group 1).
constexpr unsigned device_banks = 3, device_groups = 2;
constexpr unsigned bank_ordinal(unsigned bank) { return bank == 0 ? 0 : bank == 1 ? 1 : bank == 17 ? 2 : device_banks; }
static_assert(region_base + populated_projects * device_banks * region_clusters < waves_data_base &&
              waves_data_base + wavetable_format::max_banks * waves_data_stride < config_head &&
              config_head + 2 < clusters);
static_assert(group_dir_base + populated_projects * device_groups * leaf_dir_stride <= bank_dir_base &&
              bank_dir_base + populated_projects * device_banks * leaf_dir_stride < region_base);
static_assert(preset::project_count >= populated_projects);
static_assert(project_dir_base + preset::project_count * project_dir_stride <= waves_dir &&
              waves_dir + 3 * (fat::library_limit / 16) < group_dir_base);
constexpr unsigned span(Kind kind) { return (preset::local_max_bytes(kind) + 511) / 512; }
constexpr unsigned capacity(Kind kind) { return span(kind) * preset::slot_count(kind); }
constexpr unsigned ordinal(Kind kind, unsigned slot) { return (slot ? slot - 1 : 0) * span(kind); }
// A kind's first data cluster inside the project's region.
constexpr uint32_t kind_offset(Kind kind) {
    return kind == Kind::program ? 0 : kind == Kind::project ? 1300 : kind == Kind::acid_pattern ? 1400 :
           kind == Kind::linear_pattern ? 1700 : kind == Kind::euclidean_pattern ? 2000 :
           kind == Kind::bank_name ? 2300 : 0;
}
constexpr uint32_t head(Kind kind, unsigned project = 0, unsigned bank = 0) {
    return kind == Kind::config ? config_head :
           region_base + (project * device_banks + bank_ordinal(preset::banked_kind(kind) ? bank : 0)) * region_clusters +
               kind_offset(kind);
}
// Bank files use disjoint regions sized for the largest supported bank and fragmented chains.
constexpr uint32_t wave_head(unsigned bank) {
    return waves_data_base + bank * waves_data_stride;
}
constexpr uint32_t project_dir(unsigned project) { return project_dir_base + project * project_dir_stride; }
constexpr uint32_t group_dir(unsigned project, unsigned bank) {
    return group_dir_base + (project * device_groups + bank / preset::banks_per_group) * leaf_dir_stride;
}
constexpr uint32_t bank_dir(unsigned project, unsigned bank) {
    return bank_dir_base + (project * device_banks + bank_ordinal(bank)) * leaf_dir_stride;
}
constexpr const char* name(Kind kind) { return preset::kind_file(kind); }
using Bytes = std::vector<uint8_t>;
constexpr uint32_t dir_cluster(uint32_t first, unsigned index) { return first + 3 * index; }

inline void word(uint8_t* p, uint32_t n) { p[0] = uint8_t(n); p[1] = uint8_t(n >> 8); }
inline void dword(uint8_t* p, uint32_t n) { word(p, n); word(p + 2, n >> 16); }
inline Bytes synthetic(Kind kind, unsigned slot, unsigned project = 0, unsigned bank = 0) {
    const auto bytes = preset::local_max_bytes(kind);
    const unsigned index = (static_cast<unsigned>(kind) - 1) * 128 + (slot ? slot - 1 : 0) + 7 * project + 13 * bank;
    Bytes record(bytes);
    for (unsigned i = 0; i < bytes; ++i) record[i] = uint8_t(index + 31 * i + i / 256);
    dword(record.data() + length_offset, bytes - preset::local_header_bytes);
    return record;
}
// Test bank payloads are byte-distinct and aligned to the stream's word-size contract.
inline Bytes wave_bytes(unsigned bank, size_t bytes) {
    Bytes wave(bytes);
    for (size_t i = 0; i < bytes; ++i) wave[i] = uint8_t(bank * 13 + i * 7 + i / 512);
    return wave;
}

struct Device {
    enum class Command { read, write };
    std::map<uint32_t, Block> blocks;
    MscStatus media{MediaState::ready, 1, key_sectors - 1, 500000, 0, 0, true};
    unsigned cluster_sectors;
    unsigned entries_per_cluster() const { return cluster_sectors * 16; }
    uint32_t sector(uint32_t cluster) const { return data + cluster_sectors * (cluster - 2); }
    SectorRequest command{};
    uint32_t sequence{}, lba{}, writes{}, fail_write{};
    std::vector<std::pair<Command, uint32_t>> requests;
    Command operation{};
    Block outgoing{};
    bool wait{}, stale{}, protect{};
    unsigned failed_reads_remaining{};
    MscStatus status() const { return media; }
    SectorStatus read(uint32_t epoch, uint32_t address, uint32_t, SectorRequest& request) {
        return submit(Command::read, epoch, address, request);
    }
    SectorStatus write(uint32_t epoch, uint32_t address, const uint8_t* bytes, uint32_t, SectorRequest& request) {
        if (protect) return SectorStatus::read_only;
        std::copy_n(bytes, outgoing.size(), outgoing.begin());
        return submit(Command::write, epoch, address, request);
    }
    SectorStatus submit(Command type, uint32_t epoch, uint32_t address, SectorRequest& request) {
        assert(!command.identity && epoch == media.epoch && address <= media.last_lba);
        requests.emplace_back(type, address);
        operation = type;
        command = request = {epoch, ++sequence};
        lba = address;
        if (type == Command::write) ++writes;
        return SectorStatus::pending;
    }
    SectorResult take(SectorRequest request) {
        assert(request.epoch == command.epoch && request.identity == command.identity);
        if (wait) return {SectorStatus::pending, nullptr, 0};
        command = {};
        if (stale) return {SectorStatus::stale, nullptr, 0};
        if (operation == Command::write) {
            if (writes == fail_write) return {SectorStatus::media, nullptr, 1};
            blocks[lba] = outgoing;
            return {SectorStatus::ok, nullptr, 1};
        }
        if (failed_reads_remaining) {
            --failed_reads_remaining;
            return {SectorStatus::media, nullptr, 1};
        }
        static constexpr Block zeros{};
        const auto block = blocks.find(lba);
        return {SectorStatus::ok, block == blocks.end() ? zeros.data() : block->second.data(), 1};
    }
    void link(uint32_t c, uint32_t value, unsigned copies = 2) {
        for (unsigned i = 0; i < copies; ++i)
            dword(blocks[first_fat + i * fat_size + c / 128].data() + 4 * (c % 128), value);
    }
    uint8_t* entry(uint32_t first, unsigned index) {
        const uint32_t c = dir_cluster(first, index / entries_per_cluster());
        return blocks[sector(c) + index / 16 % cluster_sectors].data() + index % 16 * 32;
    }
    void directory(uint32_t first, unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            if (i % entries_per_cluster() == 0) {
                const uint32_t c = dir_cluster(first, i / entries_per_cluster());
                link(c, i + entries_per_cluster() >= count ? end : c + 3);
            }
            entry(first, i)[0] = 0xe5;
        }
    }
    // Names a directory entry for a folder whose entries start at the cluster.
    void folder(uint8_t* p, const char* folder_name, uint32_t cluster) {
        std::memcpy(p, folder_name, 11);
        p[11] = 0x10;
        word(p + cluster_high_offset, cluster >> 16);
        word(p + cluster_low_offset, cluster);
    }
    uint32_t file_sector(Kind kind, unsigned slot, bool fragmented, unsigned part = 0, unsigned project = 0,
                         unsigned bank = 0) const {
        const unsigned offset = ordinal(kind, slot) + part;
        return sector(head(kind, project, bank) + (fragmented ? 2 : 1) * (offset / cluster_sectors)) +
               offset % cluster_sectors;
    }
    // The directory holding a kind's file: SLATE for Config, the bank folder for a banked kind, the project
    // folder otherwise.
    static uint32_t directory_of(Kind kind, unsigned project = 0, unsigned bank = 0) {
        return kind == Kind::config ? slate_dir : preset::banked_kind(kind) ? bank_dir(project, bank) : project_dir(project);
    }
    static unsigned directory_entries_of(Kind kind) {
        return kind == Kind::config ? slate_entries : preset::banked_kind(kind) ? bank_entries : project_entries;
    }
    // The project's folder entry in SLATE/PROJ.
    void project_folder(unsigned project) {
        folder(entry(projects_dir, projects_entries - 1 - project), project_name(project).c_str(), project_dir(project));
        directory(project_dir(project), project_entries);
    }
    static std::string project_name(unsigned project) {
        char text[32];
        std::snprintf(text, sizeof(text), "P%03u       ", project);
        return text;
    }
    // The bank's folder entries: its group folder in the project folder, then the bank folder in the group.
    void bank_folder(unsigned project, unsigned bank) {
        const auto group = bank / preset::banks_per_group;
        auto* group_entry = entry(project_dir(project), project_entries - 1 - first_group_entry - group);
        if (group_entry[0] == 0xe5) {
            char text[32];
            std::snprintf(text, sizeof(text), "G%02u        ", group);
            folder(group_entry, text, group_dir(project, bank));
            directory(group_dir(project, bank), group_entries);
        }
        char text[32];
        std::snprintf(text, sizeof(text), "B%03u       ", bank);
        folder(entry(group_dir(project, bank), group_entries - 1 - bank % preset::banks_per_group), text,
               bank_dir(project, bank));
        directory(bank_dir(project, bank), bank_entries);
    }
    void container(Kind kind, unsigned index, bool fragmented = false, unsigned project = 0, unsigned bank = 0) {
        auto* p = entry(directory_of(kind, project, bank), directory_entries_of(kind) - 1 - index);
        std::memcpy(p, name(kind), 11);
        word(p + cluster_high_offset, head(kind, project, bank) >> 16);
        word(p + cluster_low_offset, head(kind, project, bank));
        dword(p + 28, capacity(kind) * 512);
        const unsigned stride = fragmented ? 2 : 1;
        const unsigned count = (capacity(kind) + cluster_sectors - 1) / cluster_sectors;
        for (unsigned cluster = 0; cluster < count; ++cluster) {
            const uint32_t current = head(kind, project, bank) + cluster * stride;
            link(current, cluster + 1 < count ? current + stride : end);
        }
    }
    static std::string wave_name(unsigned bank) {
        char text[32];
        std::snprintf(text, sizeof(text), "W%03u    BIN", bank);
        return text;
    }
    // Installs SLATE/WAVES/Wnnn.BIN as a fragmented file and returns its directory entry.
    uint8_t* install_wave(unsigned bank, const Bytes& bytes, bool fragmented = true) {
        assert(bank < wavetable_format::max_banks && bytes.size() <= max_wave_file_bytes);
        auto* p = entry(waves_dir, waves_entries - 1 - bank);
        std::memcpy(p, wave_name(bank).c_str(), 11);
        word(p + cluster_high_offset, wave_head(bank) >> 16);
        word(p + cluster_low_offset, wave_head(bank));
        dword(p + 28, uint32_t(bytes.size()));
        const unsigned stride = fragmented ? 2 : 1;
        const unsigned sectors = unsigned((bytes.size() + 511) / 512);
        const unsigned count = (sectors + cluster_sectors - 1) / cluster_sectors;
        for (unsigned cluster = 0; cluster < count; ++cluster) {
            const uint32_t current = wave_head(bank) + cluster * stride;
            link(current, cluster + 1 < count ? current + stride : end);
            for (unsigned part = 0; part < cluster_sectors; ++part) {
                const size_t offset = (size_t{cluster} * cluster_sectors + part) * 512;
                auto& block = blocks[sector(current) + part];
                block = {};
                if (offset < bytes.size())
                    std::copy_n(bytes.data() + offset, std::min<size_t>(512, bytes.size() - offset), block.begin());
            }
        }
        return p;
    }
    void install(Kind kind, uint16_t slot, const Bytes& bytes, bool fragmented = false, unsigned project = 0,
                 unsigned bank = 0) {
        for (unsigned part = 0; part < span(kind); ++part) {
            auto& block = blocks[file_sector(kind, slot, fragmented, part, project, bank)];
            block = {};
            const auto offset = part * 512u;
            if (offset < bytes.size()) std::copy_n(bytes.data() + offset, std::min<size_t>(512, bytes.size() - offset), block.begin());
        }
    }
    // Installs the project's one record, creating the project folder and file entry when the key has none.
    void install_project(unsigned project, const Bytes& bytes, bool fragmented = true) {
        if (project >= populated_projects) project_folder(project);
        container(Kind::project, static_cast<unsigned>(Kind::project), fragmented, project);
        install(Kind::project, 1, bytes, fragmented, project);
    }
    explicit Device(unsigned sectors = 2) : cluster_sectors(sectors) {
        auto* mbr = blocks[0].data();
        word(mbr + 510, 0xaa55);
        mbr[450] = 12;
        dword(mbr + 454, start);
        media.last_lba = data + sectors * clusters - 1;
        dword(mbr + 458, media.last_lba + 1 - start);
        auto* boot = blocks[start].data();
        boot[0] = 0xeb; boot[1] = 0x58; boot[2] = 0x90;
        std::memcpy(boot + 3, "SLATETST", 8);
        word(boot + 11, 512); boot[13] = uint8_t(sectors); word(boot + 14, reserved); boot[16] = 2;
        boot[21] = 0xf8; dword(boot + 28, start); dword(boot + 32, data - start + sectors * clusters);
        dword(boot + 36, fat_size); dword(boot + 44, root); word(boot + 48, 0xffff);
        word(boot + 510, 0xaa55);
        link(0, 0x0ffffff8); link(1, end);
        directory(root, root_entries);
        directory(slate_dir, slate_entries);
        directory(projects_dir, projects_entries);
        directory(waves_dir, waves_entries);
        folder(entry(root, root_entries - 1), "SLATE      ", slate_dir);
        folder(entry(slate_dir, slate_entries - 1), preset::projects_folder, projects_dir);
        folder(entry(slate_dir, slate_entries - 3), preset::wave_folder, waves_dir);
        // Project 0 holds every kind. Project 1 holds a Program bank with different content.
        for (unsigned project = 0; project < populated_projects; ++project) {
            project_folder(project);
            bank_folder(project, 0);
        }
        for (const auto kind : {Kind::program, Kind::project, Kind::acid_pattern}) {
            if (kind != Kind::program) container(kind, static_cast<unsigned>(kind), true, 0);
            else {
                container(kind, 0, true, 0);
                container(kind, 0, true, 1);
            }
        }
        container(Kind::config, 1, true);
        for (uint16_t slot = 1; slot <= preset::slot_max; ++slot) {
            install(Kind::program, slot, synthetic(Kind::program, slot), true);
            install(Kind::program, slot, synthetic(Kind::program, slot, 1), true, 1);
            install(Kind::acid_pattern, slot, synthetic(Kind::acid_pattern, slot), true);
        }
        install(Kind::project, 1, synthetic(Kind::project, 1), true);
        install(Kind::config, 0, synthetic(Kind::config, 0), true);
    }
    void image(const char* path) const {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        assert(output);
        output.seekp((uint64_t{media.last_lba} + 1) * 512 - 1);
        output.put(0);
        for (const auto& pair : blocks) {
            output.seekp(uint64_t{pair.first} * 512);
            output.write(reinterpret_cast<const char*>(pair.second.data()), 512);
        }
        output.close();
        assert(output);
    }
};
}
#endif
