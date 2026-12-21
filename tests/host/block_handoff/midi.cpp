/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "block_handoff/support.h"

namespace {
struct HandoffTrace {
    slate::BlockHandoffTestPhase phases[8];
    uint8_t count;
    bool reset_usb_after_collect;
    bool close_ring_after_actions;
};

void observe_phase(void* context, slate::BlockHandoffTestPhase phase) {
    auto& trace = *static_cast<HandoffTrace*>(context);
    if (phase == slate::BlockHandoffTestPhase::before_controls_adopted ||
        phase == slate::BlockHandoffTestPhase::render_span) return;
    if (phase == slate::BlockHandoffTestPhase::events_applied) {
        if (!trace.close_ring_after_actions) return;
        trace.close_ring_after_actions = false;
        slate_audio_ring_close();
    }
    assert(trace.count < sizeof(trace.phases) / sizeof(trace.phases[0]));
    trace.phases[trace.count++] = phase;
    if (phase == slate::BlockHandoffTestPhase::events_collected && trace.reset_usb_after_collect) {
        trace.reset_usb_after_collect = false;
        slate_midi_capture_reset(SLATE_MIDI_USB);
    }
}

bool snapshot_recovery(slate::MidiService& midi, slate_midi_port port,
                       slate::MidiInputBoundary& boundary, uint32_t& generation) {
    return slate::begin_midi_input_boundary(midi, boundary) &&
           slate::pending_midi_recovery(midi, boundary, port, generation);
}

struct CaptureResetBoundaryTrace {
    bool reset_injected;
};

void inject_reset_after_lifecycle(void* context, slate::BlockHandoffTestPhase phase) {
    auto& trace = *static_cast<CaptureResetBoundaryTrace*>(context);
    if (phase == slate::BlockHandoffTestPhase::lifecycle_reconciled) {
        assert(!trace.reset_injected);
        slate_midi_capture_reset(SLATE_MIDI_USB);
        trace.reset_injected = true;
    }
}

struct CaptureResetGateTrace {
    uint8_t gate_count;
    bool controls_adopted;
};

void inject_capture_reset_after_boundary(void* context,
                                         slate::BlockHandoffTestPhase phase) {
    auto& trace = *static_cast<CaptureResetGateTrace*>(context);
    if (phase == slate::BlockHandoffTestPhase::before_controls_adopted) {
        ++trace.gate_count;
        slate_midi_capture_reset(SLATE_MIDI_USB);
        return;
    }
    if (phase != slate::BlockHandoffTestPhase::controls_adopted) return;
    trace.controls_adopted = true;
}

slate_midi_event direct_note_event(uint8_t kind, uint8_t key,
                                   uint64_t acceptance_sequence) {
    constexpr uint8_t note_velocity = 100;
    constexpr uint32_t capture_generation = 1;
    return {capture_generation, 0, acceptance_sequence,
            static_cast<uint16_t>((static_cast<uint16_t>(note_velocity) << SLATE_MIDI_DATA_BITS) | key),
            SLATE_MIDI_USB, SLATE_MIDI_CHANNEL_1_INDEX, kind, 0, 0};
}

slate::EngineRegistryEntry subtractive_fixture() {
    static constexpr slate::EngineRuntimeOps operations{nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr, prepare_fixture_controls};
    return {slate::EngineId::subtractive, {true, true}, {1, 1, 1, 0, 1, 1},
            &slate_engine_parameter_layouts[SLATE_ENGINE_PARAMETER_ENGINE_SUB], &operations, &slate::no_bank_fields};
}

void defaults(const slate_engine_parameter_layout& layout, uint32_t context,
              slate_parameter_value* values, uint16_t capacity) {
    assert(layout.count <= capacity);
    for (uint16_t index = 0; index < layout.count; ++index) {
        const auto* descriptor = layout.parameters[index];
        const auto descriptor_index = static_cast<uint32_t>(descriptor - slate_parameters);
        assert(slate_parameter_default(descriptor_index, context, &values[index]));
    }
}

void usb_zero_velocity_off(slate::MidiService& midi, uint8_t key, uint32_t capture_us) {
    usb_packet(midi, SLATE_MIDI_USB_CHANNEL_FIRST + 1, SLATE_MIDI_NOTE_ON,
               key, 0, capture_us);
}

void usb_pitch_bend(slate::MidiService& midi, uint16_t raw, uint32_t capture_us) {
    usb_packet(midi, SLATE_MIDI_USB_CHANNEL_FIRST + 6, SLATE_MIDI_PITCH,
               static_cast<uint8_t>(raw & SLATE_MIDI_DATA_MASK),
               static_cast<uint8_t>(raw >> SLATE_MIDI_DATA_BITS), capture_us);
}

void din_pitch_bend(slate::MidiService& midi, uint16_t raw, uint32_t capture_us) {
    const uint8_t message[3] = {
        SLATE_MIDI_PITCH,
        static_cast<uint8_t>(raw & SLATE_MIDI_DATA_MASK),
        static_cast<uint8_t>(raw >> SLATE_MIDI_DATA_BITS)};
    for (uint8_t byte : message) {
        slate_midi_capture_din(byte, capture_us);
        for (uint32_t pass = 0; pass < usb_service_passes; ++pass)
            slate::service_midi(midi, capture_us);
    }
}

bool reference_event_frame_offset(uint32_t capture_us, uint32_t block_start_us,
                                  uint16_t frames, uint16_t& frame_offset) {
    const int32_t signed_elapsed = static_cast<int32_t>(capture_us - block_start_us);
    if (signed_elapsed <= 0) {
        frame_offset = 0;
        return true;
    }
    const uint64_t elapsed_cycles = static_cast<uint64_t>(signed_elapsed) * SLATE_CORE_CLOCK_HZ;
    const uint64_t block_cycles = static_cast<uint64_t>(frames) *
                                  SLATE_AUDIO_FRAME_CYCLES * SLATE_MICROSECONDS_PER_SECOND;
    if (elapsed_cycles >= block_cycles) return false;
    uint16_t lower = 0;
    uint16_t upper = frames;
    while (static_cast<uint16_t>(lower + 1u) < upper) {
        const uint16_t middle = static_cast<uint16_t>(lower + (upper - lower) / 2u);
        if (static_cast<uint64_t>(middle) * SLATE_AUDIO_FRAME_CYCLES *
                SLATE_MICROSECONDS_PER_SECOND <= elapsed_cycles)
            lower = middle;
        else
            upper = middle;
    }
    frame_offset = lower;
    return true;
}

bool same_trace(const HandoffTrace& trace,
                const slate::BlockHandoffTestPhase* expected, uint8_t expected_count) {
    if (trace.count != expected_count) return false;
    for (uint8_t index = 0; index < expected_count; ++index)
        if (trace.phases[index] != expected[index]) return false;
    return true;
}

struct ProducerRenderContext {
    slate::BlockHandoff* handoff;
    slate::MidiService* midi;
    slate::SynthesisKernel* kernel;
    slate::ControlPublication* controls;
};

void render_from_producer(void* context, slate_audio_frame* output, uint16_t frames, bool& silent) {
    auto& fixture = *static_cast<ProducerRenderContext*>(context);
    fixture.handoff->render(*fixture.midi, *fixture.kernel, *fixture.controls,
                            output, frames, 0, nullptr, &silent);
}

SLATE_TEST(test_same_offset_order_and_cutoff_carry) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_note(midi, 60, 200);
    usb_zero_velocity_off(midi, 60, 200);
    render(handoff, midi, kernel, controls, 200);
    assert(handoff.input_count() == 2);
    assert(handoff.input_metrics(0).held_count == 0);
    assert(!handoff.input_metrics(0).has_selection);

    usb_note(midi, 61, 1100);
    render(handoff, midi, kernel, controls, 300);
    assert(handoff.input_count() == 0);
    assert(handoff.input_metrics(0).held_count == 0);
    render(handoff, midi, kernel, controls, 1100);
    assert(handoff.input_count() == 1);
    assert(handoff.input_metrics(0).selected_raw_key == 61);
}

