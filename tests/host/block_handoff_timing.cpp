/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "block_handoff.h"
#include "audio_block_timing.h"
#include "cycles.h"
#include "timing.h"
#include "timing_profile.h"
#include "audio_producer.h"
#include "production_engines.h"
#include "time_units.h"
#include <cassert>
#include <cstdint>
#include "audio_test_support.h"

#if !defined(SLATE_TIMING)
#error "block handoff timing checks require SLATE_TIMING"
#endif

namespace {
// Faked cycle counter and render observers; reset before every test.
struct TimingFakes {
    uint32_t cycle_reads = 0;
    uint32_t synthetic_cycles = 0;
    slate::BlockHandoff* observed_handoff = nullptr;
    slate_audio_frame* observed_output = nullptr;
    bool verify_burst_boundaries = false;
    uint32_t injected_preemption_cycles = 0;
    bool close_publication = false;
    slate::MidiService* producer_midi = nullptr;
    slate::SynthesisKernel* producer_kernel = nullptr;
    slate::ControlPublication* producer_controls = nullptr;
};
TimingFakes fake;
void reset_fakes() { fake = TimingFakes{}; }
const bool fakes_setup = slate::test::set_host_test_setup(reset_fakes);

void render_producer(void*, slate_audio_frame* output, uint16_t frames, bool& silent) {
    fake.observed_handoff->render(*fake.producer_midi, *fake.producer_kernel, *fake.producer_controls,
                             output, frames, 1000, nullptr, &silent);
    if (fake.close_publication) slate_audio_ring_close();
}
void consume_block() {
    slate_audio_frame frame{};
    for (uint32_t index = 0; index < SLATE_AUDIO_BLOCK_FRAMES; ++index)
        assert(test_audio_consume(&frame));
}
void assert_phase_statistics(uint32_t expected_samples,
                             uint32_t prepare_cycles,
                             uint32_t collection_cycles,
                             uint32_t event_render_cycles,
                             uint32_t conversion_cycles) {
    slate::CycleStatistics scopes[SLATE_TIMING_SCOPE_COUNT]{};
    slate::timing_snapshot(scopes);
    for (uint32_t index = 0; index < 3; ++index)
        assert(scopes[index].samples == 0);

    const uint32_t expected_cycles[4] = {
        prepare_cycles, collection_cycles, event_render_cycles, conversion_cycles};
    for (uint32_t index = 0; index < 4; ++index) {
        const slate::CycleStatistics& statistics =
            scopes[SLATE_TIMING_BLOCK_PREPARE + index];
        assert(statistics.current == expected_cycles[index]);
        assert(statistics.maximum == expected_cycles[index]);
        assert(statistics.samples == expected_samples);
        assert(statistics.sequence == expected_samples);
    }
}

void enqueue_note_burst(slate::MidiService& midi) {
    constexpr uint8_t usb_channel_one_note_on = SLATE_MIDI_USB_CHANNEL_FIRST + 1u;
    constexpr uint8_t note_on_channel_one = SLATE_MIDI_NOTE_ON | SLATE_MIDI_CHANNEL_1_INDEX;
    constexpr uint8_t first_key = 48;
    constexpr uint8_t note_velocity = 64;
    for (uint8_t offset = 0; offset < 16; ++offset) {
        const uint8_t packet[SLATE_MIDI_USB_PACKET_BYTES] = {
            usb_channel_one_note_on,
            note_on_channel_one,
            static_cast<uint8_t>(first_key + offset),
            note_velocity};
        slate_midi_capture_usb(packet, 1, 0);
        for (uint32_t pass = 0; pass < SLATE_MIDI_PORT_COUNT; ++pass)
            slate::service_midi(midi, 0);
    }
}

// Runs first: the timing statistics it checks are process-wide and start empty.
SLATE_TEST(render_rejects_invalid_spans_and_bounds_due_events) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    slate_audio_frame output[SLATE_AUDIO_BLOCK_FRAMES]{};
    fake.observed_handoff = &handoff;
    fake.observed_output = output;

