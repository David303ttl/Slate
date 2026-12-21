/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "preset_storage.h"
#include "elapsed_time.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif

namespace slate::preset {
FatStatus StorageJob::save(Fat32& fs, uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us,
                           const Candidate& source, uint8_t project, uint8_t bank) {
    if (active()) return FatStatus::busy;
    const auto admission = fs.locate(epoch, kind, slot, now_us, handle_, project, bank);
    if (admission != FatStatus::pending) return admission;
    codec_.begin_write({kind, Frame::local, slot}, source);
    clearing_pattern_ = false;
    started_ = now_us;
    bytes_ = 0;
    return status_ = FatStatus::pending;
}

FatStatus StorageJob::delete_pattern(Fat32& fs, uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us,
                                     uint8_t project, uint8_t bank) {
    if (active()) return FatStatus::busy;
    if (!pattern_kind(kind)) return FatStatus::range;
    const auto admission = fs.locate(epoch, kind, slot, now_us, handle_, project, bank);
    if (admission != FatStatus::pending) return admission;
    identity_ = {kind, Frame::local, slot};
    destination_ = nullptr;
    clearing_pattern_ = true;
    started_ = now_us;
    bytes_ = 0;
    return status_ = FatStatus::pending;
}

FatStatus StorageJob::open(Fat32& fs, uint32_t epoch, Kind kind, uint16_t slot, uint32_t now_us,
                           Candidate* destination, uint8_t project, uint8_t bank) {
    if (active()) return FatStatus::busy;
    const auto admission = fs.open(epoch, kind, slot, now_us, handle_, project, bank);
    if (admission != FatStatus::pending) return admission;
    identity_ = {kind, Frame::local, slot};
    clearing_pattern_ = false;
    destination_ = destination;
    started_ = now_us;
    bytes_ = 0;
    return status_ = FatStatus::pending;
}

void StorageJob::finish(Fat32& fs, FatStatus status) {
    fs.close(handle_);
    destination_ = nullptr;
    clearing_pattern_ = false;
    status_ = status;
}

void StorageJob::step(Fat32& fs, uint32_t now_us) {
    if (!active()) return;
    if (handle_.epoch != fs.epoch()) return finish(fs, FatStatus::stale);
    if (elapsed(now_us, started_, Fat32::job_duration_us)) return finish(fs, FatStatus::timeout);
    const auto status = fs.status();
#if defined(SLATE_TIMING)
    ForegroundProbe probe(SLATE_TIMING_RECORD_CODEC, status == FatStatus::located ||
                         status == FatStatus::input || (status == FatStatus::bytes && destination_));
#endif
    switch (status) {
    case FatStatus::pending: return;
    case FatStatus::located: {
        if (clearing_pattern_) {
            const auto result = fs.clear_pattern_record(handle_);
            if (result != FatStatus::pending) finish(fs, result);
            return;
        }
        if (!codec_.prepare(codec_slice_bytes)) {
            if (codec_.result() != Result::working) finish(fs, FatStatus::write_fail);
            return;
        }
        bytes_ = static_cast<uint16_t>(codec_.encoded_size());
        if (const auto result = fs.begin_write(handle_, bytes_); result != FatStatus::input && result != FatStatus::pending)
            finish(fs, result);
        return;
    }
    case FatStatus::input: {
        uint16_t capacity;
        auto* span = fs.write_span(handle_, capacity);
        const auto count = codec_.write(span, capacity < codec_slice_bytes ? capacity : codec_slice_bytes);
        if (!count || codec_.result() == Result::bad_payload) return finish(fs, FatStatus::write_fail);
        return fs.advance_write(handle_, static_cast<uint16_t>(count));
    }
    case FatStatus::written: return finish(fs, clearing_pattern_ ? FatStatus::deleted : FatStatus::saved);
    case FatStatus::bytes: {
        if (!destination_) return finish(fs, FatStatus::occupied);
        if (!bytes_) {
            bytes_ = fs.length();
            codec_.begin_read(identity_, bytes_, *destination_);
        }
        uint8_t chunk[codec_slice_bytes];
        const auto count = fs.read(handle_, chunk, sizeof(chunk));
        const auto result = codec_.read(chunk, count);
        if (result == Result::unsupported_version) return finish(fs, FatStatus::version);
        if (result != Result::working && result != Result::complete) return finish(fs, FatStatus::damaged);
        return;
    }
    case FatStatus::end:
        return finish(fs, codec_.result() == Result::complete ? FatStatus::loaded : FatStatus::damaged);
    default: return finish(fs, status);
    }
}
}