SLATE_TEST(test_panic_clears_both_sources_and_allows_new_notes) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    const auto& engine = *slate::ProductionEngineSet::find(slate::EngineId::subtractive);
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_SUB_COUNT];
    defaults(*engine.parameter_layout, SLATE_CONTEXT_SUB_NEUTRAL, values,
             SLATE_ENGINE_PARAMETER_SUB_COUNT);
    for (uint8_t timbre = 0; timbre < slate::timbre_count; ++timbre) {
        assert(kernel.request_binding(timbre, engine.id) == slate::CoreStatus::applied);
        assert(controls.stage(timbre, engine, values, engine.parameter_layout->count) ==
               slate::ControlStageStatus::staged);
    }
    assert(handoff.set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));
    usb_note(midi, 60, 100);
    din_note(midi, 67, 100);
    usb_pitch_bend(midi, 12000, 100);
    slate_audio_frame frames[SLATE_AUDIO_BLOCK_FRAMES]{};
    handoff.render(midi, kernel, controls, frames, SLATE_AUDIO_BLOCK_FRAMES, 100);
    handoff.render(midi, kernel, controls, frames, SLATE_AUDIO_BLOCK_FRAMES, 900);
    assert(handoff.input_metrics(0).held_count == 2 && handoff.input_metrics(1).held_count == 2);
    assert(kernel.member_count(0) == 1 && kernel.member_count(1) == 1);
    assert(handoff.pitch_bend(0).raw != slate::midi_pitch_bend_center);
    usb_note(midi, 72, 1000);
    slate_midi_capture_din(0x90, 1000);
    slate_midi_capture_din(75, 1000);
    slate_midi_capture_din(100, 1000);

    handoff.panic(midi, kernel);
    for (uint8_t pass = 0; pass < 3 * SLATE_MIDI_PORT_COUNT; ++pass)
        slate::service_midi(midi, 1700);
    render(handoff, midi, kernel, controls, 1700);
    for (uint8_t timbre = 0; timbre < slate::timbre_count; ++timbre) {
        assert(handoff.input_metrics(timbre).held_count == 0);
        assert(handoff.input_metrics(timbre).input_loss_count == 0);
        assert(handoff.pitch_bend(timbre).raw == slate::midi_pitch_bend_center);
        assert(kernel.member_count(timbre) == 0 && controls.active(timbre)->generation == 1);
    }
    usb_note(midi, 64, 2500);
    handoff.render(midi, kernel, controls, frames, SLATE_AUDIO_BLOCK_FRAMES, 2500);
    assert(handoff.input_metrics(0).selected_raw_key == 64 && kernel.member_count(0) == 1);
    assert(handoff.input_metrics(1).selected_raw_key == 64 && kernel.member_count(1) == 1);
}

SLATE_TEST(test_capture_reset_after_lifecycle_reconciliation) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_note(midi, 60);
    render(handoff, midi, kernel, controls);
    assert(handoff.input_metrics(0).held_count == 1);

    CaptureResetBoundaryTrace trace{false};
    handoff.set_test_observer(&trace, inject_reset_after_lifecycle);
    render(handoff, midi, kernel, controls);
    assert(trace.reset_injected);
    assert(handoff.input_metrics(0).held_count == 1);
    assert(handoff.input_metrics(0).input_loss_count == 0);
    handoff.set_test_observer(nullptr, nullptr);
    render(handoff, midi, kernel, controls);
    assert(handoff.input_metrics(0).held_count == 0);
    assert(handoff.input_metrics(0).input_loss_count == 1);
}

SLATE_TEST(test_capture_reset_before_control_adoption) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_note(midi, 60);
    render(handoff, midi, kernel, controls);
    assert(handoff.input_metrics(0).held_count == 1);

    auto fixture = subtractive_fixture();
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    defaults(*fixture.parameter_layout, SLATE_CONTEXT_SUB_NEUTRAL, values,
             SLATE_ENGINE_PARAMETER_MAX_COUNT);
    assert(controls.stage(0, fixture, values, fixture.parameter_layout->count) ==
           slate::ControlStageStatus::staged);

    CaptureResetGateTrace trace{};
    handoff.set_test_observer(&trace, inject_capture_reset_after_boundary);
    render(handoff, midi, kernel, controls);
    assert(trace.gate_count == 1u);
    assert(trace.controls_adopted);
    assert(handoff.input_metrics(0).held_count == 1);
    assert(handoff.input_metrics(0).input_loss_count == 0);
    assert(controls.pending(0) == nullptr);
    handoff.set_test_observer(nullptr, nullptr);
    render(handoff, midi, kernel, controls);
    assert(handoff.input_metrics(0).held_count == 0);
    assert(handoff.input_metrics(0).input_loss_count == 1);
}

SLATE_TEST(test_recovery_precedence_fallback_and_stale_ack) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    HandoffTrace trace{};
    handoff.set_test_observer(&trace, observe_phase);

    auto fixture = subtractive_fixture();
    slate_parameter_value values[SLATE_ENGINE_PARAMETER_MAX_COUNT]{};
    defaults(*fixture.parameter_layout, SLATE_CONTEXT_SUB_NEUTRAL, values,
             SLATE_ENGINE_PARAMETER_MAX_COUNT);
    assert(controls.stage(0, fixture, values, fixture.parameter_layout->count) ==
           slate::ControlStageStatus::staged);

    usb_note(midi, 60);
    din_note(midi, 62);
    render(handoff, midi, kernel, controls);
    assert(handoff.input_metrics(0).selected_raw_key == 62);
    trace.count = 0;
    slate::BlockHandoffTestAccess::seed_physical_note(handoff, 0, SLATE_MIDI_DIN, 62);

    slate_midi_capture_reset(SLATE_MIDI_DIN);
    slate::service_midi(midi, 0);
    slate::service_midi(midi, 0);
    slate::MidiInputBoundary retired_boundary{};
    uint32_t retired_generation = 0;
    assert(snapshot_recovery(midi, SLATE_MIDI_DIN,
                             retired_boundary, retired_generation));
    const slate::BlockHandoffTestPhase expected[] = {
        slate::BlockHandoffTestPhase::recovery_release,
        slate::BlockHandoffTestPhase::lifecycle_reconciled,
        slate::BlockHandoffTestPhase::controls_adopted,
        slate::BlockHandoffTestPhase::block_prepared,
        slate::BlockHandoffTestPhase::fallback_admission,
        slate::BlockHandoffTestPhase::events_collected
    };
    render(handoff, midi, kernel, controls);
    assert(same_trace(trace, expected,
                      static_cast<uint8_t>(sizeof(expected) / sizeof(expected[0]))));
    assert(handoff.input_metrics(0).has_selection);
    assert(handoff.input_metrics(0).selected_raw_key == 60);
    assert(handoff.input_metrics(0).input_loss_count == 1);
    assert(controls.active(0)->generation == 0 && controls.pending(0) == nullptr);
    slate::MidiInputBoundary settled_boundary{};
    uint32_t pending_generation = 0;
    assert(!snapshot_recovery(midi, SLATE_MIDI_DIN,
                              settled_boundary, pending_generation));

    trace.count = 0;
    slate_midi_capture_reset(SLATE_MIDI_DIN);
    slate::service_midi(midi, 0);
    slate::service_midi(midi, 0);
    slate::MidiInputBoundary newer_boundary{};
    uint32_t newer_generation = 0;
    assert(snapshot_recovery(midi, SLATE_MIDI_DIN,
                             newer_boundary, newer_generation));
    assert(newer_generation != retired_generation);
    assert(!slate::acknowledge_midi_recovery(midi, retired_boundary,
                                             SLATE_MIDI_DIN, retired_generation));
    assert(slate::pending_midi_recovery(midi, newer_boundary,
                                        SLATE_MIDI_DIN, pending_generation));
    assert(pending_generation == newer_generation);
    trace.count = 0;
    render(handoff, midi, kernel, controls);
    assert(!snapshot_recovery(midi, SLATE_MIDI_DIN,
                              settled_boundary, pending_generation));

    trace.count = 0;
    din_note(midi, 65);
    render(handoff, midi, kernel, controls);
    assert(handoff.input_metrics(0).has_selection);
    assert(handoff.input_metrics(0).selected_raw_key == 65);
}

SLATE_TEST(test_fault_after_snapshot_finishes_prefix_and_recovers_next_boundary) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    HandoffTrace trace{};
    handoff.set_test_observer(&trace, observe_phase);

    usb_note(midi, 60);
    render(handoff, midi, kernel, controls);
    assert(handoff.input_metrics(0).held_count == 1);
    trace.count = 0;
    usb_note(midi, 61);
    trace.reset_usb_after_collect = true;
    render(handoff, midi, kernel, controls);
    assert(handoff.input_count() == 1);
    assert(handoff.input_metrics(0).held_count == 2);
    assert(handoff.input_metrics(0).selected_raw_key == 61);
    assert(handoff.input_metrics(0).input_loss_count == 0);
    trace.count = 0;
    render(handoff, midi, kernel, controls);
    assert(handoff.input_count() == 0);
    assert(handoff.input_metrics(0).held_count == 0);
    assert(handoff.input_metrics(0).input_loss_count == 1);
}

