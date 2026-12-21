/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "timing.h"
#if defined(SLATE_TIMING)
#include "interrupts.h"
#include "cycles.h"
#include "timing_profile.h"
#include "audio_output.h"
#include "saturating_counter.h"
#include <algorithm>
#include <array>
struct ServiceArrival {
    uint32_t previous_us;
    bool observed;
};
struct slate_timing_state {
    slate::CycleStatistics scopes[SLATE_TIMING_SCOPE_COUNT];
    slate::CycleStatistics usb_irq;
    slate::CycleStatistics host_irq;
    slate::ProfileWindow window;
    slate::ProfileBlock block;
    bool capturing;
    bool stopping;
    uint8_t current_timbre;
    uint32_t filter_resets;
    ServiceArrival usb_service;
    ServiceArrival host_service;
};
slate_timing_state slate_cycle_diagnostics;
static_assert(sizeof(slate_timing_state) - sizeof(slate_cycle_diagnostics.scopes) <=
                  slate::profile_static_target_bytes, "timing-only state bound");

namespace {
constexpr auto histogram_limits() {
    std::array<uint32_t, slate::profile_histogram_bins - 1> result{};
    for (uint32_t index = 0; index < result.size(); ++index)
        result[index] = SLATE_AUDIO_BLOCK_CYCLES * slate::profile_histogram_percent[index] /
                        slate::profile_percent_scale;
    return result;
}
constexpr auto producer_histogram_limits = histogram_limits();
void record_overflow(bool overflow) {
    if (overflow) slate_cycle_diagnostics.window.flags |= slate::profile_overflow;
}
void add_work(slate_timing_scope scope, uint16_t frames) {
    auto& block = slate_cycle_diagnostics.block;
    auto& sum = block.scopes[scope];
    block.overflow |= slate::profile_add(sum.invocations, static_cast<uint16_t>(1));
    block.overflow |= slate::profile_add(sum.frames, frames);
}
void add_elapsed(slate_timing_scope scope, uint32_t cycles) {
    auto& block = slate_cycle_diagnostics.block;
    block.overflow |= slate::profile_add(block.scopes[scope].cycles, cycles);
}
void merge_engine(uint32_t& aggregate, uint32_t engine) {
    if (engine == slate::profile_unobserved_engine) return;
    if (aggregate == slate::profile_unobserved_engine) aggregate = engine;
    else if (aggregate != engine) aggregate = slate::profile_mixed_engine;
}
void clear_window() {
    slate_cycle_diagnostics.window = {};
    slate_cycle_diagnostics.usb_service = {};
    slate_cycle_diagnostics.host_service = {};
    for (auto& engine : slate_cycle_diagnostics.window.engines) engine = slate::profile_unobserved_engine;
}
bool engine_callback(slate_timing_scope scope) {
    return scope >= SLATE_TIMING_A_PREPARE && scope <= SLATE_TIMING_B_RENDER;
}
uint32_t block_scope_count(uint8_t groups) {
    return (groups & (slate::profile_group_dsp_detail | slate::profile_group_runtime_detail)) != 0
        ? slate::profile_block_scope_count : SLATE_TIMING_PRESET_ADOPTION + 1;
}
}
extern "C" void slate_timing_record(slate_timing_scope scope, uint32_t start, uint32_t end) {
    if (scope < SLATE_TIMING_DAC_ISR || scope >= SLATE_TIMING_SCOPE_COUNT) return;
    slate::record_cycles(slate_cycle_diagnostics.scopes[scope], start, end);
}
extern "C" void slate_timing_record_usb_irq(uint32_t start, uint32_t end) {
    slate::record_cycles(slate_cycle_diagnostics.usb_irq, start, end);
}
namespace {
slate::CycleStatistics snapshot_irq(const slate::CycleStatistics& irq) {
    const uint32_t mask = slate_platform_interrupt_save();
    const auto result = irq;
    slate_platform_interrupt_restore(mask);
    return result;
}
}
slate::CycleStatistics slate::timing_usb_irq_snapshot() { return snapshot_irq(slate_cycle_diagnostics.usb_irq); }
extern "C" void slate_timing_record_host_irq(uint32_t start, uint32_t end) {
    slate::record_cycles(slate_cycle_diagnostics.host_irq, start, end);
}
slate::CycleStatistics slate::timing_host_irq_snapshot() { return snapshot_irq(slate_cycle_diagnostics.host_irq); }
void slate::timing_snapshot(CycleStatistics (&result)[SLATE_TIMING_SCOPE_COUNT]) {
    const uint32_t mask = slate_platform_interrupt_save();
    for (uint32_t index = 0; index < SLATE_TIMING_SCOPE_COUNT; ++index) result[index] = slate_cycle_diagnostics.scopes[index];
    slate_platform_interrupt_restore(mask);
}
void slate::timing_record_filter_resets(uint32_t count) {
    slate_cycle_diagnostics.filter_resets = slate_saturating_add(slate_cycle_diagnostics.filter_resets, count);
}
uint32_t slate::timing_filter_resets() { return slate_cycle_diagnostics.filter_resets; }