    handoff.render(midi, kernel, controls, nullptr, SLATE_AUDIO_BLOCK_FRAMES);
    handoff.render(midi, kernel, controls, output, 0);
    handoff.render(midi, kernel, controls, output,
                   static_cast<uint16_t>(SLATE_AUDIO_BLOCK_FRAMES + 1u));
    assert(fake.cycle_reads == 0);
    assert_phase_statistics(0, 0, 0, 0, 0);

    handoff.render(midi, kernel, controls, output, SLATE_AUDIO_BLOCK_FRAMES);
    assert(fake.cycle_reads == 8);
    assert_phase_statistics(1, 2, 4, 6, 8);

    enqueue_note_burst(midi);
    for (slate_audio_frame& frame : output) frame = {UINT32_MAX, UINT32_MAX};
    fake.cycle_reads = 0;
    fake.verify_burst_boundaries = true;
    handoff.render(midi, kernel, controls, output, SLATE_AUDIO_BLOCK_FRAMES);
    fake.verify_burst_boundaries = false;
    assert(handoff.input_count() == slate::maximum_block_due_event_records);
    assert(handoff.input_metrics(0).held_count == slate::maximum_block_due_event_records);
    assert(fake.cycle_reads == 8);
    assert_phase_statistics(2, 2, 4, 6, 8);
    constexpr uint32_t burst_events = 16;
    const uint32_t block_duration_us = slate::audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
    handoff.render(midi, kernel, controls, output, SLATE_AUDIO_BLOCK_FRAMES, block_duration_us);
    assert(handoff.input_count() + slate::maximum_block_due_event_records == burst_events);
    assert(handoff.input_metrics(0).held_count == burst_events);
    handoff.render(midi, kernel, controls, output, SLATE_AUDIO_BLOCK_FRAMES, 2 * block_duration_us);
    assert(handoff.input_count() == 0);
}

SLATE_TEST(coherent_producer) {
    using namespace slate;
    slate_midi_capture_init();
    MidiService midi{};
    initialize_midi(midi);
    SynthesisKernel kernel{};
    kernel.initialize();
    ControlPublication controls{};
    controls.initialize();
    BlockHandoff handoff{};
    handoff.initialize();
    fake.observed_handoff = &handoff;
    fake.producer_midi = &midi;
    fake.producer_kernel = &kernel;
    fake.producer_controls = &controls;
    AudioProducer producer{};
    initialize_audio_producer(producer);
    connect_audio_block(producer, nullptr, render_producer);
    slate_audio_ring_reset(0);
    timing_profile_initialize(true);
    assert(timing_profile_arm(0, 0));
    fake.cycle_reads = 0;
    assert(produce_audio_block(producer));
    consume_block();
    assert(timing_profile_window().blocks == 0);
    for (uint32_t offset : {0u, 24u}) {
        const uint8_t packet[SLATE_MIDI_USB_PACKET_BYTES] = {
            SLATE_MIDI_USB_CHANNEL_FIRST + 1, SLATE_MIDI_NOTE_ON, 60, 100};
        slate_midi_capture_usb(packet, 1, 1000 + offset);
        for (uint32_t pass = 0; pass < SLATE_MIDI_PORT_COUNT; ++pass) service_midi(midi, 1000 + offset);
    }
    fake.injected_preemption_cycles = 1000;
    assert(produce_audio_block(producer));
    consume_block();
    const auto& window = timing_profile_window();
    assert(window.blocks == 1 && window.peak.block == 2);
    assert(window.peak.context.events == 2 && window.peak.context.segments == 2);
    assert(window.peak.context.flags & profile_retrigger);
    CycleStatistics lifetime[SLATE_TIMING_SCOPE_COUNT]{};
    timing_snapshot(lifetime);
    assert(window.peak.cycles == lifetime[SLATE_TIMING_PRODUCER].current);
    for (uint32_t scope = SLATE_TIMING_BLOCK_PREPARE; scope <= SLATE_TIMING_OUTPUT_CONVERSION; ++scope)
        assert(window.peak.scope_cycles[scope] == lifetime[scope].current);
    assert(window.peak.scope_cycles[SLATE_TIMING_EVENT_RENDER] >= 1000);
    const auto peak = window.peak;
    assert(timing_profile_stop(window.epoch));
    fake.close_publication = true;
    assert(!produce_audio_block(producer));
    assert(window.blocks == 1 && window.state == ProfileState::active);
    assert(window.peak.block == peak.block && window.peak.cycles == peak.cycles);
    fake.close_publication = false;
    slate_audio_ring_reset(0);
    assert(produce_audio_block(producer));
    assert(window.blocks == 2 && window.last_block == 3 && window.state == ProfileState::frozen);
    assert(window.peak.block == peak.block && window.peak.cycles == peak.cycles);
}

