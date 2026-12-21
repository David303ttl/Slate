/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "status.h"
#include "timing.h"
#include "diagnostic_snapshot.h"
#include "diagnostics.h"
#include "status_sampler.h"
#include "synthesis_telemetry.h"
#include "midi_service.h"
#include "panel_service.h"
#include "audio_producer.h"
#include "usb_device.h"
#include "usb_audio_endpoint.h"
#include <cassert>
#include <cstring>
#include <cstdio>
// Faked display results; reset before every test.
struct DisplayFakes {
    bool init_ok = true;
    bool write_ok = true;
    uint32_t writes = 0;
};
static DisplayFakes display;
static void reset_display() { display = DisplayFakes{}; }
static const bool display_setup = slate::test::set_host_test_setup(reset_display);
extern "C" int slate_platform_display_init(void) { return display.init_ok; }
extern "C" int slate_platform_display_write(const char*, uint32_t count) {
    assert(count == 80); ++display.writes; return display.write_ok;
}
static uint32_t interrupt_mask;
extern "C" uint32_t slate_platform_cycles_now(void) { return 0; }
extern "C" uint32_t slate_platform_interrupt_save(void) { const auto previous = interrupt_mask; interrupt_mask = 1; return previous; }
extern "C" void slate_platform_interrupt_restore(uint32_t previous) { interrupt_mask = previous; }
extern "C" void slate_platform_audio_counters(slate_audio_counters* result) { *result = {11,12,13}; }
#if defined(SLATE_TIMING)
volatile struct slate_diagnostics slate_diagnostics{};
extern "C" uint32_t slate_audio_ring_minimum(void) { return SLATE_AUDIO_RING_FRAMES; }
extern "C" struct slate_usb_audio_stats slate_usb_audio_status(void) { return {}; }
#endif
extern "C" void slate_midi_capture_status(slate_midi_port port, slate_midi_capture_diagnostics* result) {
    const uint32_t offset = static_cast<uint32_t>(port) * 10;
    *result = {21 + offset,22 + offset,23 + offset,24 + offset,25 + offset};
}
extern "C" void slate_platform_usb_diagnostics(slate_usb_diagnostics* result) { *result = {41,42,43,44,45,46,47,48,49,50}; }
slate::MidiServiceMetrics slate::midi_service_metrics(const MidiService&) {
    MidiServiceMetrics metrics{};
    metrics.ports[0].accepted = 51; metrics.ports[1].accepted = 52;
    metrics.ports[0].queue_loss = 53; metrics.ports[1].malformed = 54;
    metrics.ports[0].queue_high_water = 55; metrics.protected_high_water = 56;
    return metrics;
}
slate::PanelServiceMetrics slate::panel_service_metrics(const PanelService&) { return {57, 58}; }
slate::AudioProducerMetrics slate::audio_producer_metrics(const AudioProducer&) { return {59, {}}; }
SLATE_TEST(status_adapter) {
    slate::RuntimeStatus status{};
    slate::MidiService midi{};
    slate::PanelService panel{};
    slate::AudioProducer producer{};
    status.encoder_events = 61; status.button_events = 62; status.foreground_overruns = 63;
    status.timing_available = true;
    slate::sample_status(status, midi, panel, producer);
    assert(status.audio.underrun_frames == 11 && status.audio.underrun_episodes == 12 && status.audio.output_faults == 13);
    for (uint32_t port = 0; port < 2; ++port) {
        const auto& capture = status.midi[port].capture;
        assert(capture.generation == 21 + port * 10 && capture.lost == 22 + port * 10 && capture.faults == 23 + port * 10);
        assert(capture.disabled == 24 + port * 10 && capture.high_water == 25 + port * 10);
    }
    assert(status.midi[0].accepted == 51 && status.midi[1].accepted == 52 && status.midi[0].loss == 53);
    assert(status.midi[1].malformed == 54 && status.midi[0].high_water == 55 && status.midi_protected_high_water == 56);
    assert(status.panel_loss == 57 && status.panel_invalid == 58 && status.producer_deadline_misses == 59);
    assert(status.usb.resets == 41 && status.usb.faults == 42 && status.usb.setup_replacements == 43 && status.usb.configured == 44);
    assert(status.usb.setups == 45 && status.usb.in_completions == 46 && status.usb.control_stage == 47 && status.usb.request == 48 && status.usb.value == 49 && status.usb.last_fault == 50);
    assert(status.encoder_events == 61 && status.button_events == 62 && status.foreground_overruns == 63);
    assert(status.timing_available);
}
#if defined(SLATE_TIMING)
// Process-wide timing scopes behind the snapshot fields.
static const bool scopes_seeded = [] {
    slate_timing_record(SLATE_TIMING_DAC_ISR, UINT32_MAX - 455, 0);
    slate_timing_record(SLATE_TIMING_PRODUCER, 0, 2000);
    slate_timing_record(SLATE_TIMING_FOREGROUND, 0, 100);
    slate_timing_record(SLATE_TIMING_BLOCK_PREPARE, 0, 101);
    slate_timing_record(SLATE_TIMING_EVENT_COLLECTION, 0, 202);
    slate_timing_record(SLATE_TIMING_EVENT_RENDER, 0, 303);
    slate_timing_record(SLATE_TIMING_OUTPUT_CONVERSION, 0, 404);
    for (uint32_t index = 1; index < 10; ++index) {
        slate_timing_record(SLATE_TIMING_DAC_ISR, 0, 123);
        slate_timing_record(SLATE_TIMING_PRODUCER, 0, 1000);
        slate_timing_record(SLATE_TIMING_FOREGROUND, 0, 50);
    }
    slate_timing_record(static_cast<slate_timing_scope>(-1), 0, UINT32_MAX);
    slate_timing_record(SLATE_TIMING_SCOPE_COUNT, 0, UINT32_MAX);
    return true;
}();
#endif