void slate::timing_profile_initialize(bool available) {
    clear_window();
    slate_cycle_diagnostics.window.flags = available ? static_cast<uint32_t>(profile_available) : 0;
    slate_cycle_diagnostics.capturing = false;
    slate_cycle_diagnostics.stopping = false;
    slate_cycle_diagnostics.current_timbre = voice_allocation_timbre_count;
}
bool slate::timing_profile_arm(uint32_t previous_epoch, uint32_t groups) {
    auto& state = slate_cycle_diagnostics;
    auto& window = state.window;
    if ((window.flags & profile_available) == 0 || (groups & ~static_cast<uint32_t>(profile_group_mask)) != 0 ||
        (window.state != ProfileState::idle && window.state != ProfileState::frozen) ||
        previous_epoch != window.epoch || previous_epoch == UINT32_MAX) return false;
    clear_window();
    window.epoch = previous_epoch + 1;
    window.flags = profile_available;
    window.groups = static_cast<uint8_t>(groups);
    window.state = ProfileState::armed;
    state.stopping = false;
    state.capturing = false;
    return true;
}
bool slate::timing_profile_stop(uint32_t epoch) {
    auto& state = slate_cycle_diagnostics;
    if (state.window.state != ProfileState::active || epoch != state.window.epoch || state.stopping)
        return false;
    state.stopping = true;
    return true;
}
const slate::ProfileWindow& slate::timing_profile_window() { return slate_cycle_diagnostics.window; }
void slate::timing_block_begin() {
    auto& state = slate_cycle_diagnostics;
    state.capturing = state.window.state == ProfileState::active;
    state.current_timbre = voice_allocation_timbre_count;
    if (!state.capturing) return;
    std::fill_n(state.block.scopes, block_scope_count(state.window.groups), ProfileSpanSum{});
    state.block.context = {};
    state.block.overflow = false;
    for (auto& engine : state.block.context.engines) engine = profile_unobserved_engine;
}
void slate::timing_block_cancel() {
    slate_cycle_diagnostics.capturing = false;
    slate_cycle_diagnostics.current_timbre = voice_allocation_timbre_count;
}
uint32_t slate::timing_block_complete(uint32_t start) {
    auto& state = slate_cycle_diagnostics;
    auto& window = state.window;
    if (state.capturing) {
        record_overflow(state.block.overflow);
        const auto& context = state.block.context;
        if ((context.flags & profile_wavetable_fade) && context.members[0] && context.members[1]) {
            record_overflow(profile_add(window.wavetable_fade_blocks, UINT32_C(1)));
            if (context.flags & profile_wavetable_dual_fade)
                record_overflow(profile_add(window.wavetable_dual_fade_blocks, UINT32_C(1)));
        }
        const uint32_t scope_count = block_scope_count(window.groups);
        for (uint32_t index = SLATE_TIMING_BLOCK_PREPARE; index < scope_count; ++index) {
            const auto& sum = state.block.scopes[index];
            if (sum.invocations != 0 && (profile_scope_groups[index] == profile_group_baseline ||
                (window.groups & profile_scope_groups[index]) != 0))
                record_overflow(profile_accumulate(window.scopes[index], sum.cycles,
                                                   sum.invocations, sum.frames, true));
        }
        for (uint8_t timbre = 0; timbre < voice_allocation_timbre_count; ++timbre)
            merge_engine(window.engines[timbre], state.block.context.engines[timbre]);
    }
    const uint32_t end = slate_platform_cycles_now();
    const uint32_t cycles = end - start;
    slate_timing_record(SLATE_TIMING_PRODUCER, start, end);
    const uint32_t block_sequence = state.scopes[SLATE_TIMING_PRODUCER].sequence;
    const bool captured = state.capturing;
    if (state.capturing) {
        record_overflow(profile_add(window.blocks, UINT32_C(1)));
        if (window.blocks == 1) window.first_block = block_sequence;
        window.last_block = block_sequence;
        record_overflow(profile_accumulate(window.scopes[SLATE_TIMING_PRODUCER], cycles, 1,
                                           SLATE_AUDIO_BLOCK_FRAMES, true));
        uint32_t bin = 0;
        while (bin < producer_histogram_limits.size() && cycles > producer_histogram_limits[bin]) ++bin;
        record_overflow(profile_add(window.histogram[bin], UINT32_C(1)));
        const auto& context = state.block.context;
        const auto& previous = window.admission;
        const bool both_active = context.members[0] != 0 && context.members[1] != 0;
        const bool previous_both_active = previous.members[0] != 0 && previous.members[1] != 0;
        const uint32_t members = context.members[0] + context.members[1];
        const uint32_t previous_members = previous.members[0] + previous.members[1];
        if (context.events > window.admission.events ||
            (context.events == previous.events && (context.event_timbres > previous.timbres ||
             (context.event_timbres == previous.timbres &&
              ((both_active && !previous_both_active) ||
               (both_active == previous_both_active && members > previous_members)))))) {
            auto& admission = window.admission;
            admission.block = block_sequence;
            admission.events = context.events;
            admission.timbres = context.event_timbres;
            for (uint32_t index = 0; index < profile_event_offset_words; ++index)
                admission.event_offsets[index] = context.event_offsets[index];
            for (uint8_t timbre = 0; timbre < voice_allocation_timbre_count; ++timbre)
                admission.members[timbre] = context.members[timbre];
        }
        if (window.blocks == 1 || cycles > window.peak.cycles) {
            window.peak.block = block_sequence;
            window.peak.cycles = cycles;
            window.peak.context = state.block.context;
            const uint32_t scope_count = block_scope_count(window.groups);
            for (uint32_t index = 0; index < scope_count; ++index)
                window.peak.scope_cycles[index] = state.block.scopes[index].cycles;
            window.peak.scope_cycles[SLATE_TIMING_PRODUCER] = cycles;
            for (uint8_t timbre = 0; timbre < voice_allocation_timbre_count; ++timbre) {
                const auto& render = state.block.scopes[SLATE_TIMING_A_RENDER + timbre];
                window.peak.render_invocations[timbre] = render.invocations;
                window.peak.render_frames[timbre] = render.frames;
            }
        }
        if (state.stopping) window.state = ProfileState::frozen;
    } else if (window.state == ProfileState::armed) window.state = ProfileState::active;
    state.capturing = false;
    if (captured) {
        // Publication is complete. Observe its collector tail separately; the
        // final timestamp and this tail-stat update are outside both spans.
        const uint32_t tail = slate_platform_cycles_now() - end;
        record_overflow(profile_accumulate(window.scopes[SLATE_TIMING_COLLECTOR_COMMIT], tail, 1, 0, true));
        if (window.peak.block == block_sequence)
            window.peak.scope_cycles[SLATE_TIMING_COLLECTOR_COMMIT] = tail;
    }
    return cycles;
}
void slate::timing_phase_record(slate_timing_scope scope, uint32_t start, uint32_t end) {
    if (scope < SLATE_TIMING_BLOCK_PREPARE || scope > SLATE_TIMING_OUTPUT_CONVERSION) return;
    slate_timing_record(scope, start, end);
    if (slate_cycle_diagnostics.capturing) {
        add_work(scope, 0);
        add_elapsed(scope, end - start);
    }
}
void slate::timing_foreground_record(slate_timing_scope owner, uint32_t cycles) {
    auto& window = slate_cycle_diagnostics.window;
    if (window.state != ProfileState::active) return;
    record_overflow(profile_accumulate(window.scopes[SLATE_TIMING_FOREGROUND], cycles, 1, 0, false));
    if (owner <= SLATE_TIMING_FOREGROUND || owner >= SLATE_PROFILE_SCOPE_COUNT) return;
    const int parent = profile_scope_parents[owner];
    if (parent > SLATE_TIMING_FOREGROUND && (window.groups & profile_scope_groups[parent]) != 0)
        record_overflow(profile_accumulate(window.scopes[parent], cycles, 1, 0, false));
    if ((window.groups & profile_scope_groups[owner]) != 0)
        record_overflow(profile_accumulate(window.scopes[owner], cycles, 1, 0, false));
}
namespace {
bool foreground_capture_active() {
    const auto& window = slate_cycle_diagnostics.window;
    return window.state == slate::ProfileState::active && (window.groups & slate::profile_group_foreground) != 0;
}
void service_arrival(ServiceArrival& service, uint32_t now_us, uint32_t& maximum_gap_us) {
    if (!foreground_capture_active()) return;
    if (service.observed) {
        const uint32_t gap_us = now_us - service.previous_us;
        if (gap_us > maximum_gap_us) maximum_gap_us = gap_us;
    }
    service = {now_us, true};
}
}
void slate::timing_usb_service_arrival(uint32_t now_us) {
    auto& state = slate_cycle_diagnostics;
    service_arrival(state.usb_service, now_us, state.window.usb_service_maximum_gap_us);
}
void slate::timing_host_service_arrival(uint32_t now_us) {
    auto& state = slate_cycle_diagnostics;
    service_arrival(state.host_service, now_us, state.window.host_service_maximum_gap_us);
}
slate::ForegroundProbe::ForegroundProbe(slate_timing_scope scope, bool active)
    : scope_(scope), enabled_(active && slate_cycle_diagnostics.window.state == ProfileState::active &&
                              (slate_cycle_diagnostics.window.groups & profile_scope_groups[scope]) != 0),
      start_(enabled_ ? slate_platform_cycles_now() : 0) {}