SLATE_TEST(acid_events_and_deadline_land_on_the_requested_samples) {
    using namespace slate;
    slate_midi_capture_init();
    MidiService midi{};
    initialize_midi(midi);
    SynthesisKernel kernel{};
    kernel.initialize();
    ControlPublication controls{};
    controls.initialize();
    BlockHandoff handoff{};
    handoff.initialize();
    slate_audio_frame output[SLATE_AUDIO_BLOCK_FRAMES]{};

    const auto& acid = *ProductionEngineSet::find(EngineId::acid);
    slate_parameter_value engine_values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    assert(generated_defaults(acid, engine_values));
    assert(kernel.request_binding(0, acid.id) == CoreStatus::applied);
    assert(controls.stage(0, acid, engine_values, acid.parameter_layout->count) == ControlStageStatus::staged);
    handoff.render(midi, kernel, controls, output, SLATE_AUDIO_BLOCK_FRAMES, 1000);
    constexpr uint8_t binding_transition_block_limit = 4;
    for (uint8_t block = 0; block < binding_transition_block_limit &&
                            kernel.binding_transition_pending(0); ++block)
        handoff.render(midi, kernel, controls, output, SLATE_AUDIO_BLOCK_FRAMES, 1000);
    assert(!kernel.binding_transition_pending(0));
    slate_parameter_value value{};
    value.discrete = 300;
    assert(handoff.set_transport_setting(SLATE_PARAMETER_TRANSPORT_INTERNAL_TEMPO, value, 1000));
    value.discrete = 48;
    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_ACID_ROOT, value));

    AcidPatternPayload pattern{};
    assert(initialize_acid_pattern(pattern));
    pattern.length = 2;
    pattern.timing[0] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.timing[1] = SLATE_PARAMETER_ACID_TIME_KIND_NOTE;
    pattern.pitch[0] = acid_pack_pitch(0, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    pattern.pitch[1] = acid_pack_pitch(7, SLATE_PARAMETER_ACID_PITCH_OCTAVE_BASE, false, false);
    PatternRevision revision{};
    assert(handoff.acid_slot_revision(0, 0, revision));
    assert(handoff.set_acid_working_pattern(0, revision, pattern));
    assert(handoff.acid_slot_revision(0, 0, revision));
    value.discrete = SLATE_PARAMETER_LINEAR_MODE_ACID;
    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_LINEAR_MODE, value));
    assert(handoff.queue_acid_slot(0, revision));
    handoff.command_transport(TransportCommand::start);

    const uint64_t origin = handoff.next_sample();
    const auto sample_for_tick = [origin](uint32_t tick) {
        const uint64_t numerator = uint64_t{tick} * SLATE_CORE_CLOCK_HZ * 60;
        const uint64_t denominator = uint64_t{192} * 300 * SLATE_AUDIO_FRAME_CYCLES;
        return origin + (numerator + denominator - 1) / denominator;
    };
    const auto now_us = [&handoff]() {
        return static_cast<uint32_t>(1000 + handoff.next_sample() * SLATE_AUDIO_FRAME_CYCLES /
                                     core_cycles_per_microsecond);
    };
    const auto render_block = [&] {
        handoff.render(midi, kernel, controls, output, SLATE_AUDIO_BLOCK_FRAMES, now_us());
    };
    const auto render_to = [&](uint64_t target) {
        while (handoff.next_sample() + SLATE_AUDIO_BLOCK_FRAMES <= target) render_block();
        assert(target >= handoff.next_sample() &&
               target < handoff.next_sample() + SLATE_AUDIO_BLOCK_FRAMES);
    };

    render_block();
    assert(handoff.gate_open(0));
    assert(handoff.test_note_admission_count() == 1 && handoff.test_last_admission_frame_offset() == 0);
    const auto release_sample = sample_for_tick(24);
    render_to(release_sample);
    assert(handoff.gate_open(0));
    const auto release_block = handoff.next_sample();
    assert(release_sample >= release_block && release_sample < release_block + SLATE_AUDIO_BLOCK_FRAMES);
    render_block();
    assert(handoff.next_sample() == release_block + SLATE_AUDIO_BLOCK_FRAMES && !handoff.gate_open(0));
    assert(handoff.test_last_release_frame_offset() == release_sample - release_block);

    const auto next_note_sample = sample_for_tick(48);
    render_to(next_note_sample);
    assert(!handoff.gate_open(0));
    const auto next_note_block = handoff.next_sample();
    assert(next_note_sample >= next_note_block && next_note_sample < next_note_block + SLATE_AUDIO_BLOCK_FRAMES);
    render_block();
    assert(handoff.next_sample() == next_note_block + SLATE_AUDIO_BLOCK_FRAMES && handoff.gate_open(0));
    assert(handoff.test_note_admission_count() == 2 &&
           handoff.test_last_admission_frame_offset() == next_note_sample - next_note_block);
}

}