SLATE_TEST(test_recovery_without_render) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    HandoffTrace trace{};
    handoff.set_test_observer(&trace, observe_phase);

    usb_note(midi, 60);
    din_note(midi, 62);
    render(handoff, midi, kernel, controls);
    assert(handoff.input_metrics(0).selected_raw_key == 62);
    slate::BlockHandoffTestAccess::seed_physical_note(handoff, 0, SLATE_MIDI_DIN, 62);
    trace.count = 0;

    slate_midi_capture_reset(SLATE_MIDI_DIN);
    slate::service_midi(midi, 0);
    slate::service_midi(midi, 0);
    slate::MidiInputBoundary recovery_boundary{};
    uint32_t retired_generation = 0;
    assert(snapshot_recovery(midi, SLATE_MIDI_DIN,
                             recovery_boundary, retired_generation));

    handoff.service_recovery_without_render(midi, kernel, 0);
    assert(trace.count == 1 && trace.phases[0] == slate::BlockHandoffTestPhase::recovery_release);
    assert(handoff.input_metrics(0).held_count == 1);
    assert(handoff.input_metrics(0).selected_raw_key == 60);
    assert(handoff.input_metrics(0).input_loss_count == 1);
    const uint32_t rejections_before_fallback = handoff.input_metrics(0).rejection_count;
    slate::MidiInputBoundary settled_boundary{};
    uint32_t pending_generation = 0;
    assert(!snapshot_recovery(midi, SLATE_MIDI_DIN,
                              settled_boundary, pending_generation));
    assert(slate::midi_capture_generation_current(midi, SLATE_MIDI_DIN, retired_generation));
    assert(handoff.input_metrics(0).rejection_count == rejections_before_fallback);

    handoff.service_recovery_without_render(midi, kernel, 0);
    assert(trace.count == 1);
    assert(!snapshot_recovery(midi, SLATE_MIDI_DIN,
                              settled_boundary, pending_generation));
    assert(handoff.input_metrics(0).rejection_count == rejections_before_fallback);

    trace.count = 0;
    render(handoff, midi, kernel, controls);
    const slate::BlockHandoffTestPhase expected[] = {
        slate::BlockHandoffTestPhase::lifecycle_reconciled,
        slate::BlockHandoffTestPhase::controls_adopted,
        slate::BlockHandoffTestPhase::block_prepared,
        slate::BlockHandoffTestPhase::fallback_admission,
        slate::BlockHandoffTestPhase::events_collected
    };
    assert(same_trace(trace, expected,
                      static_cast<uint8_t>(sizeof(expected) / sizeof(expected[0]))));
    assert(!snapshot_recovery(midi, SLATE_MIDI_DIN,
                              settled_boundary, pending_generation));
    assert(handoff.input_metrics(0).selected_raw_key == 60);
    assert(handoff.input_metrics(0).rejection_count == rejections_before_fallback + 1);
}

SLATE_TEST(test_ring_close_after_actions) {
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    HandoffTrace trace{};
    trace.close_ring_after_actions = true;
    handoff.set_test_observer(&trace, observe_phase);
    ProducerRenderContext context{&handoff, &midi, &kernel, &controls};
    slate::AudioProducer producer{};
    slate::connect_audio_block(producer, &context, render_from_producer);

    slate_audio_ring_reset(0);
    usb_note(midi, 60);
    assert(!slate::produce_audio_block(producer));
    const slate::BlockHandoffTestPhase expected[] = {
        slate::BlockHandoffTestPhase::lifecycle_reconciled,
        slate::BlockHandoffTestPhase::controls_adopted,
        slate::BlockHandoffTestPhase::block_prepared,
        slate::BlockHandoffTestPhase::events_collected,
        slate::BlockHandoffTestPhase::events_applied
    };
    assert(same_trace(trace, expected,
                      static_cast<uint8_t>(sizeof(expected) / sizeof(expected[0]))));
    assert(slate_audio_ring_occupancy() == 0);
    assert(handoff.input_count() == 1 && handoff.input_metrics(0).held_count == 1);

    trace.count = 0;
    render(handoff, midi, kernel, controls);
    assert(handoff.input_count() == 0);
    assert(handoff.input_metrics(0).held_count == 1);
    slate_audio_ring_reset(0);
}

SLATE_TEST(test_retirement_matches_only_current_owner) {
    slate::BlockHandoff handoff{};
    handoff.initialize();
    const slate::PhysicalVoiceHandle old_handle{1, 1, 0, 0, slate::EngineId::subtractive, 0};
    const slate::PhysicalVoiceHandle current_handle{2, 1, 0, 0, slate::EngineId::subtractive, 0};
    const slate::PhysicalVoiceHandle other_handle{1, 1, 1, 1, slate::EngineId::subtractive, 0};
    slate::BlockHandoffTestAccess::seed_physical_note(handoff, 0, SLATE_MIDI_USB, 60, current_handle);
    slate::BlockHandoffTestAccess::seed_physical_note(handoff, 1, SLATE_MIDI_DIN, 70, other_handle);

    slate::CoreResult result{};
    result.retired_handle = old_handle;
    slate::BlockHandoffTestAccess::apply_retirement(handoff, result);
    assert(slate::BlockHandoffTestAccess::physical_valid(handoff, 0));
    assert(slate::BlockHandoffTestAccess::physical_valid(handoff, 1));
    result.retired_handle = current_handle;
    slate::BlockHandoffTestAccess::apply_retirement(handoff, result);
    assert(!slate::BlockHandoffTestAccess::physical_valid(handoff, 0));
    assert(slate::BlockHandoffTestAccess::physical_valid(handoff, 1));
    assert(slate::BlockHandoffTestAccess::physical_source_port(handoff, 1) == SLATE_MIDI_DIN);
    assert(slate::BlockHandoffTestAccess::physical_source_raw_key(handoff, 1) == 70);
}

SLATE_TEST(test_failed_revoice_note_off_fallback) {
    constexpr uint8_t timbre_id = 0;
    constexpr uint8_t first_key = 60;
    constexpr uint8_t revoice_key = 61;
    constexpr uint64_t first_acceptance_sequence = 100;
    constexpr uint64_t revoice_acceptance_sequence = 101;
    constexpr uint32_t engine_generation = 1;
    constexpr uint64_t slot_incarnation = 1;

    slate::BlockHandoff handoff{};
    handoff.initialize();
    const auto first = slate::BlockHandoffTestAccess::accept_event(
        handoff, direct_note_event(SLATE_MIDI_NOTE_ON, first_key,
                                   first_acceptance_sequence),
        timbre_id);
    assert(first.selection_changed && first.selection.valid &&
           first.selection.port == SLATE_MIDI_USB && first.selection.raw_key == first_key);
    const slate::PhysicalVoiceHandle retired_handle{
        slot_incarnation, engine_generation, 0, timbre_id, slate::EngineId::subtractive, 0};
    slate::BlockHandoffTestAccess::seed_physical_note(
        handoff, timbre_id, SLATE_MIDI_USB, first_key, retired_handle);

    const auto revoice = slate::BlockHandoffTestAccess::accept_event(
        handoff, direct_note_event(SLATE_MIDI_NOTE_ON, revoice_key,
                                   revoice_acceptance_sequence),
        timbre_id);
    assert(revoice.selection_changed && revoice.selection.valid &&
           revoice.selection.port == SLATE_MIDI_USB && revoice.selection.raw_key == revoice_key);

    slate::CoreResult failed_revoice{};
    failed_revoice.retired_handle = retired_handle;
    slate::BlockHandoffTestAccess::apply_retirement(handoff, failed_revoice);
    assert(!slate::BlockHandoffTestAccess::physical_valid(handoff, timbre_id));

    const auto fallback = slate::BlockHandoffTestAccess::accept_event(
        handoff, direct_note_event(SLATE_MIDI_NOTE_OFF, revoice_key,
                                   revoice_acceptance_sequence),
        timbre_id);
    assert(fallback.selection_changed && fallback.selection.valid &&
           fallback.selection.port == SLATE_MIDI_USB &&
           fallback.selection.raw_key == first_key);
    assert(!slate::BlockHandoffTestAccess::physical_valid(handoff, timbre_id));
}

