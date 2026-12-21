/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "wavetable_residency.h"
#include "bytes_equal.h"
#include <cstring>

namespace slate {
const WavetableResidency::Pair WavetableResidency::empty_set{};

namespace {
constexpr uint8_t units_per_slice = 2;
constexpr uint32_t copy_chunk_bytes = 1024;

uint32_t resident_bytes(const WavetableBank& bank) {
    return bank.frames * wavetable_stored_samples(bank.start_level) * wavetable_format::pcm_sample_bytes;
}
}

uint8_t WavetableResidency::free_pair() const {
    for (uint8_t pair = 0; pair < wavetable_pair_count; ++pair)
        if (pair != published_ && pair != retiring_ && !(holding_ && pair == original_) &&
            !(morph_holding_ && (pair == morph_a_pair_ || pair == morph_b_pair_)))
            return pair;
    return no_pair;
}

FatStatus WavetableResidency::begin(const WavetableRequest& request, uint32_t epoch) {
    if (status_ == FatStatus::pending || status_ == FatStatus::loaded) return FatStatus::busy;
    bool referenced = false;
    reads_storage_ = false;
    for (uint8_t lane = 0; lane < maximum_engine_banks; ++lane) {
        const auto& wanted = request.lanes[lane];
        if (wanted.source == WavetableLaneSource::unused) continue;
        if ((!request.fm && lane >= wavetable_oscillator_count) ||
            (wanted.source == WavetableLaneSource::current ? published_ == no_pair || set(published_).fm != request.fm :
             !wanted.frame || wanted.frame > wavetable_format::single_maximum_frame_count)) return FatStatus::range;
        referenced = true;
        reads_storage_ |= wanted.source == WavetableLaneSource::stored;
    }
    const auto pair = referenced ? free_pair() : no_pair;
    if (referenced && pair == no_pair) return FatStatus::busy;
    candidate_ = pair;
    request_ = request;
    epoch_ = epoch;
    ++generation_;
    lane_ = 0;
    stage_ = Stage::open;
    if (!referenced) return status_ = FatStatus::loaded;
    sets_[pair] = {};
    sets_[pair].fm = request.fm;
    return status_ = FatStatus::pending;
}

void WavetableResidency::cancel(Fat32& fs) {
    if (status_ == FatStatus::pending || status_ == FatStatus::loaded) fail(fs, FatStatus::ready);
}

void WavetableResidency::fail(Fat32& fs, FatStatus result) {
    reader_.cancel(fs);
    candidate_ = no_pair;
    status_ = result;
}

void WavetableResidency::step(Fat32& fs, uint32_t now_us) {
    for (uint8_t unit = 0; unit < units_per_slice && status_ == FatStatus::pending; ++unit) {
        advance(fs, now_us);
        if (reader_.status() == FatStatus::located) return;
    }
}

void WavetableResidency::advance(Fat32& fs, uint32_t now_us) {
    switch (stage_) {
    case Stage::open: return open_lane(fs, now_us);
    case Stage::read: return read_lane(fs);
    case Stage::copy: return copy_lane();
    }
}

void WavetableResidency::next_lane() {
    stage_ = Stage::open;
    if (++lane_ == maximum_engine_banks) status_ = FatStatus::loaded;
}

uint8_t WavetableResidency::stale_lanes(uint32_t epoch) const {
    uint8_t mask = 0;
    const auto& pair = set(published_);
    for (uint8_t slot = 0; slot < maximum_engine_banks; ++slot)
        if (pair.resident.banks[slot].resolved && pair.epochs[slot] != epoch)
            mask |= static_cast<uint8_t>(1u << slot);
    return mask;
}

void WavetableResidency::open_lane(Fat32& fs, uint32_t now_us) {
    const auto& wanted = request_.lanes[lane_];
    if (wanted.source == WavetableLaneSource::unused) return next_lane();
    if (wanted.source == WavetableLaneSource::current) {
        sets_[candidate_].epochs[lane_] = set(published_).epochs[lane_];
        const auto& bank = published().banks[lane_];
        if (bank.pcm) return start_copy(bank, bank.number, set(published_).content_sha256[lane_]);
        sets_[candidate_].resident.banks[lane_] = bank;
        return next_lane();
    }
    sets_[candidate_].epochs[lane_] = epoch_;
    const auto admitted = reader_.begin(fs, epoch_, wanted.number, now_us);
    if (admitted == FatStatus::pending) stage_ = Stage::read;
    else if (admitted != FatStatus::busy) fail(fs, admitted);
}

void WavetableResidency::read_lane(Fat32& fs) {
    const auto& wanted = request_.lanes[lane_];
    auto& target = sets_[candidate_];
    if (reader_.status() != FatStatus::located) {
        reader_.step(fs);
        if (reader_.status() == FatStatus::located) return;
    }
    const auto& metadata = reader_.metadata();
    switch (reader_.status()) {
    case FatStatus::pending: return;
    case FatStatus::located:
        if (request_.fm && metadata.kind != wavetable_format::single_kind) return fail(fs, FatStatus::unsupported);
        if (const auto* bank = matching(metadata, wanted.frame)) {
            reader_.cancel(fs);
            return start_copy(*bank, wanted.number, metadata.content_sha256);
        }
        reader_.load(fs, wanted.frame, lane_pcm(),
                     request_.fm ? wavetable_format::single_pcm_max_bytes : wavetable_format::morph_pcm_max_bytes);
        return;
    case FatStatus::loaded:
        target.resident.banks[lane_] = *reader_.bank();
        std::memcpy(target.content_sha256[lane_], metadata.content_sha256, sizeof(metadata.content_sha256));
        return next_lane();
    case FatStatus::missing:
        if (!request_.fm) break;
        target.resident.banks[lane_].number = wanted.number;
        target.resident.banks[lane_].resolved = true;
        return next_lane();
    default: break;
    }
    fail(fs, reader_.status());
}

const WavetableBank* WavetableResidency::matching(const WavetableBankMetadata& metadata, uint8_t frame) const {
    const uint8_t selected = metadata.kind == wavetable_format::single_kind ?
        effective_wavetable_frame(frame, metadata.frames) : 0;
    for (const auto& pair : sets_)
        for (uint8_t lane = 0; lane < maximum_engine_banks; ++lane) {
            const auto& bank = pair.resident.banks[lane];
            if (bank.pcm && bank.kind == metadata.kind && bank.source_frames == metadata.frames &&
                bank.start_level == metadata.first_row && bank.source_frame == selected &&
                bytes_equal(pair.content_sha256[lane], metadata.content_sha256, sizeof(metadata.content_sha256)))
                return &bank;
        }
    return nullptr;
}

void WavetableResidency::start_copy(const WavetableBank& from, uint8_t number, const uint8_t* digest) {
    request_.lanes[lane_].number = number;
    std::memcpy(sets_[candidate_].content_sha256[lane_], digest, wavetable_format::frame_digest_bytes);
    copy_from_ = &from;
    copied_ = 0;
    stage_ = Stage::copy;
}

// The source stays intact without a reference: only the candidate pair is written until this load ends.
void WavetableResidency::copy_lane() {
    const uint32_t left = resident_bytes(*copy_from_) - copied_;
    const uint32_t count = left < copy_chunk_bytes ? left : copy_chunk_bytes;
    std::memcpy(lane_pcm() + copied_, copy_from_->pcm + copied_, count);
    copied_ += count;
    if (count != left) return;
    auto& bank = sets_[candidate_].resident.banks[lane_];
    bank = *copy_from_;
    bank.number = request_.lanes[lane_].number;
    bank.pcm = lane_pcm();
    next_lane();
}

const WavetableSet* WavetableResidency::candidate(const Fat32& fs, uint64_t generation) const {
    return status_ == FatStatus::loaded && generation == generation_ && (!reads_storage_ || fs.epoch() == epoch_) ?
        &set(candidate_).resident : nullptr;
}

void WavetableResidency::replace_published(uint8_t pair) {
    retiring_ = published_;
    published_ = pair;
}

bool WavetableResidency::publish(uint64_t generation) {
    if (retiring() || status_ != FatStatus::loaded || generation != generation_) return false;
    replace_published(candidate_);
    if (morph_holding_) morph_a_pair_ = published_;
    candidate_ = no_pair;
    status_ = FatStatus::ready;
    return true;
}

bool WavetableResidency::confirm_unchanged(Fat32& fs, uint64_t generation) {
    if (retiring() || published_ == no_pair || status_ != FatStatus::loaded || generation != generation_)
        return false;
    const auto& next = set(candidate_);
    auto& current = sets_[published_];
    if (current.fm != next.fm) return false;
    for (uint8_t lane = 0; lane < maximum_engine_banks; ++lane) {
        const auto& bank = next.resident.banks[lane];
        const auto& kept = current.resident.banks[lane];
        if (bank.resolved != kept.resolved || bank.pcm != kept.pcm || !bank.same_sound(kept) ||
            bank.number != kept.number)
            return false;
    }
    for (uint8_t lane = 0; lane < maximum_engine_banks; ++lane)
        if (next.resident.banks[lane].resolved) current.epochs[lane] = next.epochs[lane];
    fail(fs, FatStatus::ready);
    return true;
}

bool WavetableResidency::hold_original() {
    if (holding_) return false;
    if (morph_holding_) {
        original_ = morph_a_pair_ != no_pair ? morph_a_pair_ : published_;
        morph_holding_ = false;
        morph_a_pair_ = no_pair;
        morph_b_pair_ = no_pair;
    } else {
        original_ = published_;
    }
    return holding_ = true;
}

bool WavetableResidency::restore_original(Fat32& fs) {
    cancel(fs);
    if (!holding_ || (retiring() && published_ != original_)) return false;
    if (published_ != original_) replace_published(original_);
    holding_ = false;
    return true;
}

bool WavetableResidency::pin_morph_b(uint64_t generation) {
    if (holding_ || published_ == no_pair || status_ != FatStatus::loaded || generation != generation_)
        return false;
    morph_a_pair_ = published_;
    morph_b_pair_ = candidate_;
    candidate_ = no_pair;
    status_ = FatStatus::ready;
    morph_holding_ = true;
    return true;
}

void WavetableResidency::switch_published_morph(bool use_b) {
    if (!morph_holding_ || retiring()) return;
    const uint8_t target = use_b ? morph_b_pair_ : morph_a_pair_;
    if (target < no_pair && target != published_) replace_published(target);
}

void WavetableResidency::release_morph() {
    if (!morph_holding_) return;
    if (published_ == morph_b_pair_ && morph_a_pair_ < no_pair && !retiring()) {
        replace_published(morph_a_pair_);
    }
    morph_holding_ = false;
    morph_a_pair_ = no_pair;
    morph_b_pair_ = no_pair;
}
}
