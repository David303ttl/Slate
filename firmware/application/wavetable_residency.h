/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_WAVETABLE_RESIDENCY_H
#define SLATE_WAVETABLE_RESIDENCY_H

#include "wavetable_control_values.h"
#include "wavetable_set.h"
#include "wavetable_storage.h"

namespace slate {
inline constexpr uint8_t wavetable_pair_count = 3;
inline constexpr uint32_t wavetable_pair_bytes = wavetable_oscillator_count * wavetable_format::morph_pcm_max_bytes;
static_assert(maximum_engine_banks * wavetable_format::single_pcm_max_bytes <= wavetable_pair_bytes);

enum class WavetableLaneSource : uint8_t {
    unused,
    current,
    stored
};

struct WavetableRequest {
    struct Lane {
        WavetableLaneSource source{};
        uint8_t number{}, frame{};
    } lanes[maximum_engine_banks]{};
    // FM reads SINGLE only and keeps an operator silent when its file is missing.
    bool fm{};
};

WavetableRequest engine_bank_request(EngineId engine, const slate_parameter_value* values);

// Owns the PCM of the published sound, the sound fading out, the audition original and one candidate. All calls
// run in the foreground. Only the candidate pair is ever written, and no storage command targets PCM directly.
class WavetableResidency {
public:
    FatStatus begin(const WavetableRequest& request, uint32_t epoch);
    uint64_t generation() const { return generation_; }
    void step(Fat32&, uint32_t now_us);
    void cancel(Fat32&);
    FatStatus status() const { return status_; }
    // Null unless the complete candidate belongs to this generation and its medium is still present. Controls staged
    // from it may finish adoption after the key is gone.
    const WavetableSet* candidate(const Fat32&, uint64_t generation) const;

    const WavetableSet& published() const { return set(published_).resident; }
    uint8_t stale_lanes(uint32_t epoch) const;
    // Makes the candidate the published sound once the renderer adopted controls staged from it. The candidate keeps
    // its pair until then. False while the previous transition holds its pair.
    bool publish(uint64_t generation);
    bool confirm_unchanged(Fat32& fs, uint64_t generation);
    bool retiring() const { return retiring_ != no_pair; }
    void release_retired() { retiring_ = no_pair; }

    bool hold_original();
    const WavetableSet& original() const { return set(original_).resident; }
    bool restore_original(Fat32&);
    void release_original() { holding_ = false; }

    bool pin_morph_b(uint64_t generation);
    bool morph_holding() const { return morph_holding_; }
    const WavetableSet& morph_banks(bool use_b) const {
        const uint8_t pair = use_b ? morph_b_pair_ : morph_a_pair_;
        return pair < no_pair ? set(pair).resident : set(published_).resident;
    }
    void switch_published_morph(bool use_b);
    void release_morph();

private:
    enum class Stage : uint8_t { open, read, copy };
    static constexpr uint8_t no_pair = wavetable_pair_count;
    struct Pair {
        WavetableSet resident;
        uint32_t epochs[maximum_engine_banks];
        uint8_t content_sha256[maximum_engine_banks][wavetable_format::frame_digest_bytes];
        bool fm;
    };
    static const Pair empty_set;

    alignas(uint32_t) uint8_t pcm_[wavetable_pair_count][wavetable_pair_bytes]{};
    Pair sets_[wavetable_pair_count]{};
    WavetableReadJob reader_{};
    WavetableRequest request_{};
    uint64_t generation_{};
    uint32_t epoch_{}, copied_{};
    const WavetableBank* copy_from_{};
    FatStatus status_{FatStatus::ready};
    Stage stage_{Stage::open};
    uint8_t published_{no_pair}, retiring_{no_pair}, original_{no_pair}, candidate_{no_pair}, lane_{};
    uint8_t morph_a_pair_{no_pair}, morph_b_pair_{no_pair};
    bool holding_{}, morph_holding_{}, reads_storage_{};

    const Pair& set(uint8_t pair) const { return pair < no_pair ? sets_[pair] : empty_set; }
    uint8_t free_pair() const;
    uint8_t* lane_pcm() { return pcm_[candidate_] + lane_ * (request_.fm ? wavetable_format::single_pcm_max_bytes :
                                                                          wavetable_format::morph_pcm_max_bytes); }
    void advance(Fat32&, uint32_t now_us);
    void open_lane(Fat32&, uint32_t now_us);
    void read_lane(Fat32&);
    void copy_lane();
    void start_copy(const WavetableBank& from, uint8_t number, const uint8_t* digest);
    const WavetableBank* matching(const WavetableBankMetadata&, uint8_t frame) const;
    void next_lane();
    void fail(Fat32&, FatStatus);
    void replace_published(uint8_t pair);
};

inline constexpr uint32_t wavetable_residency_metadata_bytes = 2048;
static_assert(sizeof(WavetableResidency) <=
              wavetable_pair_count * wavetable_pair_bytes + wavetable_residency_metadata_bytes);
}
#endif