SLATE_TEST(test_same_frame_note_on_coalescing) {
    constexpr uint32_t block_start_us = 100;
    constexpr uint8_t first_key = 60;
    constexpr uint8_t musical_events = 4;
    for (const bool shared_channel : {false, true}) {
        slate_midi_capture_init();
        slate::MidiService midi{};
        slate::initialize_midi(midi);
        slate::SynthesisKernel kernel{};
        kernel.initialize();
        slate::ControlPublication controls{};
        controls.initialize();
        slate::BlockHandoff handoff{};
        handoff.initialize();
        if (shared_channel) assert(handoff.set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));

        for (uint8_t index = 0; index < musical_events; ++index)
            usb_note(midi, static_cast<uint8_t>(first_key + index), block_start_us);
        render(handoff, midi, kernel, controls, block_start_us);
        assert(handoff.input_count() == musical_events);

        const uint8_t receiver_count = shared_channel ? 2 : 1;
        for (uint8_t timbre = 0; timbre < receiver_count; ++timbre) {
            assert(handoff.input_metrics(timbre).held_count == musical_events);
            assert(handoff.input_metrics(timbre).selected_raw_key ==
                   first_key + musical_events - 1);
        }
        assert(slate::midi_service_metrics(midi).ports[SLATE_MIDI_USB].accepted ==
               musical_events);
        assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == receiver_count);
    }
}

SLATE_TEST(test_same_frame_interleaved_receive_channels_coalesce_independently) {
    constexpr uint32_t block_start_us = 100;
    constexpr uint8_t first_key = 60;
    constexpr uint8_t musical_events = 4;
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    for (uint8_t index = 0; index < musical_events; ++index)
        usb_packet(midi, SLATE_MIDI_USB_CHANNEL_FIRST + 1,
                   static_cast<uint8_t>(SLATE_MIDI_NOTE_ON | (index % 2)),
                   static_cast<uint8_t>(first_key + index), 100, block_start_us);
    render(handoff, midi, kernel, controls, block_start_us);
    assert(handoff.input_count() == musical_events);

    for (uint8_t timbre = 0; timbre < slate::direct_midi_timbre_count; ++timbre) {
        assert(handoff.input_metrics(timbre).held_count == musical_events / 2);
        assert(handoff.input_metrics(timbre).selected_raw_key ==
               first_key + musical_events - 2 + timbre);
    }
    assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == 2);
}

SLATE_TEST(test_direct_admission_uses_current_pitch_shape) {
    constexpr uint32_t first_block_us = 100;
    constexpr uint32_t release_block_us = 900;
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    const auto discrete = [](int32_t value) {
        slate_parameter_value result{};
        result.discrete = value;
        return result;
    };
    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_PITCH_TRANSPOSE_SEMITONE, discrete(-1)));
    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_PITCH_SCALE, discrete(SLATE_PARAMETER_PITCH_SCALE_MAJOR)));
    slate_parameter_value value{};
    assert(handoff.read_performance_setting(0, SLATE_PARAMETER_PITCH_TRANSPOSE_SEMITONE, value) &&
           value.discrete == -1);
    assert(!handoff.set_linear_setting(0, SLATE_PARAMETER_PITCH_SCALE_ROOT, discrete(12)));
    usb_note(midi, 70, first_block_us);
    usb_note(midi, 82, first_block_us);
    render(handoff, midi, kernel, controls, first_block_us);
    assert(handoff.input_metrics(0).selected_raw_key == 82);
    assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == 1);
    const auto high_pitch = slate::BlockHandoffTestAccess::last_admission_pitch(handoff);
    assert(high_pitch.key == 81 && high_pitch.reference_hz == 880.0f);

    // A shape edit leaves admitted pitch alone and applies to the next admission, here the fallback.
    assert(handoff.set_linear_setting(0, SLATE_PARAMETER_PITCH_TRANSPOSE_SEMITONE, discrete(2)));
    usb_note_off(midi, 82, release_block_us);
    render(handoff, midi, kernel, controls, release_block_us);
    assert(handoff.input_metrics(0).held_count == 1);
    assert(handoff.input_metrics(0).selected_raw_key == 70);
    assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == 2);
    const auto fallback_pitch = slate::BlockHandoffTestAccess::last_admission_pitch(handoff);
    assert(fallback_pitch.key == 72 && fallback_pitch.reserved[0] == 0 && fallback_pitch.reserved[1] == 0 &&
           fallback_pitch.reserved[2] == 0);
}

SLATE_TEST(test_repeated_note_on_reaches_kernel_admission) {
    constexpr uint32_t first_block_start_us = 100;
    constexpr uint32_t second_block_start_us = 800;
    constexpr uint8_t key = 60;

    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_note(midi, key, first_block_start_us);
    render(handoff, midi, kernel, controls, first_block_start_us);
    assert(handoff.input_metrics(0).held_count == 1);
    assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == 1);

    usb_note(midi, key, second_block_start_us);
    render(handoff, midi, kernel, controls, second_block_start_us);
    assert(handoff.input_metrics(0).held_count == 1);
    assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == 2);
}

SLATE_TEST(test_same_frame_note_on_off_order) {
    constexpr uint32_t block_start_us = 100;
    for (const bool shared_channel : {false, true}) {
        for (const bool zero_velocity : {false, true}) {
            slate_midi_capture_init();
            slate::MidiService midi{};
            slate::initialize_midi(midi);
            slate::SynthesisKernel kernel{};
            kernel.initialize();
            slate::ControlPublication controls{};
            controls.initialize();
            slate::BlockHandoff handoff{};
            handoff.initialize();
            if (shared_channel) assert(handoff.set_receive_channel(1, SLATE_MIDI_CHANNEL_1_INDEX));

            usb_note(midi, 60, block_start_us);
            usb_note(midi, 61, block_start_us);
            if (zero_velocity) usb_zero_velocity_off(midi, 61, block_start_us);
            else usb_note_off(midi, 61, block_start_us);
            usb_note(midi, 62, block_start_us);
            render(handoff, midi, kernel, controls, block_start_us);
            assert(handoff.input_count() == 4);

            const uint8_t receiver_count = shared_channel ? 2 : 1;
            for (uint8_t timbre = 0; timbre < receiver_count; ++timbre) {
                assert(handoff.input_metrics(timbre).held_count == 2);
                assert(handoff.input_metrics(timbre).selected_raw_key == 62);
            }
            assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) ==
                   3 * receiver_count);
        }
    }
}

SLATE_TEST(test_distinct_frame_offsets_remain_ordered) {
    constexpr uint32_t block_start_us = 100;
    constexpr uint32_t later_capture_us = 500;

    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_note(midi, 60, block_start_us);
    usb_note(midi, 61, later_capture_us);
    render(handoff, midi, kernel, controls, block_start_us);
    assert(handoff.input_count() == 2);
    assert(handoff.input_metrics(0).selected_raw_key == 61);
    assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == 2);
    assert(slate::BlockHandoffTestAccess::last_admission_frame_offset(handoff) > 0);
    assert(slate::BlockHandoffTestAccess::rendered_frames_before_last_admission(handoff) ==
           slate::BlockHandoffTestAccess::last_admission_frame_offset(handoff));
}

SLATE_TEST(test_midi_event_render_span_positions) {
    constexpr uint32_t block_start_us = 100;
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    const uint16_t first_offsets[] = {0, 1};
    RenderSpanTrace trace{&handoff, 0, 0, first_offsets, 2};
    handoff.set_test_observer(&trace, observe_render_span);
    const uint16_t first_block_offsets[] = {0, 1};
    for (uint8_t index = 0; index < sizeof(first_block_offsets) / sizeof(first_block_offsets[0]); ++index) {
        const uint32_t elapsed_us = (first_block_offsets[index] * SLATE_AUDIO_FRAME_CYCLES +
            slate::core_cycles_per_microsecond - 1) / slate::core_cycles_per_microsecond;
        usb_note(midi, static_cast<uint8_t>(60 + index), block_start_us + elapsed_us);
    }
    render(handoff, midi, kernel, controls, block_start_us);
    assert(handoff.input_count() == 2);
    assert(trace.count == sizeof(first_block_offsets) / sizeof(first_block_offsets[0]) &&
           trace.next_offset == SLATE_AUDIO_BLOCK_FRAMES);
    const uint32_t next_block_start_us = block_start_us + slate::audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
    const uint16_t second_block_offsets[] = {13, 31};
    const uint16_t second_expected_offsets[] = {0, 13, 31};
    trace.next_offset = 0;
    trace.count = 0;
    trace.expected_offsets = second_expected_offsets;
    trace.expected_count = 3;
    for (uint8_t index = 0; index < sizeof(second_block_offsets) / sizeof(second_block_offsets[0]); ++index) {
        const uint32_t elapsed_us = (second_block_offsets[index] * SLATE_AUDIO_FRAME_CYCLES +
            slate::core_cycles_per_microsecond - 1) / slate::core_cycles_per_microsecond;
        usb_note(midi, static_cast<uint8_t>(62 + index), next_block_start_us + elapsed_us);
    }
    render(handoff, midi, kernel, controls, next_block_start_us);
    assert(handoff.input_count() == 2);
    assert(trace.count == 3 && trace.next_offset == SLATE_AUDIO_BLOCK_FRAMES);
    assert(slate::BlockHandoffTestAccess::last_admission_frame_offset(handoff) == 31 &&
           slate::BlockHandoffTestAccess::rendered_frames_before_last_admission(handoff) == 31);
}

