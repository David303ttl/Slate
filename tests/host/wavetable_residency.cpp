/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "fat32_test_device.h"
#include "byte_order.h"
#include "wavetable_residency.h"
#include <filesystem>
#include <iterator>
#include <memory>

namespace {
using namespace slate;
using namespace slate::fat32_test;
namespace wt = wavetable_format;
using Source = WavetableLaneSource;

Bytes fixture(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    assert(file);
    return Bytes(std::istreambuf_iterator<char>(file), {});
}

void digest(Bytes& file, size_t output, size_t input, size_t count) {
    Sha256 hash;
    sha256_init(hash);
    sha256_update(hash, file.data() + input, uint32_t(count));
    sha256_finish(hash, file.data() + output);
}

// The same geometry with different PCM and valid digests.
Bytes variant(Bytes file, uint8_t seed) {
    const uint32_t pcm = le32(file.data() + wt::header_pcm_offset_offset), directory = pcm - wt::header_bytes;
    for (size_t i = pcm; i < file.size(); ++i) file[i] ^= seed;
    const unsigned frames = directory / wt::frame_digest_bytes;
    for (unsigned frame = 0; frame < frames; ++frame) {
        const auto bytes = (file.size() - pcm) / frames;
        digest(file, wt::header_bytes + frame * wt::frame_digest_bytes, pcm + frame * bytes, bytes);
    }
    digest(file, wt::header_content_sha256_offset, wt::header_bytes, directory ? directory : file.size() - pcm);
    digest(file, wt::header_header_sha256_offset, 0, wt::header_header_sha256_offset);
    return file;
}

WavetableRequest pair(uint8_t first, uint8_t second) {
    return {{{Source::stored, first, 1}, {Source::stored, second, 1}}, false};
}

struct Rig {
    Device disk{2};
    Fat32 fs{};
    std::unique_ptr<WavetableResidency> owner = std::make_unique<WavetableResidency>();
    uint32_t now = UINT32_MAX - 9000;
    std::map<const uint8_t*, Bytes> held;  // Expected PCM of every referenced lane.

