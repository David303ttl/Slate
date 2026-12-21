/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "fat32_presets.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

using namespace slate;
using namespace slate::fat32_test;

// Reads a standalone Program bank file as a bank's PROGRAM.SLT and decodes every slot.
int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: program_bank_reader PROGRAM.SLT\n");
        return EXIT_FAILURE;
    }
    const std::filesystem::path path = argv[1];
    Candidate candidate{};
    auto disk = blank_key();
    disk.directory(slate_dir, slate_entries);
    disk.directory(projects_dir, projects_entries);
    disk.folder(disk.entry(root, 0), "SLATE      ", slate_dir);
    disk.folder(disk.entry(slate_dir, 0), preset::projects_folder, projects_dir);
    disk.project_folder(0);
    disk.bank_folder(0, 0);
    disk.container(Kind::program, 0, true, 0);
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        std::fprintf(stderr, "%s: cannot open Program bank file\n", path.string().c_str());
        std::abort();
    }
    const Bytes bank_bytes(std::istreambuf_iterator<char>(stream), {});
    const auto expected_size = capacity(Kind::program) * msc_sector_bytes;
    if (bank_bytes.size() != expected_size) {
        std::fprintf(stderr, "%s: expected %u bytes, observed %zu\n", path.string().c_str(),
                     expected_size, bank_bytes.size());
        std::abort();
    }
    std::array<Bytes, preset::slot_max> expected{};
    constexpr auto slot_bytes = span(Kind::program) * msc_sector_bytes;
    for (uint16_t slot = 1; slot <= preset::slot_max; ++slot) {
        const auto first = bank_bytes.begin() + ordinal(Kind::program, slot) * msc_sector_bytes;
        const auto bytes = preset::local_header_bytes + le32(&*first + length_offset);
        assert(bytes >= preset::local_header_bytes && bytes <= preset::program_local_max_bytes);
        expected[slot - 1] = Bytes(first, first + bytes);
        disk.install(Kind::program, slot, Bytes(first, first + slot_bytes), true);
    }
    const auto compare = [&](Device& key) {
        Presets rebooted(key);
        for (uint16_t first = 1; first <= preset::slot_max; first += Fat32::page_slots) {
            FatHandle handle{};
            assert(rebooted.fs.browse(rebooted.fs.epoch(), Kind::program, first, rebooted.now, handle, 0) ==
                   FatStatus::pending);
            while (rebooted.fs.status() == FatStatus::pending) rebooted.tick();
            FatPage page;
            assert(rebooted.fs.page(handle, page));
            const uint16_t present = page.occupied;
            for (uint16_t bit = 0; bit < Fat32::page_slots; ++bit)
                if (!(present & (1u << bit))) return static_cast<uint16_t>(first + bit);
            rebooted.fs.close(handle);
        }
        for (uint16_t slot = 1; slot <= preset::slot_max; ++slot) {
            if (rebooted.recall(Kind::program, slot, candidate) != FatStatus::loaded ||
                encode(candidate, Kind::program, slot) != expected[slot - 1]) return slot;
        }
        return uint16_t{0};
    };
    assert(compare(disk) == 0);
    for (unsigned fault = 0; fault < 3; ++fault) {
        constexpr uint16_t slot = 63;
        auto bad = disk;
        const auto lba = bad.file_sector(Kind::program, slot, true, 0);
        if (fault == 0) bad.blocks[lba] = {};
        else if (fault == 1) std::swap(bad.blocks[lba], bad.blocks[bad.file_sector(Kind::program, slot + 1, true, 0)]);
        else bad.blocks[lba][crc_offset] ^= 1;
        assert(compare(bad) == slot);
    }
    for (const uint16_t slot : std::array<uint16_t, 3>{1, 63, preset::slot_max}) {
        for (const EngineId engine : {EngineId::subtractive, EngineId::acid}) {
            assert(preset::initialize_candidate(candidate, Kind::program, engine));
            Presets session(disk);
            assert(session.save(Kind::program, slot, candidate) == FatStatus::saved);
            expected[slot - 1] = encode(candidate, Kind::program, slot);
        }
    }
    assert(compare(disk) == 0);
}
