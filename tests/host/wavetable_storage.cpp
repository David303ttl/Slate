/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "fat32_test_device.h"
#include "wavetable_storage.h"
#include <filesystem>
#include <map>
#include <iterator>

namespace {
using namespace slate;
using namespace slate::fat32_test;
namespace wt = wavetable_format;

Bytes fixture(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    assert(file);
    return Bytes(std::istreambuf_iterator<char>(file), {});
}

struct Volume {
    explicit Volume(unsigned cluster_sectors = 2) : disk(cluster_sectors) {}
    Device disk;
    Fat32 fs{};
    WavetablePageJob catalog{};
    WavetableReadJob reader{};
    uint8_t pcm[wt::morph_pcm_max_bytes]{};
    uint32_t now = UINT32_MAX - 9000;

    void tick() { fs.step(disk, now += 20); }
    void mount() {
        do tick(); while (fs.status() == FatStatus::pending);
        assert(fs.status() == FatStatus::ready);
    }
    const WavetablePage* browse(uint8_t first, uint8_t count) {
        // One directory scan serves every page of a medium, so a page without entries is ready at once.
        const bool known = catalog.known(fs);
        const auto admitted = catalog.begin(fs, fs.epoch(), first, count, now);
        assert(admitted == FatStatus::pending || (known && admitted == FatStatus::page));
        while (catalog.status() == FatStatus::pending) {
            assert(!catalog.page(fs));
            tick();
            catalog.step(fs, now);
        }
        return catalog.page(fs);
    }
    const WavetableBank* load(uint8_t number, uint8_t frame) {
        // A rejected file can leave one sector read to drain.
        FatStatus admitted;
        while ((admitted = reader.begin(fs, fs.epoch(), number, now)) == FatStatus::busy) tick();
        assert(admitted == FatStatus::pending);
        while (reader.status() == FatStatus::pending) {
            assert(!reader.bank());
            tick();
            reader.step(fs);
            if (reader.status() == FatStatus::located) reader.load(fs, frame, pcm, sizeof(pcm));
        }
        return reader.bank();
    }
    // Reads one bank file sector by sector and returns the bytes with the final status.
    FatStatus read(uint8_t number, Bytes& bytes, uint32_t offset = 0, uint32_t count = 0) {
        FatHandle handle{};
        bytes.clear();
        assert(fs.stream_read(fs.epoch(), number, now, handle) == FatStatus::pending);
        for (;; tick()) {
            if (fs.status() == FatStatus::pending) continue;
            if (fs.status() != FatStatus::bytes) break;
            if (count) {
                assert(fs.seek(handle, offset, fs.length() + 1) == FatStatus::range);
                const auto status = fs.seek(handle, offset, count);
                assert(status == FatStatus::pending || status == FatStatus::bytes);
                assert(fs.position() == offset);
                count = 0;
                continue;
            }
            uint8_t sector[msc_sector_bytes];
            const auto size = fs.read(handle, sector, sizeof(sector));
            assert(size);
            bytes.insert(bytes.end(), sector, sector + size);
        }
        const auto result = fs.status();
        if (result == FatStatus::end) assert(fs.close(handle) && !fs.close(handle));
        return result;
    }
    FatStatus scan(uint8_t* waves, FatPage& page) {
        FatHandle handle{};
        assert(fs.scan_waves(fs.epoch(), now, handle, waves) == FatStatus::pending);
        do tick(); while (fs.status() == FatStatus::pending);
        const auto result = fs.status();
        if (result == FatStatus::page) assert(fs.page(handle, page) && fs.close(handle));
        return result;
    }
    bool requested(unsigned number, unsigned sector) const {
        const auto lba = disk.sector(wave_head(number) + 2 * (sector / disk.cluster_sectors))
                         + sector % disk.cluster_sectors;
        return std::find(disk.requests.begin(), disk.requests.end(),
                         std::make_pair(Device::Command::read, lba)) != disk.requests.end();
    }
};

void full(const std::filesystem::path& path) {
    Volume v;
    for (unsigned n = 0; n < 256; ++n) {
        char file[16];
        std::snprintf(file, sizeof(file), "W%03u.BIN", n);
        v.disk.install_wave(n, fixture(path / "full" / "WAVES" / file));
    }
    v.mount();
    for (unsigned first = 0; first < 256; first += 8) {
        const auto* page = v.browse(uint8_t(first), 8);
        assert(page && page->first == first && page->scanned == 8 && page->count == 8);
        for (unsigned i = 0; i < 8; ++i) {
            const auto& entry = page->entries[i];
            char name[16];
            std::snprintf(name, sizeof(name), "B%03u", first + i);
            assert(entry.number == first + i && entry.kind == wt::single_kind &&
                   entry.frames == 1 && std::strcmp(entry.name, name) == 0);
        }
    }
}

void streams(unsigned cluster_sectors) {
    const unsigned cluster_bytes = cluster_sectors * msc_sector_bytes;
    Bytes bytes;
    for (const bool split : {false, true})
        for (const size_t size : {size_t{1}, size_t{508}, size_t{512}, size_t{cluster_bytes},
                                  size_t{cluster_bytes} * 3 + 4, size_t{max_wave_file_bytes}}) {
            Volume v(cluster_sectors);
            const auto source = wave_bytes(255, size);
            v.disk.install_wave(255, source, split);
            v.mount();
            assert(v.read(255, bytes) == FatStatus::end && bytes == source);
            assert(v.read(0, bytes) == FatStatus::missing);
        }
    Volume v(cluster_sectors);
    const auto source = wave_bytes(9, 16384);
    v.disk.install_wave(9, source);
    v.mount();
    for (const uint32_t offset : {0u, 100u, 511u, 512u, 5000u, 15357u, 16383u})
        for (const uint32_t count : {1u, 512u, 1027u}) {
            if (offset + count > source.size()) continue;
            assert(v.read(9, bytes, offset, count) == FatStatus::end && bytes.size() == count &&
                   std::equal(bytes.begin(), bytes.end(), source.begin() + offset));
        }
    // Sizes past the format bound, an empty file and a chain that ends early are damaged media.
    auto* entry = v.disk.install_wave(9, source);
    for (const uint32_t size : {0u, max_wave_file_bytes + 1u, max_wave_file_bytes}) {
        dword(entry + fat::file_size, size);
        assert(v.read(9, bytes) == FatStatus::damaged);
    }
}

// Links in one FAT sector cost one read of each copy, and both copies answer for every link.
void chain_reads(unsigned cluster_sectors) {
    const auto source = wave_bytes(7, max_wave_file_bytes);
    const unsigned cluster_bytes = cluster_sectors * msc_sector_bytes;
    const auto clusters = unsigned((source.size() + cluster_bytes - 1) / cluster_bytes);
    Bytes bytes;
    for (const bool split : {false, true}) {
        Volume v(cluster_sectors);
        v.disk.install_wave(7, source, split);
        v.mount();
        v.disk.requests.clear();
        assert(v.read(7, bytes, 0, 1) == FatStatus::end);
        std::map<uint32_t, unsigned> reads;
        const unsigned stride = split ? 2 : 1;
        const uint32_t first = wave_head(7) / 128, last = (wave_head(7) + (clusters - 1) * stride) / 128;
        for (const auto& request : v.disk.requests)
            for (const uint32_t copy : {first_fat, first_fat + fat_size})
                if (request.second >= copy + first && request.second <= copy + last) ++reads[request.second];
        assert(reads.size() == 2 * (last - first + 1));
        // The PCM sector separates the first link from the rest of the chain.
        for (const auto& [lba, count] : reads) assert(count <= 2);
    }
    for (unsigned cluster = 0; cluster < clusters; ++cluster) {
        Volume v(cluster_sectors);
        v.disk.install_wave(7, source, false);
        // Only the second copy differs.
        const uint32_t current = wave_head(7) + cluster;
        v.disk.link(current, wave_head(7) + clusters + 1);
        v.disk.link(current, cluster + 1 < clusters ? current + 1 : end, 1);
        v.mount();
        assert(v.read(7, bytes, 0, 1) == FatStatus::damaged);
    }
}

void cancellation() {
    Volume v(1);
    v.disk.install_wave(0, wave_bytes(0, 8192));
    v.mount();
    const auto writes = v.disk.writes;
    for (unsigned repetition = 0; repetition < 3; ++repetition) {
        FatHandle handle{};
        assert(v.fs.stream_read(v.fs.epoch(), 0, v.now, handle) == FatStatus::pending);
        while (v.fs.status() == FatStatus::pending) v.tick();
        uint8_t sector[msc_sector_bytes];
        assert(v.fs.read(handle, sector, sizeof(sector)) == sizeof(sector));
        v.tick();
        assert(v.fs.seek(handle, 4096, 1) == FatStatus::busy);
        assert(v.fs.close(handle) && v.fs.seek(handle, 4096, 1) == FatStatus::stale);
        assert(v.fs.availability(v.fs.epoch()) == FatStatus::busy);
        v.tick();
        assert(v.fs.availability(v.fs.epoch()) == FatStatus::ready);
    }
    assert(v.disk.writes == writes);
}

// A scan marks every named file. A duplicate name is damaged media and a missing directory holds no banks.
void directory_scan() {
    Volume v;
    v.disk.install_wave(0, wave_bytes(0, 4096));
    dword(v.disk.install_wave(1, wave_bytes(1, 4096)) + fat::file_size, 0);
    auto* last = v.disk.install_wave(255, wave_bytes(2, 4096));
    v.mount();
    uint8_t waves[wt::max_banks / CHAR_BIT];
    FatPage page{};
    assert(v.scan(waves, page) == FatStatus::page && page.occupied == 3);
    assert(waves[0] == 0x03 && waves[sizeof(waves) - 1] == 0x80);
    for (size_t i = 1; i + 1 < sizeof(waves); ++i) assert(!waves[i]);
    assert(!v.browse(0, 8) && v.catalog.status() == FatStatus::damaged);
    std::memcpy(v.disk.entry(waves_dir, waves_entries - 20), last, fat::entry_bytes);
    assert(v.scan(waves, page) == FatStatus::damaged);
    Bytes bytes;
    assert(v.read(255, bytes) == FatStatus::damaged);

    Volume empty;
    empty.disk.entry(slate_dir, slate_entries - 3)[0] = fat::deleted;
    empty.mount();
    assert(empty.scan(waves, page) == FatStatus::page && !page.occupied && all_zero(waves, sizeof(waves)));
    assert(empty.read(0, bytes) == FatStatus::missing && !empty.disk.writes);
    const auto* none = empty.browse(0, 8);
    assert(none && !none->count && none->scanned == 8);
}

void sparse(const std::filesystem::path& path) {
    Volume v;
    v.disk.install_wave(0, fixture(path / "W000.BIN"));
    v.disk.install_wave(127, fixture(path / "W127.BIN"));
    v.disk.install_wave(128, fixture(path / "W128.BIN"));
    v.disk.install_wave(255, fixture(path / "W255.BIN"));
    v.mount();
    assert(v.catalog.begin(v.fs, 1, 0, 0, v.now) == FatStatus::range);
    assert(v.catalog.begin(v.fs, 1, 0, 9, v.now) == FatStatus::range);
    const auto* p = v.browse(0, 8);
    assert(p && p->count == 1 && p->scanned == 8 && p->entries[0].kind == wt::morph_kind);
    assert(v.requested(0, 0) && !v.requested(0, 1) && !v.requested(127, 0) && !v.requested(255, 0));
    p = v.browse(8, 8);
    assert(p && !p->count && p->scanned == 8);
    p = v.browse(124, 8);
    assert(p && p->count == 2 && p->entries[0].number == 127 && p->entries[1].number == 128);
    p = v.browse(255, 8);
    assert(p && p->scanned == 1 && p->count == 1 && p->entries[0].frames == 32);
    assert(!v.requested(255, 1));
    assert(!v.load(1, 1) && v.reader.status() == FatStatus::missing);
    const auto* bank = v.load(127, 32);
    assert(bank && bank->source_frame == 1);
    bank = v.load(0, 1);
    assert(bank && bank->frames == 16);
    const Bytes playing(bank->pcm, bank->pcm + wt::morph_pcm_max_bytes);
    v.disk.media.state = MediaState::absent;
    v.tick();
    assert(!v.catalog.page(v.fs));
    v.disk.media.state = MediaState::ready;
    ++v.disk.media.epoch;
    v.mount();
    assert(!v.catalog.page(v.fs) && std::equal(playing.begin(), playing.end(), bank->pcm));
    assert(v.catalog.begin(v.fs, 1, 0, 8, v.now) == FatStatus::stale);
    assert(v.catalog.begin(v.fs, 2, 0, 8, v.now) == FatStatus::pending);
    v.tick();
    v.catalog.cancel(v.fs);
    assert(!v.catalog.page(v.fs));
    while (v.disk.command.identity) v.tick();
    v.disk.blocks[v.disk.sector(wave_head(128))][0] ^= 1;
    assert(!v.browse(127, 2) && v.catalog.status() == FatStatus::damaged);
    assert(v.browse(127, 1));
}

void fragmented(const Bytes& file) {
    Volume v;
    v.disk.install_wave(255, file);
    v.mount();
    for (unsigned frame : {1u, 17u, 32u}) {
        v.disk.requests.clear();
        const auto* bank = v.load(255, uint8_t(frame));
        const auto offset = 128 + 32 * 32 + (frame - 1) * 1280;
        assert(bank && bank->source_frame == frame &&
               std::equal(bank->pcm, bank->pcm + 1280, file.begin() + offset));
        for (unsigned sector = 0; sector * 512 < file.size(); ++sector) {
            const bool wanted = sector <= 2 || (sector >= offset / 512 && sector <= (offset + 1279) / 512);
            assert(v.requested(255, sector) == wanted);
        }
    }
    auto corrupt = file;
    corrupt.back() ^= 1;
    v.disk.install_wave(255, corrupt);
    assert(v.load(255, 1));
    assert(!v.load(255, 32) && v.reader.status() == FatStatus::damaged);
    corrupt[128] ^= 1;
    v.disk.install_wave(255, corrupt);
    assert(!v.load(255, 17) && v.reader.status() == FatStatus::damaged);
    v.disk.install_wave(255, file);
    v.disk.link(wave_head(255) + 20, slate::fat32_test::end, 1);
    assert(!v.load(255, 1) && v.reader.status() == FatStatus::damaged);
    v.disk.link(wave_head(255) + 20, slate::fat32_test::end);
    assert(!v.load(255, 32) && v.reader.status() == FatStatus::damaged);
}
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::filesystem::path path(argv[1]);
    for (const unsigned cluster_sectors : {1u, 2u, 4u}) streams(cluster_sectors);
    for (unsigned sectors : {1u, 2u}) chain_reads(sectors);
    cancellation();
    directory_scan();
    sparse(path);
    fragmented(fixture(path / "W255.BIN"));
    full(path);
}