SLATE_TEST(test_frame_time_boundaries_match_reference_across_timestamp_wrap) {
    constexpr uint16_t frames = SLATE_AUDIO_BLOCK_FRAMES;
    constexpr uint32_t cycles_per_microsecond =
        SLATE_CORE_CLOCK_HZ / SLATE_MICROSECONDS_PER_SECOND;
    constexpr uint32_t block_cycles = SLATE_AUDIO_BLOCK_FRAMES * SLATE_AUDIO_FRAME_CYCLES;
    constexpr uint32_t block_duration_us =
        (block_cycles + cycles_per_microsecond - 1u) / cycles_per_microsecond;
    constexpr uint32_t offsets_per_frame_boundary = 3;
    constexpr uint32_t frame_boundary_count = SLATE_AUDIO_BLOCK_FRAMES - 1u;
    constexpr uint32_t timestamp_count = 2u + offsets_per_frame_boundary * frame_boundary_count;
    constexpr uint32_t events_per_batch = slate::maximum_block_due_event_records;
    constexpr uint8_t first_test_key = 48;
    const uint32_t block_start_us = UINT32_MAX - block_duration_us / 2u;
    int32_t elapsed_times[timestamp_count]{};
    uint32_t timestamp_index = 0;
    elapsed_times[timestamp_index++] = -1;
    elapsed_times[timestamp_index++] = 0;
    for (uint32_t boundary = 1; boundary < SLATE_AUDIO_BLOCK_FRAMES; ++boundary) {
        const uint32_t boundary_cycles = boundary * SLATE_AUDIO_FRAME_CYCLES;
        const int32_t first_frame_us = static_cast<int32_t>(
            (boundary_cycles + cycles_per_microsecond - 1u) / cycles_per_microsecond);
        elapsed_times[timestamp_index++] = first_frame_us - 1;
        elapsed_times[timestamp_index++] = first_frame_us;
        elapsed_times[timestamp_index++] = first_frame_us + 1;
    }
    assert(timestamp_index == timestamp_count);
    assert(block_start_us + block_duration_us < block_start_us);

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

    for (uint32_t batch_start = 0; batch_start < timestamp_count; batch_start += events_per_batch) {
        handoff.initialize();
        const uint32_t batch_end = batch_start + events_per_batch < timestamp_count
            ? batch_start + events_per_batch : timestamp_count;
        uint8_t key = first_test_key;
        for (uint32_t index = batch_start; index < batch_end; ++index) {
            const uint32_t capture_us = block_start_us + static_cast<uint32_t>(elapsed_times[index]);
            usb_note(midi, key++, capture_us);
        }
        handoff.render(midi, kernel, controls, output, frames, block_start_us);

        assert(handoff.input_count() == batch_end - batch_start);
        for (uint32_t index = batch_start; index < batch_end; ++index) {
            uint16_t expected_offset = 0;
            const uint32_t capture_us = block_start_us + static_cast<uint32_t>(elapsed_times[index]);
            assert(reference_event_frame_offset(capture_us, block_start_us, frames, expected_offset));
            const uint8_t event_index = static_cast<uint8_t>(index - batch_start);
            assert(slate::BlockHandoffTestAccess::frame_offset(handoff, event_index) == expected_offset);
        }
    }

    handoff.initialize();
    usb_note(midi, first_test_key,
             block_start_us + static_cast<uint32_t>(block_duration_us));
    handoff.render(midi, kernel, controls, output, frames, block_start_us);
    assert(handoff.input_count() == 0);
    handoff.initialize();
    handoff.render(midi, kernel, controls, output, frames,
                   block_start_us + static_cast<uint32_t>(block_duration_us));
    assert(handoff.input_count() == 1);
    assert(slate::BlockHandoffTestAccess::frame_offset(handoff, 0) == 0);
}

SLATE_TEST(test_cross_port_offsets_execute_chronologically) {
    constexpr uint32_t block_start_us = 100;
    constexpr uint32_t first_capture_us = 500;
    constexpr uint16_t block_start_frame_offset = 0;
    constexpr uint16_t later_capture_frame_offset = 16;

    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_note(midi, 60, first_capture_us);
    din_note(midi, 61, block_start_us);
    render(handoff, midi, kernel, controls, block_start_us);

    assert(handoff.input_count() == 2);
    assert(handoff.input_metrics(0).held_count == 2);
    assert(handoff.input_metrics(0).selected_raw_key == 60);
    assert(slate::BlockHandoffTestAccess::frame_offset(handoff, 0) ==
           block_start_frame_offset);
    assert(slate::BlockHandoffTestAccess::frame_offset(handoff, 1) ==
           later_capture_frame_offset);
    assert(slate::BlockHandoffTestAccess::event_port(handoff, 0) == SLATE_MIDI_DIN);
    assert(slate::BlockHandoffTestAccess::event_port(handoff, 1) == SLATE_MIDI_USB);
    assert(slate::BlockHandoffTestAccess::event_acceptance_sequence(handoff, 0) >
           slate::BlockHandoffTestAccess::event_acceptance_sequence(handoff, 1));
    assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == 2);
    assert(slate::BlockHandoffTestAccess::last_admission_frame_offset(handoff) ==
           later_capture_frame_offset);
    assert(slate::BlockHandoffTestAccess::rendered_frames_before_last_admission(handoff) ==
           later_capture_frame_offset);
}

SLATE_TEST(test_transport_uses_selected_complete_midi_and_scoped_recovery) {
    using namespace slate;
    constexpr uint32_t start_us = 10'000;
    constexpr uint32_t pulse_us = 20'833;
    constexpr uint32_t block_us = audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
    constexpr uint16_t song_position = 473;
    const uint64_t song_tick = uint64_t{song_position} * grid_ticks_per_song_position;

    slate_midi_capture_init();
    MidiService midi{};
    initialize_midi(midi);
    SynthesisKernel kernel{};
    kernel.initialize();
    ControlPublication controls{};
    controls.initialize();
    BlockHandoff handoff{};
    handoff.initialize();

    const auto din_byte = [&](uint8_t byte, uint32_t capture_us) {
        slate_midi_capture_din(byte, capture_us);
        for (uint32_t pass = 0; pass < SLATE_MIDI_PORT_COUNT; ++pass)
            service_midi(midi, capture_us);
    };
    uint32_t block_start_us = start_us;
    const auto render_block = [&] {
        render(handoff, midi, kernel, controls, block_start_us);
        block_start_us = start_us + static_cast<uint32_t>(handoff.next_sample() * SLATE_AUDIO_FRAME_CYCLES /
                                                           core_cycles_per_microsecond);
    };

    din_byte(SLATE_MIDI_START, start_us - 1);
    slate_parameter_value source{};
    source.discrete = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_DIN;
    assert(handoff.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, source, start_us));
    usb_packet(midi, SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_START, 0, 0, block_start_us);
    usb_note(midi, 60, block_start_us);
    render_block();
    assert(!handoff.transport().running() && handoff.input_metrics(0).held_count == 1);

    const auto before_start = handoff.next_sample();
    din_byte(SLATE_MIDI_START, block_start_us);
    render_block();
    TransportDue due{};
    assert(handoff.transport().running());
    assert(handoff.transport().due(0, before_start, handoff.next_sample(), due));
    assert(due.sample == before_start);

    din_byte(SLATE_MIDI_SONG_POSITION, block_start_us);
    din_byte(song_position & SLATE_MIDI_DATA_MASK, block_start_us);
    render_block();
    assert(handoff.transport().position(handoff.next_sample()).tick == 0);
    din_byte(song_position >> SLATE_MIDI_DATA_BITS, block_start_us);
    render_block();
    assert(handoff.transport().position(handoff.next_sample()).tick == song_tick);
    assert(!handoff.transport().due(song_tick, handoff.next_sample(), handoff.next_sample() + 1, due));

    const auto first_clock_us = block_start_us;
    din_byte(SLATE_MIDI_CLOCK, first_clock_us);
    usb_packet(midi, SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_STOP, 0, 0, first_clock_us);
    render_block();
    while (block_start_us < first_clock_us + pulse_us) render_block();
    din_byte(SLATE_MIDI_CLOCK, first_clock_us + pulse_us);
    const auto first_eligible_sample = handoff.next_sample();
    render_block();
    assert(handoff.transport().position(handoff.next_sample()).tick == song_tick + grid_ticks_per_midi_clock);
    assert(handoff.transport().due(song_tick + grid_ticks_per_midi_clock,
                                   first_eligible_sample, handoff.next_sample(), due));
    const auto original_clock_generation = due.generation;

    slate_midi_capture_reset(SLATE_MIDI_USB);
    render_block();
    assert(handoff.transport().generation() == original_clock_generation);
    slate_midi_capture_reset(SLATE_MIDI_DIN);
    render_block();
    assert(handoff.transport().generation() != original_clock_generation && handoff.transport().running());
    const auto frozen = handoff.transport().position(handoff.next_sample());
    handoff.service_recovery_without_render(midi, kernel, block_start_us + block_us);
    assert(handoff.transport().position(handoff.next_sample() + SLATE_AUDIO_BLOCK_FRAMES).tick == frozen.tick);

    source.discrete = SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE_USB;
    assert(handoff.set_transport_setting(SLATE_PARAMETER_TRANSPORT_CLOCK_SOURCE, source, block_start_us));
    usb_packet(midi, SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_STOP, 0, 0, block_start_us);
    render_block();
    assert(!handoff.transport().running());
    usb_packet(midi, SLATE_MIDI_USB_SINGLE_BYTE, SLATE_MIDI_CONTINUE, 0, 0, block_start_us);
    render_block();
    assert(handoff.transport().running() && handoff.transport().position(handoff.next_sample()).tick == frozen.tick);
    handoff.panic(midi, kernel);
    assert(!handoff.transport().running());
}