slate::ForegroundProbe::~ForegroundProbe() {
    if (enabled_)
        record_overflow(profile_accumulate(slate_cycle_diagnostics.window.scopes[scope_],
                                           slate_platform_cycles_now() - start_, 1, 0, false));
}
slate::ProfileProbe::ProfileProbe(slate_timing_scope scope, uint16_t frames)
    : scope_(scope), enabled_(false), start_(0) {
    const auto& state = slate_cycle_diagnostics;
    if (!state.capturing || scope < SLATE_TIMING_A_PREPARE || scope >= profile_block_scope_count ||
        profile_scope_groups[scope] == profile_group_foreground) return;
    if (engine_callback(scope))
        slate_cycle_diagnostics.current_timbre = static_cast<uint8_t>(
            scope <= SLATE_TIMING_B_PREPARE ? scope - SLATE_TIMING_A_PREPARE : scope - SLATE_TIMING_A_RENDER);
    enabled_ = (state.window.groups & profile_scope_groups[scope]) != 0;
    if (enabled_ || scope == SLATE_TIMING_A_RENDER || scope == SLATE_TIMING_B_RENDER)
        add_work(scope, frames);
    if (enabled_) start_ = slate_platform_cycles_now();
}
slate::ProfileProbe::ProfileProbe(ProfileDspOperation operation, uint16_t frames)
    : ProfileProbe(slate_cycle_diagnostics.current_timbre < voice_allocation_timbre_count ?
        static_cast<slate_timing_scope>(static_cast<uint32_t>(operation) + slate_cycle_diagnostics.current_timbre) :
        static_cast<slate_timing_scope>(SLATE_PROFILE_SCOPE_COUNT), frames) {}