SLATE_TEST(display_initialization_and_failures) {
    slate::ApplicationStatus status{};
    assert(slate::initialize_application_status(status));
    assert(display.writes == 1 && std::memcmp(status.cells, "SLATE AUDIO", 11) == 0);
    display.init_ok = false;
    assert(!slate::initialize_application_status(status));
    display.init_ok = true; display.write_ok = false;
    assert(!slate::initialize_application_status(status));
}

SLATE_TEST(audio_load_rows) {
    slate::ApplicationStatus status{};
    slate::set_audio_load_status(status, {});
    assert(std::memcmp(status.cells,
                       "STATUS   UNAVAILABLE"
                       "      CYCLES  LOAD %"
                       "NOW       --      --"
                       "WORST     --      --", sizeof(status.cells)) == 0);
    slate::set_audio_load_status(status, {0, 0, true, false});
    assert(std::memcmp(status.cells,
                       "STATUS    PUSH:RESET"
                       "      CYCLES  LOAD %"
                       "NOW       --      --"
                       "WORST     --      --", sizeof(status.cells)) == 0);
    slate::set_audio_load_status(status, {64000, 96000, true, true});
    assert(std::memcmp(status.cells,
                       "STATUS    PUSH:RESET"
                       "      CYCLES  LOAD %"
                       "NOW    64000   50.0%"
                       "WORST  96000   75.1%", sizeof(status.cells)) == 0);
    slate::set_audio_load_status(status, {1, 127904, true, true});
    assert(std::memcmp(status.cells,
                       "STATUS    PUSH:RESET"
                       "      CYCLES  LOAD %"
                       "NOW        1    0.0%"
                       "WORST 127904  100.0%", sizeof(status.cells)) == 0);
    slate::set_audio_load_status(status, {128000, 1000000, true, true});
    assert(std::memcmp(status.cells,
                       "STATUS    PUSH:RESET"
                       "      CYCLES  LOAD %"
                       "NOW   128000  100.1%"
                       "WORST    OVR  781.8%", sizeof(status.cells)) == 0);
    slate::set_audio_load_status(status, {UINT32_MAX, UINT32_MAX, true, true});
    assert(std::memcmp(status.cells,
                       "STATUS    PUSH:RESET"
                       "      CYCLES  LOAD %"
                       "NOW      OVR     OVR"
                       "WORST    OVR     OVR", sizeof(status.cells)) == 0);
}

static slate::RuntimeStatus packed_diagnostics() {
    slate::RuntimeStatus diagnostics{};
    diagnostics.audio = {UINT32_MAX, 12, 3};
    diagnostics.midi[SLATE_MIDI_DIN].accepted = 56;
    diagnostics.midi[SLATE_MIDI_USB].accepted = 78;
    diagnostics.midi[SLATE_MIDI_USB].capture.lost = 17;
    diagnostics.midi[SLATE_MIDI_USB].loss = 19;
    diagnostics.midi[SLATE_MIDI_USB].malformed = 23;
    diagnostics.timbre_a.engine = 2;
    diagnostics.timbre_a.members = 3;
    diagnostics.timbre_a.held = 4;
    diagnostics.timbre_a.selected_key = 64;
    diagnostics.timbre_a.rejections = 5;
    diagnostics.timbre_a.input_loss = 6;
    diagnostics.timbre_a.control_generation = 7;
    diagnostics.timbre_b.engine = 1;
    diagnostics.timbre_b.members = 2;
    diagnostics.timbre_b.held = 3;
    diagnostics.timbre_b.selected_key = 72;
    diagnostics.timbre_b.rejections = 8;
    slate::pack_synthesis_telemetry(diagnostics.timbre_a, 60);
    slate::pack_synthesis_telemetry(diagnostics.timbre_b, 67);
    slate::pack_synthesis_rejections(diagnostics);
    return diagnostics;
}

SLATE_TEST(telemetry_packing) {
    const auto diagnostics = packed_diagnostics();
    assert((diagnostics.timbre_a.state_word >> slate::telemetry_selected_shift &
            slate::telemetry_mask(slate::telemetry_key_bits)) == 64);
    assert((diagnostics.timbre_a.state_word >> slate::telemetry_raw_key_shift &
            slate::telemetry_mask(slate::telemetry_raw_key_bits)) == 60);
    assert((diagnostics.timbre_a.event_word >> slate::telemetry_input_loss_shift &
            slate::telemetry_mask(slate::telemetry_input_loss_bits)) == 6);
    assert((diagnostics.timbre_a.event_word >> slate::telemetry_control_shift &
            slate::telemetry_mask(slate::telemetry_control_bits)) == 7);
}