SLATE_TEST(test_future_queue_head_does_not_delay_earlier_port_event) {
    constexpr uint32_t block_start_us = UINT32_MAX - 100u;
    constexpr uint32_t block_duration_us = static_cast<uint32_t>(
        static_cast<uint64_t>(SLATE_AUDIO_BLOCK_FRAMES) * SLATE_AUDIO_FRAME_CYCLES *
        SLATE_MICROSECONDS_PER_SECOND / SLATE_CORE_CLOCK_HZ);
    constexpr uint32_t next_block_start_us = block_start_us + block_duration_us;
    constexpr uint32_t future_event_elapsed_us = block_duration_us + 1u;
    constexpr uint32_t future_usb_capture_us = block_start_us + future_event_elapsed_us;
    constexpr uint8_t din_key = 61;
    constexpr uint8_t usb_key = 60;
    static_assert(future_event_elapsed_us > block_duration_us,
                  "USB event must be beyond the first block");

    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_note(midi, usb_key, future_usb_capture_us);
    din_note(midi, din_key, block_start_us);
    render(handoff, midi, kernel, controls, block_start_us);

    assert(handoff.input_count() == 1);
    assert(handoff.input_metrics(0).held_count == 1);
    assert(handoff.input_metrics(0).selected_raw_key == din_key);
    assert(slate::BlockHandoffTestAccess::event_port(handoff, 0) == SLATE_MIDI_DIN);
    assert(slate::BlockHandoffTestAccess::frame_offset(handoff, 0) == 0);

    render(handoff, midi, kernel, controls, next_block_start_us);
    assert(handoff.input_count() == 1);
    assert(handoff.input_metrics(0).held_count == 2);
    assert(handoff.input_metrics(0).selected_raw_key == usb_key);
    assert(slate::BlockHandoffTestAccess::event_port(handoff, 0) == SLATE_MIDI_USB);
}

SLATE_TEST(test_future_protected_event_does_not_hide_later_port_events) {
    constexpr uint32_t block_start_us = UINT32_MAX - 1000u;
    constexpr uint32_t block_duration_us = static_cast<uint32_t>(
        static_cast<uint64_t>(SLATE_AUDIO_BLOCK_FRAMES) * SLATE_AUDIO_FRAME_CYCLES *
        SLATE_MICROSECONDS_PER_SECOND / SLATE_CORE_CLOCK_HZ);
    constexpr uint32_t future_capture_elapsed_us = block_duration_us * 3u + 1u;
    constexpr uint32_t future_usb_capture_us = block_start_us + future_capture_elapsed_us;
    constexpr uint32_t second_block_start_us = block_start_us + block_duration_us;
    constexpr uint32_t future_block_start_us = block_start_us + block_duration_us * 3u;
    constexpr uint8_t usb_key = 60;
    constexpr uint8_t first_din_key = 61;
    constexpr uint8_t second_din_key = 62;
    constexpr uint8_t expected_first_event_count = 1;

    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_note_off(midi, usb_key, future_usb_capture_us);
    din_note_off(midi, first_din_key, block_start_us);
    render(handoff, midi, kernel, controls, block_start_us);
    assert(handoff.input_count() == expected_first_event_count);
    assert(slate::BlockHandoffTestAccess::event_port(handoff, 0) == SLATE_MIDI_DIN);

    din_note_off(midi, second_din_key, second_block_start_us);
    render(handoff, midi, kernel, controls, second_block_start_us);
    assert(handoff.input_count() == expected_first_event_count);
    assert(slate::BlockHandoffTestAccess::event_port(handoff, 0) == SLATE_MIDI_DIN);

    render(handoff, midi, kernel, controls, future_block_start_us);
    assert(handoff.input_count() == expected_first_event_count);
    assert(slate::BlockHandoffTestAccess::event_port(handoff, 0) == SLATE_MIDI_USB);
}

SLATE_TEST(test_shared_receive_channel_keeps_timbre_order) {
    constexpr uint32_t block_start_us = 100;
    constexpr uint8_t receive_channel = 0;
    constexpr uint8_t timbre_a = 0;
    constexpr uint8_t timbre_b = 1;

    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    assert(handoff.set_receive_channel(timbre_a, receive_channel));
    assert(handoff.set_receive_channel(timbre_b, receive_channel));

    usb_note(midi, 60, block_start_us);
    usb_note(midi, 61, block_start_us);
    render(handoff, midi, kernel, controls, block_start_us);
    assert(handoff.input_metrics(timbre_a).held_count == 2);
    assert(handoff.input_metrics(timbre_b).held_count == 2);
    assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == 2);
}

SLATE_TEST(test_receive_channel_change_releases_affected_timbre) {
    constexpr uint8_t timbre_a = 0;
    constexpr uint8_t timbre_b = 1;
    constexpr uint8_t replacement_channel = 2;
    constexpr uint8_t timbre_a_key = 60;
    constexpr uint8_t timbre_b_key = 70;
    constexpr uint64_t expected_slot_incarnation = 1;

    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    auto usb_pedal = direct_note_event(SLATE_MIDI_CONTROL,
                                       SLATE_MIDI_CC_SUSTAIN, 1);
    auto din_pedal = usb_pedal;
    din_pedal.port = SLATE_MIDI_DIN;
    din_pedal.acceptance_sequence = 2;
    (void)slate::BlockHandoffTestAccess::accept_event(handoff, usb_pedal, timbre_a);
    (void)slate::BlockHandoffTestAccess::accept_event(handoff, din_pedal, timbre_a);
    (void)slate::BlockHandoffTestAccess::accept_event(
        handoff, direct_note_event(SLATE_MIDI_NOTE_ON, timbre_a_key, 3), timbre_a);
    auto timbre_b_note = direct_note_event(SLATE_MIDI_NOTE_ON, timbre_b_key, 4);
    timbre_b_note.channel = SLATE_MIDI_CHANNEL_1_INDEX + 1;
    (void)slate::BlockHandoffTestAccess::accept_event(handoff, timbre_b_note, timbre_b);
    assert(handoff.input_metrics(timbre_a).held_count == 1);
    assert(handoff.input_metrics(timbre_b).held_count == 1);

    slate::BlockHandoffTestAccess::seed_physical_note(
        handoff, timbre_a, SLATE_MIDI_USB, timbre_a_key);
    assert(handoff.set_receive_channel(timbre_a, replacement_channel));
    render(handoff, midi, kernel, controls);
    assert(!slate::BlockHandoffTestAccess::physical_valid(handoff, timbre_a));
    assert(slate::BlockHandoffTestAccess::last_release_handle(handoff).slot_incarnation ==
           expected_slot_incarnation);
    assert(handoff.input_metrics(timbre_a).held_count == 0);
    assert(handoff.input_metrics(timbre_b).held_count == 1);

    auto replacement_note = direct_note_event(SLATE_MIDI_NOTE_ON, timbre_a_key, 5);
    replacement_note.channel = replacement_channel;
    auto transition = slate::BlockHandoffTestAccess::accept_event(
        handoff, replacement_note, timbre_a);
    assert(transition.selection.valid);
    replacement_note.kind = SLATE_MIDI_NOTE_OFF;
    replacement_note.acceptance_sequence = 6;
    transition = slate::BlockHandoffTestAccess::accept_event(
        handoff, replacement_note, timbre_a);
    assert(transition.selection_changed && !transition.selection.valid);
}