extern "C" uint32_t slate_platform_cycles_now(void) {
    ++fake.cycle_reads;
    fake.synthetic_cycles += fake.cycle_reads;
    if (fake.injected_preemption_cycles != 0 && fake.cycle_reads % 10 == 7) {
        fake.synthetic_cycles += fake.injected_preemption_cycles;
        fake.injected_preemption_cycles = 0;
    }
    if (fake.verify_burst_boundaries) {
        switch (fake.cycle_reads) {
        case 1:
            assert(fake.observed_handoff->input_count() == 0);
            assert(fake.observed_handoff->input_metrics(0).held_count == 0);
            assert(fake.observed_output[0].left == UINT32_MAX);
            break;
        case 2:
        case 3:
            assert(fake.observed_handoff->input_count() == 0);
            assert(fake.observed_handoff->input_metrics(0).held_count == 0);
            break;
        case 4:
            assert(fake.observed_handoff->input_count() == slate::maximum_block_due_event_records);
            break;
        case 5:
            assert(fake.observed_output[0].left == UINT32_MAX);
            break;
        case 6:
            assert(fake.observed_output[0].left == UINT32_MAX);
            break;
        case 7:
            assert(fake.observed_output[0].left == UINT32_MAX);
            break;
        case 8:
            for (uint32_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame) {
                assert(fake.observed_output[frame].left == SLATE_AUDIO_SILENCE);
                assert(fake.observed_output[frame].right == SLATE_AUDIO_SILENCE);
            }
            break;
        default:
            assert(false);
            break;
        }
    }
    return fake.synthetic_cycles;
}

extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" uint32_t slate_platform_time_us(void) { return 1000; }
extern "C" int slate_platform_audio_init(void) { return 1; }
extern "C" int slate_platform_audio_start(void) { return 1; }