#if defined(SLATE_TIMING)
SLATE_TEST(diagnostic_snapshots) {
    auto diagnostics = packed_diagnostics();
    diagnostics.timing_available = true;
    slate::DiagnosticSnapshot snapshot{};
    diagnostics.midi[SLATE_MIDI_DIN].capture.generation = 7;
    diagnostics.midi[SLATE_MIDI_USB].capture.generation = 9;
    constexpr uint16_t next_pause_transaction = 64;
    slate::capture_diagnostics(snapshot, diagnostics, 0xFFFFFFF0, slate::DiagnosticOperation::snapshot,
                               next_pause_transaction);
    using Field = slate::DiagnosticField;
    assert(slate::diagnostic_snapshot_words == 48);
    assert(snapshot[Field::version] == slate::diagnostic_snapshot_version && snapshot[Field::captured_us] == 0xFFFFFFF0);
    assert(snapshot[Field::next_pause_transaction] == next_pause_transaction);
    assert(snapshot[Field::timing_available] == 1 && snapshot[Field::block_budget_cycles] == 127904);
    assert(snapshot[Field::dac_current_cycles] == 123 && snapshot[Field::dac_maximum_cycles] == 456);
    assert(snapshot[Field::producer_maximum_cycles] == 2000 && snapshot[Field::foreground_samples] == 10);
    assert(snapshot[Field::underrun_frames] == UINT32_MAX && snapshot[Field::audio_faults] == 3);
    assert(snapshot[Field::din_accepted] == 56 && snapshot[Field::usb_accepted] == 78);
    assert(snapshot[Field::usb_raw_loss] == 17 && snapshot[Field::usb_event_loss] == 19);
    assert(snapshot[Field::din_generation] == 7 && snapshot[Field::usb_generation] == 9);
    slate::capture_diagnostics(snapshot, diagnostics, 0xFFFFFFF0, slate::DiagnosticOperation::snapshot,
                               next_pause_transaction);
    assert(snapshot[Field::timbre_a_state_word] == diagnostics.timbre_a.state_word);
    assert(snapshot[Field::timbre_a_event_word] == diagnostics.timbre_a.event_word);
    assert(snapshot[Field::timbre_b_state_word] == diagnostics.timbre_b.state_word);
    assert(snapshot[Field::timbre_b_event_word] == diagnostics.timbre_b.event_word);
    assert(diagnostics.rejection_pair == (8u << slate::telemetry_rejection_pair_upper_shift) + 5u);
    slate::DiagnosticSnapshot phase_snapshot{};
    diagnostics.output_safety = {27, 3, 2};
    diagnostics.filter_state_resets = 9;
    const uint32_t phase_words = slate::capture_diagnostics(phase_snapshot, diagnostics, 0xFFFFFFF0,
        slate::DiagnosticOperation::phase_snapshot, next_pause_transaction);
    using PhaseField = slate::DiagnosticPhaseField;
    assert(phase_words == slate::diagnostic_phase_snapshot_words && phase_words == 15);
    assert(phase_snapshot[PhaseField::filter_state_resets] == 9);
    assert(phase_snapshot[PhaseField::version] == slate::diagnostic_snapshot_version &&
           phase_snapshot[PhaseField::captured_us] == 0xFFFFFFF0);
    assert(phase_snapshot[PhaseField::next_pause_transaction] == next_pause_transaction);
    assert(phase_snapshot[PhaseField::timing_available] == 1 && phase_snapshot[PhaseField::block_budget_cycles] == 127904);
    assert(phase_snapshot[PhaseField::producer_maximum_cycles] == 2000);
    assert(phase_snapshot[PhaseField::block_prepare_maximum_cycles] == 101);
    assert(phase_snapshot[PhaseField::event_collection_maximum_cycles] == 202);
    assert(phase_snapshot[PhaseField::event_render_maximum_cycles] == 303);
    assert(phase_snapshot[PhaseField::output_conversion_maximum_cycles] == 404);
    assert(phase_snapshot[PhaseField::clipped_samples] == 27 &&
           phase_snapshot[PhaseField::non_finite_samples] == 3 &&
           phase_snapshot[PhaseField::conversion_saturations] == 2);
    diagnostics.stack_high_water_bytes = 8192;
    slate::capture_diagnostics(phase_snapshot, diagnostics, 0xFFFFFFF0, slate::DiagnosticOperation::phase_snapshot,
                               next_pause_transaction);
    assert(phase_snapshot[PhaseField::stack_high_water_bytes] == 8192);
    diagnostics.audio = {};
    assert(snapshot[Field::underrun_frames] == UINT32_MAX);
    for (uint32_t word : snapshot.words) std::printf("%08x", static_cast<unsigned>(word));
}
#endif
