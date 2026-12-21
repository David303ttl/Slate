/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "timing_profile.h"
#include "audio_output.h"
#include "foreground.h"
#include <cassert>
#include <type_traits>
#include <cstring>
#include <initializer_list>

static_assert(SLATE_TIMING_DAC_ISR == 0 && SLATE_TIMING_PRODUCER == 1 &&
    SLATE_TIMING_FOREGROUND == 2 && SLATE_TIMING_BLOCK_PREPARE == 3 &&
    SLATE_TIMING_EVENT_COLLECTION == 4 && SLATE_TIMING_EVENT_RENDER == 5 &&
    SLATE_TIMING_OUTPUT_CONVERSION == 6 && SLATE_TIMING_SCOPE_COUNT == 7,
    "snapshot scope identities");
static_assert(std::is_trivially_copyable<slate::ProfileWindow>::value,
    "foreground-owned fixed record");
namespace {
uint32_t counter;
uint32_t reads;
uint32_t read_advance;
void observe(slate_timing_scope scope, uint32_t start, uint32_t end, uint16_t frames) {
    counter = start;
    { slate::ProfileProbe probe(scope, frames); counter = end; }
}
void complete(uint32_t cycles) {
    slate::timing_block_begin();
    counter = cycles;
    slate::timing_block_complete(0);
}
SLATE_TEST(windows) {
    using namespace slate;
    timing_profile_initialize(false);
    assert(!timing_profile_arm(0, 0));
    assert(timing_profile_window().flags == 0);
    timing_profile_initialize(true);
    assert(!timing_profile_arm(0, UINT32_MAX));
    assert(!timing_profile_stop(0));
    assert(timing_profile_arm(0, profile_group_engine));
    assert(!timing_profile_arm(0, 0));
    assert(!timing_profile_stop(1));
    timing_block_begin();
    timing_block_cancel();
    assert(timing_profile_window().state == ProfileState::armed);
    complete(500);
    assert(timing_profile_window().state == ProfileState::active);
    assert(timing_profile_window().blocks == 0);
    assert(timing_profile_window().first_block == 0);
    assert(!timing_profile_stop(2));
    timing_block_begin();
    observe(SLATE_TIMING_A_RENDER, UINT32_MAX - 4, 5, 31);
    observe(SLATE_TIMING_A_RENDER, 7, 9, 1);
    timing_phase_record(SLATE_TIMING_EVENT_RENDER, 1, 31);
    timing_foreground_record(SLATE_TIMING_USB, 9);
    timing_timbre_context(0, 1, 1, false);
    timing_timbre_context(1, 0, 1, false);
    timing_block_flags(profile_wavetable_fade | profile_wavetable_dual_fade);
    counter = 100;
    timing_block_complete(0);
    const auto& window = timing_profile_window();
    assert(window.blocks == 1 && window.first_block == 2 && window.last_block == 2);
    assert(window.wavetable_dual_fade_blocks == 1);
    assert(window.wavetable_fade_blocks == 1 && (window.peak.context.flags & profile_wavetable_fade));
    const auto& render = window.scopes[SLATE_TIMING_A_RENDER];
    assert(render.total_cycles == 12 && render.invocations == 2 && render.processed_frames == 32);
    assert(render.active_blocks == 1 && render.maximum_cycles == 12);
    assert(window.scopes[SLATE_TIMING_EVENT_RENDER].total_cycles == 30);
    assert(window.scopes[SLATE_TIMING_FOREGROUND].invocations == 1);
    assert(window.scopes[SLATE_TIMING_USB].invocations == 0);
    timing_block_begin();
    observe(SLATE_TIMING_A_RENDER, 0, 999, 32);
    timing_timbre_context(0, 1, 1, false);
    timing_timbre_context(1, 0, 1, false);
    timing_block_flags(profile_wavetable_fade);
    timing_block_cancel();
    assert(render.total_cycles == 12);
    assert(timing_profile_stop(1));
    assert(!timing_profile_stop(1));
    timing_block_begin();
    timing_timbre_context(0, 1, 1, false);
    timing_block_flags(profile_wavetable_fade);
    counter = 90;
    timing_block_complete(0);
    assert(window.state == ProfileState::frozen && window.blocks == 2 && window.last_block == 3);
    assert(window.wavetable_fade_blocks == 1);
    assert(render.active_blocks == 1 && render.maximum_cycles == 12);
    assert(window.scopes[SLATE_TIMING_PRODUCER].total_cycles == 190);
    const ProfileWindow frozen = window;
    complete(10000);
    timing_foreground_record(SLATE_TIMING_USB, 10000);
    observe(SLATE_TIMING_A_RENDER, 0, 10000, 32);
    assert(!timing_profile_stop(1));
    assert(!timing_profile_arm(0, 0));
    assert(std::memcmp(&window, &frozen, sizeof(window)) == 0);
    assert(timing_profile_arm(1, 0));
    complete(1);
    assert(timing_profile_stop(2));
    complete(0);
    assert(window.blocks == 1 && window.peak.block == window.first_block);
    assert(window.wavetable_fade_blocks == 0);
    assert(window.scopes[SLATE_TIMING_PRODUCER].invocations == 1);
    assert(window.scopes[SLATE_TIMING_A_RENDER].invocations == 0);
}
SLATE_TEST(arithmetic) {
    using namespace slate;
    ProfileStatistics statistics{};
    statistics.total_cycles = UINT64_MAX - 2;
    statistics.invocations = UINT32_MAX;
    statistics.active_blocks = UINT32_MAX;
    statistics.processed_frames = UINT32_MAX - 1;
    assert(profile_accumulate(statistics, 3, 1, 2, true));
    assert(statistics.total_cycles == UINT64_MAX && statistics.invocations == UINT32_MAX);
    assert(statistics.active_blocks == UINT32_MAX && statistics.processed_frames == UINT32_MAX);
    uint16_t short_count = UINT16_MAX;
    assert(profile_add(short_count, static_cast<uint16_t>(1)) && short_count == UINT16_MAX);
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, profile_group_engine));
    complete(1);
    timing_block_begin();
    observe(SLATE_TIMING_A_RENDER, 0, UINT32_MAX, 32);
    observe(SLATE_TIMING_A_RENDER, 0, 1, 32);
    counter = 9;
    timing_block_complete(UINT32_MAX - 10);
    assert(timing_profile_window().flags & profile_overflow);
    assert(timing_profile_window().scopes[SLATE_TIMING_A_RENDER].maximum_cycles == UINT32_MAX);
    assert(timing_profile_window().scopes[SLATE_TIMING_PRODUCER].maximum_cycles == 20);
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, 0));
    complete(0);
    // 600 seconds at the native 32-frame cadence, rounded upward.
    for (uint32_t block = 0; block < 788092; ++block) complete(127904);
    const auto& window = timing_profile_window();
    assert(window.blocks == 788092);
    assert(window.scopes[SLATE_TIMING_PRODUCER].total_cycles == UINT64_C(100800119168));
    assert(window.histogram[6] == window.blocks);
    assert(window.flags == profile_available);
}
SLATE_TEST(selection) {
    using namespace slate;
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, 0));
    complete(1);
    timing_block_begin();
    reads = 0;
    { ProfileProbe probe(SLATE_TIMING_A_RENDER, 32); }
    { ProfileProbe probe(SLATE_TIMING_B_LOWPASS, 32); }
    assert(reads == 0);
    counter = 20;
    timing_block_complete(0);
    assert(timing_profile_stop(1));
    complete(1);
    assert(timing_profile_arm(1, profile_group_engine | profile_group_dsp));
    complete(1);
    timing_block_begin();
    reads = 0;
    { ProfileProbe probe(ProfileDspOperation::source, 32); }
    { ProfileProbe probe(ProfileDspOperation::source_prepare, 32); }
    assert(reads == 0);
    {
        ProfileProbe render(SLATE_TIMING_A_RENDER, 32);
        { ProfileProbe source_prepare(ProfileDspOperation::source_prepare, 32); counter += 3; }
        counter += 8;
    }
    { ProfileProbe validation(SLATE_TIMING_ENVELOPE_NOTE_ACTION); counter += 2; }
    { ProfileProbe probe(SLATE_TIMING_B_LOWPASS, 32); counter += 4; }
    assert(reads == 8);
    timing_block_complete(0);
    assert(timing_profile_window().scopes[SLATE_TIMING_A_RENDER].total_cycles == 11);
    assert(timing_profile_window().scopes[SLATE_TIMING_A_SOURCE_PREPARE].total_cycles == 3);
    assert(timing_profile_window().scopes[SLATE_TIMING_ENVELOPE_NOTE_ACTION].total_cycles == 2);
    assert(timing_profile_window().scopes[SLATE_TIMING_B_LOWPASS].total_cycles == 4);
}
SLATE_TEST(hot_path_selection) {
    using namespace slate;
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, profile_group_foreground | profile_group_dsp_detail));
    complete(1);
    timing_block_begin();
    reads = 0;
    observe(SLATE_TIMING_SCRATCH_DSP_A, 10, 60, 16);
    observe(SLATE_TIMING_SCRATCH_RUNTIME_A, 60, 70, 0);
    { ForegroundProbe probe(SLATE_TIMING_MIDI_EDIT_STAGE); }
    timing_foreground_record(SLATE_TIMING_MIDI_EDIT_APPLY, 30);
    assert(reads == 2);
    counter = 90;
    timing_block_complete(0);
    const auto& dsp = timing_profile_window();
    assert(dsp.scopes[SLATE_TIMING_SCRATCH_DSP_A].total_cycles == 50);
    assert(dsp.scopes[SLATE_TIMING_SCRATCH_DSP_A].processed_frames == 16);
    assert(dsp.peak.scope_cycles[SLATE_TIMING_SCRATCH_DSP_A] == 50);
    assert(dsp.scopes[SLATE_TIMING_SCRATCH_RUNTIME_A].invocations == 0);
    assert(dsp.scopes[SLATE_TIMING_MIDI_EDIT_APPLY].invocations == 0);
    assert(dsp.scopes[SLATE_TIMING_MIDI].total_cycles == 30);
    assert(dsp.scopes[SLATE_TIMING_FOREGROUND].total_cycles == 30);
    assert(timing_profile_stop(1));
    complete(1);

    assert(timing_profile_arm(1, profile_group_foreground | profile_group_runtime_detail));
    complete(1);
    timing_block_begin();
    observe(SLATE_TIMING_SCRATCH_RUNTIME_A, 3, 9, 0);
    counter = 10;
    { ForegroundProbe probe(SLATE_TIMING_MIDI_EDIT_STAGE); counter += 7; }
    timing_foreground_record(SLATE_TIMING_MIDI_EDIT_APPLY, 20);
    timing_foreground_record(SLATE_TIMING_MIDI_INPUT, 30);
    counter = 90;
    timing_block_complete(0);
    const auto& runtime = timing_profile_window();
    assert(runtime.peak.scope_cycles[SLATE_TIMING_SCRATCH_DSP_A] == 0);
    assert(runtime.peak.scope_cycles[SLATE_TIMING_SCRATCH_RUNTIME_A] == 6);
    assert(runtime.scopes[SLATE_TIMING_MIDI_EDIT_STAGE].total_cycles == 7);
    assert(runtime.scopes[SLATE_TIMING_MIDI_EDIT_APPLY].total_cycles == 20);
    assert(runtime.scopes[SLATE_TIMING_MIDI_INPUT].total_cycles == 30);
    assert(runtime.scopes[SLATE_TIMING_MIDI].invocations == 2);
    assert(runtime.scopes[SLATE_TIMING_MIDI].total_cycles == 50);
    assert(runtime.scopes[SLATE_TIMING_FOREGROUND].total_cycles == 50);
}
SLATE_TEST(coherent_peak) {
    using namespace slate;
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, 0));
    complete(0);
    for (uint32_t event_count : {1u, 2u, 3u}) {
        timing_block_begin();
        timing_block_events(event_count);
        for (uint8_t index = 0; index < event_count; ++index)
            timing_block_event(index, index == 0 ? 0 : SLATE_AUDIO_BLOCK_FRAMES - 1,
                               1u << (index % 2), event_count * 10u);
        timing_block_segment();
        timing_phase_record(SLATE_TIMING_EVENT_RENDER, 0, event_count * 10);
        counter = event_count == 3 ? 120 : 100;
        timing_block_complete(0);
        const auto& peak = timing_profile_window().peak;
        assert(peak.context.events == (event_count == 3 ? 3 : 1));
        assert(peak.scope_cycles[SLATE_TIMING_EVENT_RENDER] == (event_count == 3 ? 30 : 10));
        const auto& admission = timing_profile_window().admission;
        assert(admission.events == event_count);
        assert(admission.event_offsets[0] == (event_count == 1 ? 0 :
            (event_count == 2 ? 0x1f00u : 0x1f1f00u)));
        assert(admission.timbres == (event_count == 1 ? 1u : 3u));
    }
    assert(timing_profile_window().maximum_deferred_event_age_us == 30);
    assert(timing_profile_window().peak.block == timing_profile_window().last_block);
    assert(timing_profile_window().peak.block == timing_profile_window().first_block + 2);
    for (const uint8_t members : {0, 1, 2}) {
        timing_block_begin();
        timing_block_events(3);
        timing_block_event(0, 0, 1, 0);
        timing_block_event(1, 1, 2, 0);
        timing_block_event(2, SLATE_AUDIO_BLOCK_FRAMES - 1, 1, 0);
        timing_timbre_context(0, 0, members, false);
        timing_timbre_context(1, 0, 1, false);
        counter = 100;
        timing_block_complete(0);
        const auto& admission = timing_profile_window().admission;
        assert(admission.members[0] == members && admission.members[1] == 1);
        assert(admission.block == timing_profile_window().last_block);
    }
    timing_block_begin();
    timing_block_events(maximum_block_due_event_records);
    for (uint8_t index = 0; index < maximum_block_due_event_records; ++index)
        timing_block_event(index, index, 1, 0);
    counter = 200;
    timing_block_complete(0);
    const auto& window = timing_profile_window();
    assert((window.flags & profile_overflow) == 0 && window.admission.events == maximum_block_due_event_records);
    for (uint32_t index = 0; index < maximum_block_due_event_records; ++index) {
        const auto word = index / profile_event_offsets_per_word;
        const auto shift = (index % profile_event_offsets_per_word) * profile_event_offset_bits;
        assert(static_cast<uint8_t>(window.admission.event_offsets[word] >> shift) == index);
        assert(window.peak.context.event_offsets[word] == window.admission.event_offsets[word]);
    }
}
SLATE_TEST(foreground_and_identity) {
    using namespace slate;
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, profile_group_foreground));
    complete(0);
    uint32_t overruns = 0;
    counter = 0;
    reads = 0;
    service_slice<SLATE_TIMING_USB>(overruns, [] { counter += 1000; }, [] { counter += 10; });
    assert(reads == 2 && overruns == 0);
    const auto& window = timing_profile_window();
    assert(window.scopes[SLATE_TIMING_USB].total_cycles == 10);
    assert(window.scopes[SLATE_TIMING_FOREGROUND].maximum_cycles == 10);
    timing_usb_service_arrival(UINT32_MAX - 4);
    timing_host_service_arrival(0);
    timing_usb_service_arrival(5);
    timing_host_service_arrival(25);
    assert(window.usb_service_maximum_gap_us == 10 && window.host_service_maximum_gap_us == 25);
    {
        ForegroundProbe probe(SLATE_TIMING_RECORD_IO);
        counter += 6;
        probe.attribute_to(SLATE_TIMING_SECTOR_WAIT);
    }
    assert(window.scopes[SLATE_TIMING_RECORD_IO].invocations == 0);
    assert(window.scopes[SLATE_TIMING_SECTOR_WAIT].maximum_cycles == 6);
    assert(window.scopes[SLATE_TIMING_FOREGROUND].invocations == 1);
    timing_block_begin();
    timing_timbre_context(0, 0, 1, false);
    { ProfileProbe probe(SLATE_TIMING_A_RENDER, 32); }
    counter = 100;
    timing_block_complete(0);
    assert(window.engines[0] == 0);
    assert(window.peak.render_invocations[0] == 1 && window.peak.render_frames[0] == 32);
    assert(window.scopes[SLATE_TIMING_A_RENDER].invocations == 0);
    timing_block_begin();
    timing_timbre_context(0, 1, 3, true);
    timing_block_cancel();
    assert(window.engines[0] == 0);
    timing_block_begin();
    timing_timbre_context(0, 1, 3, true);
    counter = 200;
    timing_block_complete(0);
    assert(window.engines[0] == profile_mixed_engine);
    assert(window.peak.context.engines[0] == 1 && window.peak.context.members[0] == 3);
    assert(window.peak.context.flags & profile_binding_transition);
}
SLATE_TEST(collector_tail) {
    using namespace slate;
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, 0));
    complete(0);
    read_advance = 7;
    complete(100);
    const auto& window = timing_profile_window();
    assert(window.peak.cycles == 100);
    assert(window.peak.scope_cycles[SLATE_TIMING_COLLECTOR_COMMIT] == 7);
    assert(timing_profile_stop(window.epoch));
    read_advance = 11;
    complete(100);
    read_advance = 0;
    const auto& tail = window.scopes[SLATE_TIMING_COLLECTOR_COMMIT];
    assert(tail.total_cycles == 18 && tail.maximum_cycles == 11);
    assert(tail.invocations == 2 && tail.active_blocks == 2);
    assert(window.peak.scope_cycles[SLATE_TIMING_COLLECTOR_COMMIT] == 7);
}
SLATE_TEST(conversion_fault) {
    using namespace slate;
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, 0));
    timing_output_conversion_valid(false);
    assert(timing_profile_window().flags == profile_available);
    complete(0);
    timing_block_begin();
    timing_output_conversion_valid(true);
    counter = 100;
    timing_block_complete(0);
    assert(!(timing_profile_window().flags & profile_conversion_fault));
    timing_block_begin();
    timing_output_conversion_valid(false);
    counter = 200;
    timing_block_complete(0);
    assert(timing_profile_window().flags & profile_conversion_fault);
    timing_block_begin();
    timing_output_conversion_valid(true);
    counter = 300;
    timing_block_complete(0);
    assert(timing_profile_window().flags & profile_conversion_fault);
}
}
extern "C" uint32_t slate_platform_cycles_now(void) {
    ++reads;
    const uint32_t result = counter;
    counter += read_advance;
    return result;
}
extern "C" uint32_t slate_platform_time_us(void) { return counter; }
extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
SLATE_TEST(window_starts_idle_and_scopes_map_to_groups) {
    slate::ProfileWindow window{};
    assert(window.state == slate::ProfileState::idle);
    assert(slate::profile_scope_groups[SLATE_TIMING_A_RENDER] == slate::profile_group_engine);
    assert(slate::profile_scope_groups[SLATE_TIMING_B_LOWPASS] == slate::profile_group_dsp);
    assert(slate::profile_scope_groups[SLATE_TIMING_USB] == slate::profile_group_foreground);
}