SLATE_TEST(test_pitch_bend_adopts_at_block_boundary_and_orders_equal_time_ports) {
    constexpr uint32_t capture_us = 100;
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_pitch_bend(midi, slate::midi_pitch_bend_maximum, capture_us);
    render(handoff, midi, kernel, controls, capture_us);
    assert(handoff.pitch_bend(0).normalized == 0.0f);
    render(handoff, midi, kernel, controls, capture_us);
    assert(handoff.pitch_bend(0).normalized == 1.0f &&
           handoff.pitch_bend(0).port == SLATE_MIDI_USB);

    usb_pitch_bend(midi, slate::midi_pitch_bend_minimum, capture_us);
    din_pitch_bend(midi, slate::midi_pitch_bend_center, capture_us);
    render(handoff, midi, kernel, controls, capture_us);
    assert(handoff.pitch_bend(0).normalized == 1.0f);
    render(handoff, midi, kernel, controls, capture_us);
    assert(handoff.pitch_bend(0).normalized == 0.0f &&
           handoff.pitch_bend(0).port == SLATE_MIDI_DIN &&
           handoff.pitch_bend(0).sourced);
}

SLATE_TEST(test_pitch_bend_offsets_and_source_cleanup) {
    for (const uint16_t offset : {0, 1, 31}) for (const auto port : {SLATE_MIDI_DIN, SLATE_MIDI_USB}) {
        slate_midi_capture_init();
        slate::MidiService midi{};
        slate::initialize_midi(midi);
        slate::SynthesisKernel kernel{};
        kernel.initialize();
        slate::ControlPublication controls{};
        controls.initialize();
        slate::BlockHandoff handoff{};
        handoff.initialize();
        assert(handoff.set_receive_channel(1, 0));
        const uint32_t start = 1000;
        const uint32_t capture = start + (offset * SLATE_AUDIO_FRAME_CYCLES + 167u) / 168u;
        if (port == SLATE_MIDI_USB) usb_pitch_bend(midi, 16383, capture);
        else din_pitch_bend(midi, 16383, capture);
        render(handoff, midi, kernel, controls, start);
        assert(handoff.input_count() == 1 && slate::BlockHandoffTestAccess::frame_offset(handoff, 0) == offset);
        assert(handoff.pitch_bend(0).normalized == 0 && handoff.pitch_bend(1).normalized == 0);
        render(handoff, midi, kernel, controls, start+1000);
        assert(handoff.pitch_bend(0).normalized == 1 && handoff.pitch_bend(1).normalized == 1);
        assert(handoff.pitch_bend(0).port == port);
        // Full port disable uses the same production recovery boundary.
        assert(slate_midi_capture_test_seed_epoch(port, UINT32_MAX, 1));
        render(handoff, midi, kernel, controls, start+2000);
        assert(handoff.pitch_bend(0).normalized == 0 && !handoff.pitch_bend(0).sourced);
        assert(handoff.pitch_bend(1).normalized == 0 && !handoff.pitch_bend(1).sourced);
    }
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();
    din_pitch_bend(midi, 0, 1000);
    usb_pitch_bend(midi, 16383, 1001);
    render(handoff, midi, kernel, controls, 1000);
    render(handoff, midi, kernel, controls, 2000);
    assert(handoff.pitch_bend(0).normalized == 1 && handoff.pitch_bend(1).normalized == 0);
    HandoffTrace trace{};
    trace.reset_usb_after_collect = true;
    handoff.set_test_observer(&trace, observe_phase);
    render(handoff, midi, kernel, controls, 3000);
    assert(handoff.pitch_bend(0).normalized == 1);
    handoff.set_test_observer(nullptr, nullptr);
    render(handoff, midi, kernel, controls, 4000);
    assert(handoff.pitch_bend(0).normalized == 0 && !handoff.pitch_bend(0).sourced);
    assert(handoff.pitch_bend(1).normalized == 0);
    assert(handoff.set_receive_channel(0, 2));
    din_pitch_bend(midi, 0, 5000);
    render(handoff, midi, kernel, controls, 5000);
    render(handoff, midi, kernel, controls, 6000);
    assert(handoff.pitch_bend(0).normalized == 0 && !handoff.pitch_bend(0).sourced);
}

SLATE_TEST(test_stopped_input_expiry_recovers_only_affected_source) {
    constexpr uint32_t first_capture_us = 1000;
    constexpr uint32_t pending_capture_us = first_capture_us + 10;
    constexpr uint32_t expiry_us = pending_capture_us + 100000;
    constexpr uint32_t resumed_us = first_capture_us + UINT32_C(2160000000);
    for (uint8_t partial = 0; partial < 2; ++partial) {
        slate_midi_capture_init();
        slate::MidiService midi{};
        slate::initialize_midi(midi);
        slate::SynthesisKernel kernel{};
        kernel.initialize();
        slate::ControlPublication controls{};
        controls.initialize();
        slate::BlockHandoff handoff{};
        handoff.initialize();
        usb_note(midi, 60, first_capture_us);
        din_note(midi, 62, first_capture_us);
        render(handoff, midi, kernel, controls, first_capture_us);
        assert(handoff.input_metrics(0).held_count == 2);
        slate::BlockHandoffTestAccess::seed_physical_note(handoff, 0, SLATE_MIDI_DIN, 62);

        if (partial != 0) {
            const uint8_t partial_message[] = {SLATE_MIDI_NOTE_OFF, 62};
            for (uint8_t byte : partial_message) {
                slate_midi_capture_din(byte, pending_capture_us);
                for (uint32_t pass = 0; pass < usb_service_passes; ++pass)
                    slate::service_midi(midi, pending_capture_us);
            }
        } else {
            din_note(midi, 63, pending_capture_us);
        }
        for (uint32_t pass = 0; pass < usb_service_passes; ++pass)
            slate::service_midi(midi, expiry_us);
        const uint32_t admissions = slate::BlockHandoffTestAccess::note_admission_count(handoff);
        handoff.service_recovery_without_render(midi, kernel, expiry_us);
        assert(handoff.input_metrics(0).held_count == 1 &&
               handoff.input_metrics(0).selected_raw_key == 60 &&
               handoff.input_metrics(0).input_loss_count == 1);
        assert(!slate::BlockHandoffTestAccess::physical_valid(handoff, 0));
        assert(slate::BlockHandoffTestAccess::note_admission_count(handoff) == admissions);

        for (uint32_t observed_us : {first_capture_us + UINT32_C(1800000000), resumed_us}) {
            for (uint32_t pass = 0; pass < usb_service_passes; ++pass)
                slate::service_midi(midi, observed_us);
            handoff.service_recovery_without_render(midi, kernel, observed_us);
        }
        render(handoff, midi, kernel, controls, resumed_us);
        assert(handoff.input_count() == 0 && handoff.input_metrics(0).held_count == 1);
        din_note(midi, 64, resumed_us + 1);
        render(handoff, midi, kernel, controls, resumed_us + 1);
        assert(handoff.input_count() == 1 && handoff.input_metrics(0).held_count == 2 &&
               handoff.input_metrics(0).selected_raw_key == 64);
    }
}

SLATE_TEST(test_pitch_bend_capture_time_wins_within_one_frame) {
    constexpr uint32_t block_start_us = 99;
    const uint32_t next_block_us = block_start_us +
        slate::audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_pitch_bend(midi, slate::midi_pitch_bend_maximum, block_start_us + 2);
    usb_pitch_bend(midi, slate::midi_pitch_bend_minimum, block_start_us + 1);
    render(handoff, midi, kernel, controls, block_start_us);
    assert(handoff.input_count() == 2);
    assert(slate::BlockHandoffTestAccess::frame_offset(handoff, 0) ==
           slate::BlockHandoffTestAccess::frame_offset(handoff, 1));
    assert(slate::BlockHandoffTestAccess::event_capture_us(handoff, 0) == 101);
    assert(slate::BlockHandoffTestAccess::event_capture_us(handoff, 1) == 100);
    assert(slate::BlockHandoffTestAccess::event_acceptance_sequence(handoff, 0) == 1);
    assert(slate::BlockHandoffTestAccess::event_acceptance_sequence(handoff, 1) == 2);
    render(handoff, midi, kernel, controls, next_block_us);
    assert(handoff.pitch_bend(0).normalized == 1.0f &&
           handoff.pitch_bend(0).port == SLATE_MIDI_USB);
}

