/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TIMING_PROFILE_H
#define SLATE_TIMING_PROFILE_H
#if defined(SLATE_TIMING)
#include "timing.h"
#include "instrument_limits.h"
#include <limits>
namespace slate {
constexpr uint32_t profile_static_target_bytes = 3072;
constexpr uint32_t profile_percent_scale = 100;
constexpr uint32_t profile_event_offsets_per_word = sizeof(uint32_t);
constexpr uint32_t profile_event_offset_bits = std::numeric_limits<uint8_t>::digits;
constexpr uint32_t profile_admission_timbre_shift = 8;
constexpr uint32_t profile_admission_a_member_shift = 16;
constexpr uint32_t profile_admission_b_member_shift = 24;
constexpr uint32_t profile_event_record_capacity =
    profile_event_offset_words * profile_event_offsets_per_word;
static_assert(profile_event_record_capacity >= maximum_block_due_event_records,
              "profile offsets must hold every admitted block input event");
struct ProfileSpanSum {
    uint32_t cycles;
    uint16_t invocations;
    uint16_t frames;
};
struct ProfileContext {
    uint32_t events;
    uint32_t segments;
    uint32_t flags;
    uint32_t engines[voice_allocation_timbre_count];
    uint32_t members[voice_allocation_timbre_count];
    uint32_t event_offsets[profile_event_offset_words];
    uint32_t event_timbres;
};
struct ProfileAdmission {
    uint32_t block;
    uint32_t events;
    uint32_t event_offsets[profile_event_offset_words];
    uint32_t timbres;
    uint32_t members[voice_allocation_timbre_count];
};
struct ProfilePeak {
    uint32_t block;
    uint32_t cycles;
    ProfileContext context;
    uint32_t scope_cycles[SLATE_PROFILE_SCOPE_COUNT];
    uint16_t render_invocations[voice_allocation_timbre_count];
    uint16_t render_frames[voice_allocation_timbre_count];
};
struct ProfileWindow {
    ProfileStatistics scopes[SLATE_PROFILE_SCOPE_COUNT];
    ProfilePeak peak;
    ProfileAdmission admission;
    uint32_t histogram[profile_histogram_bins];
    uint32_t epoch;
    uint32_t flags;
    uint32_t blocks;
    uint32_t first_block;
    uint32_t last_block;
    uint32_t wavetable_fade_blocks;
    uint32_t wavetable_dual_fade_blocks;
    uint32_t maximum_deferred_event_age_us;
    uint32_t usb_service_maximum_gap_us;
    uint32_t host_service_maximum_gap_us;
    uint32_t engines[voice_allocation_timbre_count];
    ProfileState state;
    uint8_t groups;
};
constexpr uint32_t profile_block_scope_count = SLATE_TIMING_SCRATCH_RUNTIME_B + 1;
static_assert(profile_block_scope_count == SLATE_TIMING_MIDI_INPUT, "contiguous per-block scopes");
struct ProfileBlock {
    ProfileSpanSum scopes[profile_block_scope_count];
    ProfileContext context;
    bool overflow;
};
static_assert(sizeof(ProfileWindow) + sizeof(ProfileBlock) < profile_static_target_bytes,
              "bounded timing-only collector state");

void timing_profile_initialize(bool available);
bool timing_profile_arm(uint32_t previous_epoch, uint32_t groups);
bool timing_profile_stop(uint32_t epoch);
const ProfileWindow& timing_profile_window();
void timing_block_begin();
void timing_block_cancel();
/* Fold successful-block detail before the producer's end timestamp. Record
 * subsequent statistics/histogram/peak bookkeeping as collector_commit. */
uint32_t timing_block_complete(uint32_t start);
void timing_phase_record(slate_timing_scope scope, uint32_t start, uint32_t end);
void timing_foreground_record(slate_timing_scope owner, uint32_t cycles);
void timing_usb_service_arrival(uint32_t now_us);
void timing_host_service_arrival(uint32_t now_us);
void timing_block_events(uint32_t events);
void timing_block_event(uint8_t index, uint16_t offset, uint8_t timbre_mask,
                        uint32_t deferred_age_us);
void timing_block_segment();
void timing_block_flags(uint32_t flags);
void timing_output_conversion_valid(bool valid);
void timing_timbre_context(uint8_t timbre, uint32_t engine, uint8_t members, bool transition);

class ForegroundProbe {
public:
    explicit ForegroundProbe(slate_timing_scope scope, bool active = true);
    ~ForegroundProbe();
    void attribute_to(slate_timing_scope scope) { scope_ = scope; }
private:
    ForegroundProbe(const ForegroundProbe&);
    ForegroundProbe& operator=(const ForegroundProbe&);
    slate_timing_scope scope_;
    bool enabled_;
    uint32_t start_;
};

template<class Counter> inline bool profile_add(Counter& value, Counter increment) {
    constexpr Counter maximum = static_cast<Counter>(~Counter{0});
    if (increment > maximum - value) { value = maximum; return true; }
    value = static_cast<Counter>(value + increment);
    return false;
}
inline bool profile_accumulate(ProfileStatistics& statistics, uint32_t cycles,
                                uint32_t invocations, uint32_t frames, bool block) {
    bool overflow = profile_add(statistics.total_cycles, static_cast<uint64_t>(cycles));
    overflow |= profile_add(statistics.invocations, invocations);
    overflow |= profile_add(statistics.processed_frames, frames);
    if (block) overflow |= profile_add(statistics.active_blocks, UINT32_C(1));
    if (cycles > statistics.maximum_cycles) statistics.maximum_cycles = cycles;
    return overflow;
}

/* One selected whole operation, never a sample recurrence. A disabled group
 * performs no counter read. Keep probe objects local to their operation. */
class ProfileProbe {
public:
    explicit ProfileProbe(slate_timing_scope scope, uint16_t frames = 0);
    /* Resolves A/B from the enclosing engine prepare/render callback. Outside
     * that synchronous boundary the operation is not observed. */
    explicit ProfileProbe(ProfileDspOperation operation, uint16_t frames);
    ~ProfileProbe();
private:
    ProfileProbe(const ProfileProbe&);
    ProfileProbe& operator=(const ProfileProbe&);
    slate_timing_scope scope_;
    bool enabled_;
    uint32_t start_;
};
}
#endif
#endif