slate::ProfileProbe::~ProfileProbe() {
    if (enabled_ && slate_cycle_diagnostics.capturing)
        add_elapsed(scope_, slate_platform_cycles_now() - start_);
    if (engine_callback(scope_)) slate_cycle_diagnostics.current_timbre = voice_allocation_timbre_count;
}
void slate::timing_block_events(uint32_t events) {
    if (slate_cycle_diagnostics.capturing) slate_cycle_diagnostics.block.context.events = events;
}
void slate::timing_block_event(uint8_t index, uint16_t offset, uint8_t timbre_mask,
                               uint32_t deferred_age_us) {
    auto& state = slate_cycle_diagnostics;
    if (!state.capturing) return;
    if (index >= profile_event_record_capacity || offset >= SLATE_AUDIO_BLOCK_FRAMES) {
        state.block.overflow = true;
        return;
    }
    state.block.context.event_offsets[index / profile_event_offsets_per_word] |=
        static_cast<uint32_t>(offset) << ((index % profile_event_offsets_per_word) * profile_event_offset_bits);
    state.block.context.event_timbres |= timbre_mask;
    if (deferred_age_us > state.window.maximum_deferred_event_age_us)
        state.window.maximum_deferred_event_age_us = deferred_age_us;
}
void slate::timing_block_segment() {
    auto& state = slate_cycle_diagnostics;
    if (state.capturing)
        state.block.overflow |= profile_add(state.block.context.segments, UINT32_C(1));
}
void slate::timing_block_flags(uint32_t flags) {
    if (slate_cycle_diagnostics.capturing) slate_cycle_diagnostics.block.context.flags |= flags;
}
void slate::timing_output_conversion_valid(bool valid) {
    auto& state = slate_cycle_diagnostics;
    if (state.capturing && !valid) state.window.flags |= profile_conversion_fault;
}
void slate::timing_timbre_context(uint8_t timbre, uint32_t engine, uint8_t members, bool transition) {
    auto& state = slate_cycle_diagnostics;
    if (!state.capturing || timbre >= voice_allocation_timbre_count) return;
    merge_engine(state.block.context.engines[timbre], engine);
    auto& maximum_members = state.block.context.members[timbre];
    if (members > maximum_members) maximum_members = members;
    if (transition) state.block.context.flags |= profile_binding_transition;
}
#endif