SLATE_TEST(test_pitch_bend_late_cross_block_event_cannot_replace_newer_capture) {
    constexpr uint32_t first_block_us = 99;
    const uint32_t second_block_us = first_block_us +
        slate::audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
    const uint32_t third_block_us = second_block_us +
        slate::audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
    const uint32_t fourth_block_us = third_block_us +
        slate::audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_pitch_bend(midi, slate::midi_pitch_bend_maximum, first_block_us + 2);
    render(handoff, midi, kernel, controls, first_block_us);
    assert(handoff.input_count() == 1);
    assert(slate::BlockHandoffTestAccess::event_capture_us(handoff, 0) == 101);
    const uint64_t newer_acceptance_sequence =
        slate::BlockHandoffTestAccess::event_acceptance_sequence(handoff, 0);
    assert(newer_acceptance_sequence == 1);

    render(handoff, midi, kernel, controls, second_block_us);
    assert(handoff.pitch_bend(0).normalized == 1.0f &&
           handoff.pitch_bend(0).port == SLATE_MIDI_USB);

    din_pitch_bend(midi, slate::midi_pitch_bend_minimum, first_block_us + 1);
    render(handoff, midi, kernel, controls, third_block_us);
    assert(handoff.input_count() == 1);
    assert(slate::BlockHandoffTestAccess::event_capture_us(handoff, 0) == 100);
    assert(slate::BlockHandoffTestAccess::event_acceptance_sequence(handoff, 0) == 2 &&
           slate::BlockHandoffTestAccess::event_acceptance_sequence(handoff, 0) >
               newer_acceptance_sequence);
    render(handoff, midi, kernel, controls, fourth_block_us);
    assert(handoff.pitch_bend(0).normalized == 1.0f &&
           handoff.pitch_bend(0).port == SLATE_MIDI_USB);
}

SLATE_TEST(test_pitch_bend_accepts_fresh_capture_after_recovery_and_long_idle) {
    constexpr uint32_t first_capture_us = 1000;
    constexpr uint32_t recovery_us = first_capture_us + 1000;
    constexpr uint32_t intermediate_observation_us = first_capture_us + UINT32_C(1800000000);
    constexpr uint32_t fresh_capture_us = first_capture_us + UINT32_C(2160000000);
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::ControlPublication controls{};
    controls.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    usb_pitch_bend(midi, slate::midi_pitch_bend_maximum, first_capture_us);
    render(handoff, midi, kernel, controls, first_capture_us);
    render(handoff, midi, kernel, controls,
           first_capture_us + slate::audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES));
    assert(handoff.pitch_bend(0).normalized == 1.0f);

    slate_midi_capture_reset(SLATE_MIDI_USB);
    for (uint32_t pass = 0; pass < usb_service_passes; ++pass)
        slate::service_midi(midi, recovery_us);
    handoff.service_recovery_without_render(midi, kernel, recovery_us);
    slate::MidiInputBoundary boundary{};
    uint32_t generation = 0;
    assert(!snapshot_recovery(midi, SLATE_MIDI_USB, boundary, generation));

    slate::service_midi(midi, intermediate_observation_us);
    handoff.service_recovery_without_render(midi, kernel, intermediate_observation_us);
    render(handoff, midi, kernel, controls, intermediate_observation_us);
    usb_pitch_bend(midi, slate::midi_pitch_bend_minimum, fresh_capture_us);
    render(handoff, midi, kernel, controls, fresh_capture_us);
    render(handoff, midi, kernel, controls,
           fresh_capture_us + slate::audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES));
    assert(handoff.pitch_bend(0).normalized == -1.0f &&
           handoff.pitch_bend(0).port == SLATE_MIDI_USB);
}

SLATE_TEST(test_capture_time_extension_observes_stopped_service_and_wraps) {
    constexpr uint32_t initial_us = 1234;
    constexpr uint32_t observation_step_us = UINT32_C(0x40000000);
    constexpr uint64_t initial_epoch_us = UINT64_C(1) << 32;
    slate_midi_capture_init();
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    slate::SynthesisKernel kernel{};
    kernel.initialize();
    slate::BlockHandoff handoff{};
    handoff.initialize();

    handoff.service_recovery_without_render(midi, kernel, initial_us);
    uint64_t expected_us = initial_epoch_us + initial_us;
    assert(slate::BlockHandoffTestAccess::capture_time_us(handoff) == expected_us);
    assert(slate::BlockHandoffTestAccess::extend_capture_time(handoff, initial_us - 1) ==
           expected_us - 1);
    assert(slate::BlockHandoffTestAccess::extend_capture_time(handoff, initial_us + 1) ==
           expected_us + 1);

    uint32_t observed_us = initial_us;
    for (uint8_t observation = 0; observation < 5; ++observation) {
        observed_us += observation_step_us;
        expected_us += observation_step_us;
        handoff.service_recovery_without_render(midi, kernel, observed_us);
        assert(slate::BlockHandoffTestAccess::capture_time_us(handoff) == expected_us);
        assert(slate::BlockHandoffTestAccess::extend_capture_time(handoff, observed_us) ==
               expected_us);
        assert(slate::BlockHandoffTestAccess::extend_capture_time(handoff, observed_us - 1) ==
               expected_us - 1);
    }
}

SLATE_TEST(test_pending_recovery_reuse_and_reset) {
    slate::PendingDirectInput pending{};
    pending.reset();
    slate::DirectInputTransition first{};
    first.selection_changed = true;
    first.selection.valid = true;
    first.selection.raw_key = 60;
    auto latest = first;
    latest.selection_changed = false;
    latest.retrigger = true;
    latest.selection.raw_key = 61;
    pending.defer_transition(0, first);
    pending.defer_transition(0, latest);
    slate::DirectInputTransition transition{};
    assert(pending.take_transition(0, transition));
    assert(transition.selection.raw_key == 61 && transition.retrigger);
    assert(!pending.take_transition(0, transition));
    pending.defer_generation(SLATE_MIDI_USB, 9);
    assert(!pending.matches_generation(SLATE_MIDI_USB, 8));
    uint32_t generation = 0;
    assert(pending.take_generation(SLATE_MIDI_USB, generation) && generation == 9);
    pending.defer_generation(SLATE_MIDI_USB, 10);
    assert(!pending.matches_generation(SLATE_MIDI_USB, generation));
    assert(pending.matches_generation(SLATE_MIDI_USB, 10));
    pending.defer_transition(0, first);
    pending.reset();
    assert(!pending.take_transition(0, transition) &&
           !pending.take_generation(SLATE_MIDI_USB, generation));

}

SLATE_TEST(test_parser_to_direct_owner_payload) {
    const slate_midi_port ports[] = {SLATE_MIDI_DIN, SLATE_MIDI_USB};
    for (const auto port : ports) {
        for (uint16_t velocity = 1; velocity <= 127; ++velocity) {
            slate_midi_capture_init();
            slate::MidiService midi{};
            slate::initialize_midi(midi);
            slate::DirectMidiInputOwner owner{};
            owner.initialize();
            const auto receive = [&](uint8_t status, uint8_t key, uint8_t value) {
                if (port == SLATE_MIDI_USB) {
                    const uint8_t packet[] = {static_cast<uint8_t>(status >> 4), status, key, value};
                    slate_midi_capture_usb(packet, 1, 0);
                } else {
                    slate_midi_capture_din(status, 0);
                    slate_midi_capture_din(key, 0);
                    slate_midi_capture_din(value, 0);
                }
                for (uint32_t pass = 0; pass < 3 * SLATE_MIDI_PORT_COUNT; ++pass)
                    slate::service_midi(midi, 0);
                slate_midi_event parsed{};
                assert(slate::test::pop_at_input_boundary(midi, parsed));
                const auto accepted = owner.accept(parsed, parsed.capture_us);
                assert(!slate::test::pop_at_input_boundary(midi, parsed));
                return accepted.timbres[0];
            };
            auto transition = receive(0x90, 60, static_cast<uint8_t>(velocity));
            assert(transition.selection_changed && transition.selection.valid);
            assert(transition.selection.raw_key == 60);
            assert(transition.selection.velocity == velocity);
            assert(owner.metrics(0).held_count == 1);
            (void)receive(0xB0, SLATE_MIDI_CC_SUSTAIN, velocity % 2 == 0 ? 64 : 127);
            transition = receive(0x90, 60, 0);
            assert(transition.selection.valid && !transition.selection_changed && !transition.retrigger);
            assert(owner.metrics(0).held_count == 1);
            transition = receive(0xB0, SLATE_MIDI_CC_SUSTAIN, 63);
            assert(transition.selection_changed && !transition.selection.valid);
            assert(owner.metrics(0).held_count == 0);
        }
    }
}
}  // namespace
