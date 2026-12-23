/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime/support.h"
#include "display_graph.h"
#include "audio_output.h"
#include "application_format.h"
#include "usb_audio_endpoint.h"


static_assert(!std::is_convertible_v<slate::SynthesisRuntime&, slate::BlockHandoff&>);
static_assert(std::is_same_v<decltype(std::declval<slate::SynthesisRuntime&>().active_controls(0)),
                             const slate::ControlSnapshot*>);
static_assert(std::is_same_v<decltype(std::declval<slate::SynthesisRuntime&>().pending_controls(0)),
                             const slate::ControlSnapshot*>);
static_assert(std::is_default_constructible<slate::SynthesisRuntime>::value &&
              std::is_trivially_destructible<slate::SynthesisRuntime>::value,
              "static synthesis storage must retain trivial destruction and value initialization");

FakePlatform fake;

void reset_fixture() {
    fake = FakePlatform{};
    slate_audio_ring_reset(0);
    slate_diagnostics.application_entered = 0;
    slate_diagnostics.foreground_ticks = 0;
    slate_diagnostics.platform_error = 0;
    slate_diagnostics.boot_reset_flags = 0;
    slate_diagnostics.boot_panel_sample_us = 0;
    slate_diagnostics.boot_application_admission_us = 0;
    slate_diagnostics.stack_high_water_bytes = 0;
    slate_diagnostics.boot_application_route = 0;
}

