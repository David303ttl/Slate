/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "wavetable_storage.h"
#include "elapsed_time.h"
#include <cstring>

namespace slate {
static_assert(wavetable_format::max_banks % CHAR_BIT == 0);

namespace {
bool read_header(Fat32& fs, FatHandle handle, uint8_t number, WavetableBankMetadata& metadata) {
    uint8_t header[wavetable_format::header_bytes];
    const auto bytes = fs.read(handle, header, sizeof(header));
    return parse_wavetable_bank_header(header, bytes, fs.length(), number, metadata);
}
}

FatStatus WavetableReadJob::begin(Fat32& fs, uint32_t epoch, uint8_t number, uint32_t now_us) {
    if (status_ == FatStatus::pending || status_ == FatStatus::located) return FatStatus::busy;
    number_ = number;
    directory_ended_ = false;
    return status_ = fs.stream_read(epoch, number, now_us, handle_);
}

FatStatus WavetableReadJob::load(Fat32& fs, uint8_t frame, uint8_t* destination, uint32_t capacity) {
    if (status_ != FatStatus::located) return FatStatus::busy;
    if (!decoder_.begin(metadata_, frame, destination, capacity)) {
        finish(fs, FatStatus::range);
        return status_;
    }
    status_ = FatStatus::pending;
    directory_left_ = decoder_.directory_bytes();
    if (!directory_left_) select_pcm(fs);
    return status_;
}

void WavetableReadJob::finish(Fat32& fs, FatStatus result) {
    status_ = fs.close(handle_) ? result : FatStatus::stale;
}

void WavetableReadJob::cancel(Fat32& fs) {
    if (status_ == FatStatus::pending || status_ == FatStatus::located) finish(fs, FatStatus::ready);
}

void WavetableReadJob::select_pcm(Fat32& fs) {
    directory_ended_ = true;
    const auto window = fs.seek(handle_, decoder_.pcm_offset(), decoder_.pcm_bytes());
    if (window != FatStatus::pending && window != FatStatus::bytes) finish(fs, window);
}

void WavetableReadJob::step(Fat32& fs) {
    if (status_ != FatStatus::pending) return;
    if (!fs.current(handle_)) return finish(fs, FatStatus::stale);
    if (directory_ended_) {
        directory_ended_ = false;
        if (!decoder_.finish_directory()) finish(fs, FatStatus::damaged);
        return;
    }
    const auto state = fs.status();
    if (state == FatStatus::pending) return;
    if (state == FatStatus::end)
        return finish(fs, decoder_.finish(bank_) ? FatStatus::loaded : FatStatus::damaged);
    if (state != FatStatus::bytes) return finish(fs, state);
    if (!fs.position()) {
        if (!read_header(fs, handle_, number_, metadata_)) return finish(fs, FatStatus::damaged);
        status_ = FatStatus::located;
        return;
    }
    uint8_t block[sha256_block_bytes];
    const auto limit = directory_left_ && directory_left_ < sizeof(block) ? directory_left_ : sizeof(block);
    const auto count = fs.read(handle_, block, static_cast<uint16_t>(limit));
    if (!directory_left_) {
        if (!decoder_.feed_pcm(block, count)) finish(fs, FatStatus::damaged);
        return;
    }
    if (!decoder_.feed_directory(block, count)) return finish(fs, FatStatus::damaged);
    directory_left_ -= count;
    if (!directory_left_) select_pcm(fs);
}

FatStatus WavetablePageJob::begin(Fat32& fs, uint32_t epoch, uint8_t first, uint8_t count, uint32_t now_us) {
    if (status_ == FatStatus::pending) return FatStatus::busy;
    if (!count || count > public_sysex::asset_list_max_count) return status_ = FatStatus::range;
    const auto remaining = wavetable_format::max_banks - first;
    page_.first = first;
    page_.scanned = count < remaining ? count : static_cast<uint8_t>(remaining);
    page_.count = cursor_ = 0;
    page_.epoch = epoch;
    started_ = now_us;
    scanning_ = false;
    if (known(fs) && epoch == scanned_epoch_) {
        handle_ = {};
        next(fs, now_us);
        return status_;
    }
    scanned_epoch_ = 0;
    scanning_ = true;
    return status_ = fs.scan_waves(epoch, now_us, handle_, present_);
}

uint8_t WavetablePageJob::neighbor(uint8_t number, int32_t detents) const {
    const int32_t step = detents < 0 ? -1 : 1;
    for (int32_t next = number + step; detents != 0 && next >= 0 && next < static_cast<int32_t>(wavetable_format::max_banks);
         next += step) {
        if (!present(static_cast<uint8_t>(next))) continue;
        number = static_cast<uint8_t>(next);
        detents -= step;
    }
    return number;
}

void WavetablePageJob::finish(Fat32& fs, FatStatus result) {
    fs.close(handle_);
    status_ = result;
}

void WavetablePageJob::cancel(Fat32& fs) {
    if (status_ == FatStatus::pending) finish(fs, FatStatus::ready);
}

void WavetablePageJob::next(Fat32& fs, uint32_t now_us) {
    if (handle_.identity && !fs.close(handle_)) {
        status_ = FatStatus::stale;
        return;
    }
    while (cursor_ < page_.scanned) {
        const auto number = static_cast<uint8_t>(page_.first + cursor_++);
        if (!present(number)) continue;
        status_ = fs.stream_read(page_.epoch, number, now_us, handle_);
        return;
    }
    status_ = FatStatus::page;
}

void WavetablePageJob::step(Fat32& fs, uint32_t now_us) {
    if (status_ != FatStatus::pending) return;
    if (!fs.current(handle_)) return finish(fs, FatStatus::stale);
    if (elapsed(now_us, started_, Fat32::job_duration_us)) return finish(fs, FatStatus::timeout);
    const auto state = fs.status();
    if (state == FatStatus::pending) return;
    if (scanning_ && state == FatStatus::page) {
        scanning_ = false;
        scanned_epoch_ = page_.epoch;
        return next(fs, now_us);
    }
    if (scanning_ || state != FatStatus::bytes)
        return finish(fs, state == FatStatus::page ? FatStatus::damaged : state);

    const auto number = static_cast<uint8_t>(page_.first + cursor_ - 1);
    WavetableBankMetadata metadata{};
    if (!read_header(fs, handle_, number, metadata))
        return finish(fs, FatStatus::damaged);
    auto& entry = page_.entries[page_.count++];
    entry.number = number;
    entry.kind = metadata.kind;
    entry.frames = metadata.frames;
    std::memcpy(entry.name, metadata.name, sizeof(entry.name));
    next(fs, now_us);
}
}