    void tick() { fs.step(disk, now += 20); }
    void mount() {
        do tick(); while (fs.status() == FatStatus::pending);
        assert(fs.status() == FatStatus::ready);
    }
    void install(uint8_t number, const Bytes& file) { disk.install_wave(number, file); }
    void hold(const WavetableSet& set) {
        for (const auto& bank : set.banks)
            if (bank.pcm) {
                const auto bytes = bank.frames * wavetable_stored_samples(bank.start_level) * wt::pcm_sample_bytes;
                held[bank.pcm] = Bytes(bank.pcm, bank.pcm + bytes);
            }
    }
    void drop(const WavetableSet& set) { for (const auto& bank : set.banks) held.erase(bank.pcm); }
    void intact() const {
        for (const auto& [pcm, bytes] : held) assert(std::equal(bytes.begin(), bytes.end(), pcm));
    }
    void slice() {
        tick();
        owner->step(fs, now);
        intact();
        assert(!owner->candidate(fs, owner->generation() + 1));
        if (owner->status() == FatStatus::pending) assert(!owner->candidate(fs, owner->generation()));
    }
    FatStatus load(const WavetableRequest& request) {
        const auto admitted = owner->begin(request, fs.epoch());
        if (admitted != FatStatus::pending) return admitted;
        while (owner->status() == FatStatus::pending) slice();
        return owner->status();
    }
    void adopt() {
        const auto* next = owner->candidate(fs, owner->generation());
        assert(next);
        hold(*next);
        assert(!owner->publish(owner->generation() - 1) && owner->publish(owner->generation()));
        assert(&owner->published() == next && owner->status() == FatStatus::ready);
    }
    // The renderer finished the fade; `retired` is no longer referenced by the caller.
    void faded(const WavetableSet* retired = nullptr) {
        intact();
        if (retired) drop(*retired);
        owner->release_retired();
    }
    void play(const WavetableRequest& request) {
        assert(load(request) == FatStatus::loaded);
        const auto* before = &owner->published();
        adopt();
        faded(before);
    }
    bool plays(uint8_t lane, const Bytes& file, unsigned frame = 0) const {
        const auto& bank = owner->published().banks[lane];
        const uint32_t pcm = le32(file.data() + wt::header_pcm_offset_offset);
        const auto bytes = bank.frames * wavetable_stored_samples(bank.start_level) * wt::pcm_sample_bytes;
        return bank.pcm && std::equal(bank.pcm, bank.pcm + bytes, file.begin() + pcm + (frame ? frame - 1 : 0) * bytes);
    }
    unsigned reads(uint8_t number) const {
        unsigned count = 0;
        for (const auto& request : disk.requests)
            for (unsigned sector = 0; sector < max_wave_file_bytes / msc_sector_bytes; ++sector)
                count += request.first == Device::Command::read &&
                    request.second == disk.sector(wave_head(number) + 2 * (sector / disk.cluster_sectors)) +
                                          sector % disk.cluster_sectors;
        return count;
    }
};

// A/B pinned, C/D sounding and E/F loading use every pair; BACK then needs no storage.
void tight_overlap(const Bytes& morph) {
    Rig r;
    Bytes files[6];
    for (uint8_t i = 0; i < 6; ++i) r.install(i, files[i] = variant(morph, uint8_t(i + 1)));
    r.mount();
    r.play(pair(0, 1));
    const auto* ab = &r.owner->published();
    assert(r.owner->hold_original() && !r.owner->hold_original());

    assert(r.load(pair(2, 3)) == FatStatus::loaded);
    assert(r.owner->begin(pair(4, 5), 1) == FatStatus::busy);
    r.adopt();
    const auto* cd = &r.owner->published();
    r.faded();
    assert(r.load(pair(4, 5)) == FatStatus::loaded);
    r.adopt();
    assert(r.plays(0, files[4]) && r.plays(1, files[5]));
    // C/D still feeds the fade: no pair is free and BACK waits for the renderer.
    assert(r.owner->retiring() && r.owner->begin(pair(2, 3), 1) == FatStatus::busy);
    assert(!r.owner->restore_original(r.fs) && r.owner->retiring());
    r.faded(cd);

    // BACK during the next load, with the key removed.
    assert(r.owner->begin(pair(2, 3), r.fs.epoch()) == FatStatus::pending);
    for (unsigned i = 0; i < 40; ++i) r.slice();
    r.disk.media.state = MediaState::absent;
    r.tick();
    const auto requests = r.disk.requests.size();
    const auto* ef = &r.owner->published();
    assert(&r.owner->original() == ab && r.owner->restore_original(r.fs));
    assert(&r.owner->published() == ab && r.plays(0, files[0]) && r.plays(1, files[1]));
    r.faded(ef);
    assert(r.disk.requests.size() == requests && !r.owner->restore_original(r.fs));
    assert(r.load(pair(2, 3)) == FatStatus::absent && r.plays(0, files[0]));
}

// Ends a load at every slice in turn. The published and pinned sounds stay intact and the next load succeeds.
void interrupted(const Bytes& morph) {
    enum class Event { cancel, remove, replace };
    Rig probe;
    for (uint8_t i = 0; i < 4; ++i) probe.install(i, variant(morph, uint8_t(i + 1)));
    probe.mount();
    unsigned slices = 0;
    assert(probe.owner->begin(pair(2, 3), 1) == FatStatus::pending);
    for (; probe.owner->status() == FatStatus::pending; ++slices) probe.slice();
    for (const auto event : {Event::cancel, Event::remove, Event::replace})
        for (unsigned stop = 0; stop <= slices; stop += stop < 60 ? 1 : 7) {
            Rig r;
            Bytes files[4];
            for (uint8_t i = 0; i < 4; ++i) r.install(i, files[i] = variant(morph, uint8_t(i + 1)));
            r.mount();
            r.play(pair(0, 1));
            assert(r.owner->hold_original());
            assert(r.owner->begin(pair(2, 3), r.fs.epoch()) == FatStatus::pending);
            for (unsigned i = 0; i < stop && r.owner->status() == FatStatus::pending; ++i) r.slice();
            if (event == Event::cancel) {
                r.owner->cancel(r.fs);
                assert(r.owner->status() == FatStatus::ready);
            } else {
                r.disk.media.state = MediaState::absent;
                if (event == Event::remove) r.tick();
                r.disk.media.state = MediaState::ready;
                ++r.disk.media.epoch;
                r.install(2, files[2] = variant(morph, 77));
                for (unsigned i = 0; i < 400 && r.owner->status() == FatStatus::pending; ++i) r.slice();
                r.tick();
                assert(r.owner->status() != FatStatus::pending && !r.owner->candidate(r.fs, r.owner->generation()));
                if (r.owner->status() != FatStatus::loaded) assert(!r.owner->publish(r.owner->generation()));
                r.owner->cancel(r.fs);
                while (r.fs.status() == FatStatus::pending) r.tick();
            }
            assert(!r.owner->candidate(r.fs, r.owner->generation()) && r.plays(0, files[0]) && r.plays(1, files[1]));
            r.play(pair(2, 3));
            assert(r.plays(0, files[2]) && r.plays(1, files[3]));
            assert(r.owner->restore_original(r.fs) && r.plays(0, files[0]));
        }
}

void rejected(const Bytes& morph, const Bytes& single) {
    Rig r;
    const auto good = variant(morph, 1);
    r.install(0, good);
    auto bad = variant(morph, 2);
    bad.back() ^= 1;
    r.install(1, bad);
    r.install(2, single);
    r.mount();
    r.play(pair(0, 0));
    assert(r.load(pair(0, 1)) == FatStatus::damaged && r.load(pair(0, 9)) == FatStatus::missing);
    assert(r.plays(0, good) && r.plays(1, good) && !r.owner->retiring());
    assert(r.load({{{Source::stored, 2, 0}}, false}) == FatStatus::range);
    assert(r.load({{{}, {}, {Source::stored, 2, 1}}, false}) == FatStatus::range);
    assert(r.load({{{Source::current}}, true}) == FatStatus::range);
    assert(r.load({{{Source::stored, 0, 1}}, true}) == FatStatus::unsupported);
    assert(r.load(pair(0, 2)) == FatStatus::loaded);
    r.owner->cancel(r.fs);
    assert(!r.owner->publish(r.owner->generation()) && r.plays(1, good));
    Rig empty;
    assert(empty.load({{{Source::current}}, false}) == FatStatus::range);
}

// An unchanged lane never touches the key. A resolved number reuses PCM only for an equal digest and frame.
void reuse(const Bytes& morph, const Bytes& single) {
    Rig r;
    const auto first = variant(morph, 1), replaced = variant(morph, 2);
    r.install(0, first);
    r.install(9, single);
    r.mount();
    r.play(pair(0, 9));
    r.install(0, replaced);
    r.disk.requests.clear();
    r.play({{{Source::current}, {Source::stored, 9, 32}}, false});
    assert(!r.reads(0) && r.reads(9) && r.plays(0, first) && r.plays(1, single, 32));
    assert(r.owner->published().banks[1].source_frame == 32);
    r.disk.requests.clear();
    r.play({{{Source::stored, 0, 1}, {Source::stored, 9, 32}}, false});
    assert(r.plays(0, replaced) && r.reads(9) == 1);
    r.disk.requests.clear();
    r.play({{{Source::stored, 0, 1}, {Source::stored, 0, 1}}, false});
    assert(r.reads(0) == 2 && r.plays(1, replaced) && r.owner->published().banks[1].number == 0);
    // A sound that keeps its lanes loads without a key.
    r.disk.media.state = MediaState::absent;
    r.tick();
    r.play({{{Source::current}, {Source::current}}, false});
    assert(r.plays(0, replaced) && r.plays(1, replaced));
}

void fm(const Bytes& single) {
    Rig r;
    r.install(5, single);
    r.mount();
    r.play({{{Source::stored, 5, 1}, {Source::stored, 5, 17}, {Source::stored, 8, 3}, {Source::stored, 5, 32}}, true});
    const auto& set = r.owner->published();
    assert(r.plays(0, single, 1) && r.plays(1, single, 17) && r.plays(3, single, 32));
    assert(!set.banks[2].pcm && set.banks[2].resolved && set.banks[2].number == 8);
    r.play({{{Source::stored, 5, 2}, {Source::current}, {Source::current}, {}}, true});
    assert(r.plays(0, single, 2) && r.plays(1, single, 17) && !r.owner->published().banks[2].pcm &&
           !r.owner->published().banks[3].pcm);
    // A sound without banks needs neither a pair nor a key, and BACK still returns to FM.
    r.disk.media.state = MediaState::absent;
    r.tick();
    assert(r.owner->hold_original());
    assert(r.load({}) == FatStatus::loaded && r.owner->publish(r.owner->generation()) && r.owner->retiring());
    assert(!r.owner->published().banks[0].pcm);
    r.faded();
    assert(r.owner->restore_original(r.fs) && !r.owner->retiring() && r.plays(1, single, 17));
}

// The first `frames` SINGLE cycles as a bank of their own.
Bytes truncated(const Bytes& file, uint8_t frames) {
    const uint32_t pcm = le32(file.data() + wt::header_pcm_offset_offset);
    const auto frame_bytes = (file.size() - pcm) / file[wt::header_frame_count_offset];
    const uint32_t directory = frames * wt::frame_digest_bytes;
    Bytes result(file.begin(), file.begin() + wt::header_bytes + directory);
    result.insert(result.end(), file.begin() + pcm, file.begin() + pcm + frames * frame_bytes);
    const auto put = [&](size_t offset, uint32_t value) {
        for (unsigned i = 0; i < sizeof(value); ++i) result[offset + i] = uint8_t(value >> (CHAR_BIT * i));
    };
    result[wt::header_frame_count_offset] = frames;
    put(wt::header_file_length_offset, uint32_t(result.size()));
    put(wt::header_pcm_offset_offset, wt::header_bytes + directory);
    put(wt::header_pcm_bytes_offset, uint32_t(frames * frame_bytes));
    digest(result, wt::header_content_sha256_offset, wt::header_bytes, directory);
    digest(result, wt::header_header_sha256_offset, 0, wt::header_header_sha256_offset);
    return result;
}

// A slice hashes at most two blocks: the header alone, or two stream blocks. The directory digest counts as one.
void bounded_slices(const Bytes& file, uint8_t frame) {
    Rig r;
    r.install(0, file);
    r.mount();
    const uint32_t directory_end = le32(file.data() + wt::header_pcm_offset_offset);
    const uint32_t frames = (directory_end - wt::header_bytes) / wt::frame_digest_bytes;
    const uint32_t pcm = directory_end + (frames ? (frame - 1) * ((file.size() - directory_end) / frames) : 0);
    assert(r.owner->begin({{{Source::stored, 0, frame}}, false}, r.fs.epoch()) == FatStatus::pending);
    while (r.owner->status() == FatStatus::pending) {
        r.tick();
        const auto before = r.fs.position();
        r.owner->step(r.fs, r.now);
        if (r.owner->status() != FatStatus::pending) break;
        const auto after = r.fs.position();
        if (!before) assert(!after || after == wt::header_bytes);
        else if (before < directory_end && after >= directory_end) assert(after == pcm);
        else assert(after - before <= 2 * sha256_block_bytes);
    }
    assert(r.owner->status() == FatStatus::loaded);
}

// A complete candidate waits for the running fade and expires with its medium unless controls already use it.
void delayed_publication(const Bytes& morph) {
    Rig r;
    for (uint8_t i = 0; i < 3; ++i) r.install(i, variant(morph, uint8_t(i + 1)));
    r.mount();
    r.play(pair(0, 1));
    const auto* retiring = &r.owner->published();
    assert(r.load(pair(1, 2)) == FatStatus::loaded);
    r.adopt();
    assert(r.load(pair(2, 0)) == FatStatus::loaded);
    assert(r.owner->candidate(r.fs, r.owner->generation()) && !r.owner->publish(r.owner->generation()));
    r.faded(retiring);
    ++r.disk.media.epoch;
    r.mount();
    assert(r.owner->status() == FatStatus::loaded && !r.owner->candidate(r.fs, r.owner->generation()));
    r.owner->cancel(r.fs);
    assert(!r.owner->publish(r.owner->generation()));
    r.play(pair(2, 0));

    assert(r.load(pair(0, 1)) == FatStatus::loaded);
    const auto* staged = r.owner->candidate(r.fs, r.owner->generation());
    const auto* replaced = &r.owner->published();
    assert(staged);
    r.hold(*staged);
    r.disk.media.state = MediaState::absent;
    ++r.disk.media.epoch;
    r.tick();
    const auto held = r.owner->generation();
    assert(r.owner->begin(pair(1, 2), r.fs.epoch()) == FatStatus::busy);
    assert(r.owner->generation() == held);
    assert(r.owner->publish(r.owner->generation()) && &r.owner->published() == staged);
    r.faded(replaced);
    r.intact();
}

// A load waits while another job owns the volume, and a released original returns its pair.
void shared_volume(const Bytes& morph) {
    Rig r;
    for (uint8_t i = 0; i < 3; ++i) r.install(i, variant(morph, uint8_t(i + 1)));
    r.mount();
    r.play(pair(0, 1));
    assert(r.owner->hold_original());
    const auto* ab = &r.owner->published();
    FatHandle other{};
    assert(r.fs.stream_read(1, 2, r.now, other) == FatStatus::pending);
    assert(r.owner->begin(pair(2, 1), 1) == FatStatus::pending);
    for (unsigned i = 0; i < 300; ++i) r.slice();
    assert(r.owner->status() == FatStatus::pending && r.fs.close(other));
    while (r.owner->status() == FatStatus::pending) r.slice();
    r.adopt();
    r.faded();
    r.owner->release_original();
    assert(!r.owner->restore_original(r.fs) && &r.owner->published() != ab);
    r.drop(*ab);
    r.play(pair(1, 0));
}
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::filesystem::path path(argv[1]);
    const auto morph = fixture(path / "W000.BIN"), single = fixture(path / "W255.BIN");
    tight_overlap(morph);
    interrupted(morph);
    rejected(morph, single);
    reuse(morph, single);
    fm(single);
    shared_volume(morph);
    delayed_publication(morph);
    bounded_slices(morph, 1);
    for (uint8_t frame : {1, 17, 32}) bounded_slices(single, frame);
    // The directory ends on a sector boundary.
    for (uint8_t frame : {1, 7, 12}) bounded_slices(truncated(single, 12), frame);
}