extern "C" {
volatile struct slate_diagnostics slate_diagnostics{};

uint32_t slate_platform_time_us(void) { return fake.current_time_us; }
int slate_platform_wait_us(uint32_t) { return 1; }
uint32_t slate_platform_interrupt_save(void) { return 0; }
void slate_platform_interrupt_restore(uint32_t) {}
void slate_platform_interrupt_enable(void) {}
uint32_t slate_platform_cycles_now(void) { return fake.current_time_us; }
int slate_platform_cycles_init(void) { return 1; }

void slate_midi_capture_init(void) {
    ++fake.midi_capture_initializations;
    fake.midi_capture_initialized = true;
    for (auto& generation : fake.capture_generation) generation = 1;
    fake.capture_rx_enabled[SLATE_MIDI_DIN] = SLATE_PARAMETER_MIDI_DIN_RX_DEFAULT_STARTUP;
    fake.capture_rx_enabled[SLATE_MIDI_USB] = SLATE_PARAMETER_MIDI_USB_RX_DEFAULT_STARTUP;
    fake.midi_capture_status_reads = 0;
    fake.midi_capture_epoch_reads = 0;
}
void slate_midi_capture_din(uint8_t, uint32_t) {}
void slate_midi_capture_usb(const uint8_t*, uint32_t, uint32_t) {}
void slate_midi_capture_reset(enum slate_midi_port port) {
    if (port == SLATE_MIDI_DIN || port == SLATE_MIDI_USB) ++fake.capture_generation[port];
}
int slate_midi_capture_rx_enabled(enum slate_midi_port port) {
    return port < SLATE_MIDI_PORT_COUNT && fake.capture_rx_enabled[port];
}
int slate_midi_capture_set_rx_enabled(enum slate_midi_port port, int enabled) {
    if (port >= SLATE_MIDI_PORT_COUNT) return 0;
    if (fake.capture_rx_enabled[port] != (enabled != 0)) {
        fake.capture_rx_enabled[port] = enabled != 0;
        slate_midi_capture_reset(port);
        fake.midi_capture_records[port].clear();
    }
    return 1;
}
void slate_midi_capture_fault(enum slate_midi_port port) { slate_midi_capture_reset(port); }
int slate_midi_capture_pop(enum slate_midi_port port, struct slate_midi_capture* item) {
    return fake.midi_capture_records[port].try_pop(*item);
}
int slate_midi_capture_front_current(enum slate_midi_port port, uint32_t generation) {
    const auto* front = fake.midi_capture_records[port].front();
    return front != nullptr && front->generation == generation;
}
void slate_midi_capture_status(enum slate_midi_port port, struct slate_midi_capture_diagnostics* result) {
    assert(fake.midi_capture_initialized);
    assert(port == SLATE_MIDI_DIN || port == SLATE_MIDI_USB);
    ++fake.midi_capture_status_reads;
    *result = {fake.capture_generation[port], 0, 0, fake.capture_disabled ? 1U : 0U, 0};
}
int slate_midi_capture_epoch_snapshot(enum slate_midi_port port,
                                      struct slate_midi_capture_epoch* result) {
    assert(fake.midi_capture_initialized);
    if ((port != SLATE_MIDI_DIN && port != SLATE_MIDI_USB) || result == nullptr) return 0;
    ++fake.midi_capture_epoch_reads;
    *result = {fake.capture_generation[port], fake.capture_disabled ? 1U : 0U};
    return 1;
}
int slate_midi_capture_epoch_snapshots(
    struct slate_midi_capture_epoch result[SLATE_MIDI_PORT_COUNT]) {
    assert(fake.midi_capture_initialized);
    if (result == nullptr) return 0;
    ++fake.midi_capture_epoch_reads;
    for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port)
        result[port] = {fake.capture_generation[port], fake.capture_disabled ? 1U : 0U};
    return 1;
}
void slate_platform_din_init(void) {}
enum slate_audio_output_state slate_platform_audio_state(void) { return fake.audio_output_state; }
int slate_platform_audio_init(void) { return fake.audio_output_state == SLATE_AUDIO_STOPPED; }
int slate_platform_audio_start(void) {
    if (fake.audio_output_state != SLATE_AUDIO_STOPPED || !fake.audio_start_succeeds) return 0;
    fake.audio_output_state = SLATE_AUDIO_RUNNING;
    return 1;
}
void slate_platform_audio_request_stop(void) {
    if (fake.audio_output_state == SLATE_AUDIO_RUNNING) fake.audio_output_state = SLATE_AUDIO_STOPPING;
}
enum slate_audio_output_state slate_platform_audio_service_stop(void) {
    if (fake.audio_output_state == SLATE_AUDIO_STOPPING && fake.audio_stop_ready) fake.audio_output_state = SLATE_AUDIO_STOPPED;
    return fake.audio_output_state;
}
int slate_platform_runtime_panel_sample(struct slate_runtime_panel_sample* sample) {
    if (!fake.panel_sample_succeeds) return 0;
    *sample = fake.panel_sample;
    return 1;
}
void slate_platform_panel_init(void) { ++fake.panel_initializations; }
int slate_platform_usb_init(void) {
    ++fake.usb_initializations;
    fake.usb_audio_mode = {};
    return fake.usb_initialization_succeeds;
}
void slate_platform_usb_service(void) {}
struct slate_usb_audio_mode slate_platform_usb_audio_mode(void) { return fake.usb_audio_mode; }
void slate_platform_usb_audio_set(int enabled) { fake.usb_audio_mode.enabled = enabled != 0; }
void slate_host_port_init(uint32_t) {}
struct slate_host_port slate_host_port_step(uint32_t) { ++fake.host_steps; return {0, false, false, true}; }
bool slate_host_link_current(uint32_t) { return false; }
void slate_host_port_reset(bool) {}
bool slate_host_quiescent(void) { return true; }
bool slate_host_submit(const struct slate_host_packet*, const uint8_t*, uint8_t*) { return false; }
bool slate_host_reap(struct slate_host_completion*) { return false; }
void slate_host_cancel(uint32_t) {}
#if defined(SLATE_TIMING)
void slate_host_debug_snapshot(struct slate_host_debug* result) { *result = {}; }
#endif
int slate_platform_usb_midi_tx_epoch(uint32_t* epoch) { *epoch = 1; return 1; }
int slate_platform_din_tx_byte(uint8_t byte) { fake.din_output.push_back(byte); return 1; }
int slate_platform_usb_midi_write(const uint8_t* data, uint32_t size, uint32_t) {
    fake.usb_output.insert(fake.usb_output.end(), data, data + size);
    return 1;
}
void slate_platform_audio_counters(struct slate_audio_counters* result) { *result = {}; }
void slate_platform_usb_diagnostics(struct slate_usb_diagnostics* result) { *result = {}; }
#if defined(SLATE_TIMING)
struct slate_usb_audio_stats slate_usb_audio_status(void) { return {}; }
extern const uint8_t __slate_image_metadata_start__[SLATE_APPLICATION_MANIFEST_SIZE_BYTES] = {};
#endif
int slate_platform_display_init(void) { return fake.display_initialization_succeeds; }
int slate_platform_display_write(const char*, uint32_t) { return 1; }
// The LCD: a cursor write selects a character cell, a glyph write selects custom-glyph memory.
int slate_platform_display_glyph(uint32_t, uint32_t) {
    fake.display_glyph_memory = true;
    return 1;
}
int slate_platform_display_cursor(uint32_t cell, uint32_t) {
    if (cell >= sizeof(fake.displayed_cells)) return -1;
    fake.display_glyph_memory = false;
    fake.display_cursor = cell;
    return 1;
}
int slate_platform_display_byte(uint8_t byte, uint8_t data, uint32_t) {
    if (data == 0 || fake.display_glyph_memory) return 1;
    char cell = static_cast<char>(byte);
    if (byte < SLATE_DISPLAY_GLYPH_COUNT)
        for (int candidate = 0; candidate <= UINT8_MAX; ++candidate)
            if (slate::display_graph_cell(static_cast<char>(candidate)) &&
                slate::display_graph_wire_code(static_cast<char>(candidate)) == byte) {
                cell = static_cast<char>(candidate);
                break;
            }
    fake.displayed_cells[fake.display_cursor] = cell;
    fake.display_cursor = (fake.display_cursor + 1) % sizeof(fake.displayed_cells);
    return 1;
}
int slate_platform_request_reset(uint32_t command) { fake.reset_command = command; return 1; }
void slate_platform_reset(void) {
    ++fake.platform_resets;
    if (fake.trap_platform_reset) fake.platform_reset_boundary.jump();
    std::abort();
}
}

const bool fixture_setup = slate::test::set_host_test_setup(reset_fixture);
