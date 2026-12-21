/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "platform_registers.h"
#include "audio_output.h"
#include "diagnostic_controls.h"
#include "audio_producer.h"
#include "service_limits.h"
#include "cycles.h"
#include "timing.h"
#include "display_service.h"
#include "panel_service.h"
#include "panel.h"
#include "midi_service.h"
#include "midi_test_support.h"
#include "din.h"
#include "display.h"
#include "foreground.h"
#include "gpio.h"
#include <cassert>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <vector>
struct Register { uint32_t address; uint32_t value; };
static Register registers[128];
static uint32_t register_count;
static uint32_t now_us;
static bool fail_wait;
static bool sampling_panel;
static uint32_t panel_serial_bits;
static uint32_t panel_serial_reads;
static bool tracing;
static Register* pending_access;
static std::vector<Register> accesses;
static void finish_access() {
    if (tracing && pending_access != nullptr) accesses.push_back(*pending_access);
    pending_access = nullptr;
}
static void begin_trace() { finish_access(); accesses.clear(); tracing = true; }
extern "C" volatile uint32_t* test_platform_register(uint32_t address) {
    finish_access();
    for (uint32_t index = 0; index < register_count; ++index) {
        if (registers[index].address != address) continue;
        if (address == 0xE0001004 || address == 0xE000E018) ++registers[index].value;
        if (sampling_panel && address == 0x40020010) {
            assert(panel_serial_reads < 16);
            registers[index].value = ((panel_serial_bits >> panel_serial_reads++) & 1) << 7;
        }
        pending_access = &registers[index];
        return &registers[index].value;
    }
    assert(register_count < 128);
    Register& item = registers[register_count++];
    item = {address, 0};
    pending_access = &item;
    return &item.value;
}
extern "C" uint32_t slate_platform_time_us(void) { return now_us; }
extern "C" int slate_platform_wait_us(uint32_t us) { now_us += us; return !fail_wait; }
extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
extern "C" void slate_platform_synchronize(void) {}
extern "C" void DMA2_Stream3_IRQHandler(void);
extern "C" void USART3_IRQHandler(void);
constexpr uint32_t dma_low_status = 0x40026400;
constexpr uint32_t word_stream = 0x40026400 + 0x10 + 3 * 0x18;
constexpr uint32_t word_complete = 1u << 27;
constexpr uint32_t current_target = 1u << 19;
/* Emulate the word stream finishing its current buffer and switching to the other. */
static void dma_block() {
    *test_platform_register(word_stream) ^= current_target;
    *test_platform_register(dma_low_status) = word_complete;
    DMA2_Stream3_IRQHandler();
    *test_platform_register(dma_low_status) = 0;
}
static uint32_t idle_buffer_address() {
    const bool second_current = (*test_platform_register(word_stream) & current_target) != 0;
    return *test_platform_register(word_stream + (second_current ? 0x0C : 0x10));
}
static uint32_t silence_address() {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(slate_audio_silence_block()));
}
static void stop_audio() {
    slate_platform_audio_request_stop();
    for (uint32_t block = 0; block < 3 && slate_platform_audio_state() == SLATE_AUDIO_STOPPING; ++block) dma_block();
    assert(slate_platform_audio_state() == SLATE_AUDIO_STOPPED);
    assert((*test_platform_register(0x40010400) & 1) == 0);
}
static bool interrupt_publication;
static bool stop_on_interrupt;
extern "C" void test_audio_atomic_store(void) {
    if (!interrupt_publication) return;
    interrupt_publication = false;
    if (stop_on_interrupt) {
        slate_platform_audio_request_stop();
        for (uint32_t block = 0; block < 3; ++block) dma_block();
    } else {
        dma_block();
    }
}
static void prefill() {
    slate::AudioProducer producer{};
    slate::initialize_audio_producer(producer);
    slate::refill_audio(producer);
}
static uint32_t display_nibble_pulses() {
    finish_access();
    uint32_t pulses = 0;
    for (const auto& access : accesses)
        if (access.address == 0x40020018 && access.value == 2) ++pulses;
    return pulses;
}
struct DisplayTransfer { bool data; uint8_t byte; };
/* The bytes the traced accesses clocked into the display, decoded at each enable rising edge. */
static std::vector<DisplayTransfer> display_transfers() {
    finish_access();
    std::vector<DisplayTransfer> transfers;
    uint32_t pins = 0, byte = 0, nibbles = 0;
    for (const auto& access : accesses) {
        if (access.address != 0x40020018) continue;
        pins = (pins | (access.value & 0xFFFF)) & ~(access.value >> 16);
        if (access.value != 2) continue;
        byte = (byte << 4) | ((pins >> 2) & 15);
        if (++nibbles != 2) continue;
        transfers.push_back({(pins & 1) != 0, static_cast<uint8_t>(byte)});
        nibbles = 0;
        byte = 0;
    }
    return transfers;
}
static void display_glyph_upload(const std::vector<DisplayTransfer>& transfers) {
    constexpr uint32_t glyphs = 8, rows = 8, pixel_mask = 0x1F;
    assert(transfers.size() > glyphs * (rows + 1) + 1);
    for (uint32_t glyph = 0; glyph < glyphs; ++glyph) {
        const uint32_t first = glyph * (rows + 1);
        assert(!transfers[first].data && transfers[first].byte == (0x40 | glyph * rows));
        const uint32_t height = glyph == 0 ? rows : glyph;
        for (uint32_t row = 0; row < rows; ++row)
            assert(transfers[first + 1 + row].data &&
                   transfers[first + 1 + row].byte == (row + height == rows ? pixel_mask : 0u));
    }
    const auto& cursor = transfers[glyphs * (rows + 1)];
    assert(!cursor.data && cursor.byte == 0x80);
}
static void display_recovery(slate::DisplayService& display) {
    char frame[slate::display_cells];
    for (bool fail_data : {false, true}) {
        std::memset(frame, fail_data ? 'y' : 'x', sizeof(frame));
        assert(slate::set_display_frame(display, frame, sizeof(frame)));
        now_us += 50;
        if (fail_data) {
            assert(slate::service_display(display, now_us));
            now_us += 50;
        }
        fail_wait = true;
        assert(!slate::service_display(display, now_us));
        fail_wait = false;
        const uint32_t before = now_us;
        assert(!slate::service_display(display, now_us));
        assert(now_us == before); // Failure stays bounded; no blocking runtime initialization.
        // The caller reinitializes the physical display only with audio stopped.
        assert(slate_platform_audio_state() != SLATE_AUDIO_RUNNING);
        assert(slate_platform_display_init());
        begin_trace();
        for (uint32_t step = 0; step < 2 * slate::display_cells; ++step) {
            assert(slate::service_display(display, now_us));
            now_us += 50;
        }
        assert(display_nibble_pulses() >= 4 * slate::display_cells);
        tracing = false;
    }
}

// The platform drivers keep process-wide state, so these tests run as one session in this order.
SLATE_TEST(shared_input_boundaries) {
    assert(slate_saturating_increment(0) == 1);
    assert(slate_saturating_increment(UINT32_MAX - 1) == UINT32_MAX);
    assert(slate_saturating_increment(UINT32_MAX) == UINT32_MAX);
    // Clockwise, anticlockwise, bounce, then an impossible two-bit jump.
    for (bool clockwise : {false, true}) {
        uint8_t previous = 3;
        int8_t edges = 0;
        const uint8_t positive[] = {1,0,2,3};
        const uint8_t negative[] = {2,0,1,3};
        for (uint32_t index = 0; index < 4; ++index) {
            const auto result = slate::decode_encoder(previous, edges, clockwise ? positive[index] : negative[index]);
            assert(!result.invalid && result.detent == (index == 3 ? (clockwise ? 1 : -1) : 0));
        }
        assert(edges == 0);
        assert(slate::decode_encoder(previous, edges, 1).detent == 0);
        assert(slate::decode_encoder(previous, edges, 3).detent == 0 && edges == 0);
        assert(slate::decode_encoder(previous, edges, 0).invalid && edges == 0);
    }
    slate::DebouncedButton button{false, false, UINT32_MAX - 10};
    assert(!slate::debounce_button(button, true, UINT32_MAX - 5, 10));
    assert(!slate::debounce_button(button, true, 3, 10));
    assert(slate::debounce_button(button, true, 4, 10) && button.stable);
    assert(!slate::debounce_button(button, false, 5, 10));
    assert(!slate::debounce_button(button, true, 6, 10));
    assert(!slate::debounce_button(button, false, 7, 10));
    assert(!slate::debounce_button(button, false, 16, 10));
    assert(slate::debounce_button(button, false, 17, 10) && !button.stable);
}

SLATE_TEST(gpio_field_preservation) {
    for (uint32_t pin : {3u, 5u, 11u}) {
        const uint32_t base = 0x40020400;
        const uint32_t shift = pin * 2;
        const uint32_t fields = 3u << shift;
        const uint32_t alternate_address = base + (pin < 8 ? 0x20 : 0x24);
        const uint32_t alternate_shift = (pin % 8) * 4;
        for (uint32_t offset : {0u, 4u, 8u, 12u, 32u, 36u}) *test_platform_register(base + offset) = UINT32_MAX;
        slate_gpio_configure(base, pin, 2, 0, 7);
        assert(*test_platform_register(base) == ((UINT32_MAX & ~fields) | (2u << shift)));
        assert(*test_platform_register(base + 4) == (UINT32_MAX & ~(1u << pin)));
        assert(*test_platform_register(base + 8) == (UINT32_MAX & ~fields));
        assert(*test_platform_register(base + 12) == (UINT32_MAX & ~fields));
        const uint32_t alternate = (UINT32_MAX & ~(15u << alternate_shift)) | (7u << alternate_shift);
        assert(*test_platform_register(alternate_address) == alternate);
        assert(*test_platform_register(base + (pin < 8 ? 0x24 : 0x20)) == UINT32_MAX);
        slate_gpio_configure(base, pin, 1, 3, 0);
        assert(*test_platform_register(alternate_address) == alternate);
        assert(*test_platform_register(base + 8) == UINT32_MAX);
    }
}

SLATE_TEST(diagnostic_controls_pause_and_stop) {
    slate::DiagnosticControls controls{};
    controls.accept_diagnostic_operation(slate::DiagnosticOperation::pause_audio, UINT32_MAX - 50000);
    assert(controls.audio_paused(10000));
    assert(!controls.audio_paused(50000));
    assert(!controls.midi_paused(100));
    controls.accept_diagnostic_operation(slate::DiagnosticOperation::pause_midi, 100);
    assert(controls.midi_paused(2000099));
    assert(!controls.midi_paused(2000100));
    slate::DiagnosticControls stopped_controls{};
    stopped_controls.accept_diagnostic_operation(slate::DiagnosticOperation::stop_audio, 100);
    assert(stopped_controls.audio_stopped());
    stopped_controls.accept_diagnostic_operation(slate::DiagnosticOperation::resume_audio, 200);
    assert(!stopped_controls.audio_stopped());
}

SLATE_TEST(cycle_counter_requires_trace_enable) {
    *test_platform_register(0x40013008) = 2;
    assert(slate_platform_cycles_init());
    assert((*test_platform_register(0xE000EDFC) & 0x01000000) != 0);
    *test_platform_register(0xE0001000) = 0x02000000;
    assert(!slate_platform_cycles_init());
    *test_platform_register(0xE0001000) = 0;
}

SLATE_TEST(audio_sequence) {
    *test_platform_register(word_stream) = 0;
    assert(slate_platform_audio_init());
    slate_audio_frame block[SLATE_AUDIO_BLOCK_FRAMES];
    for (auto& frame : block) frame = {0x12345, 0x23456};
    assert(slate_audio_publish(block) && slate_audio_publish(block));
    assert(slate_platform_audio_start());
    // TIM8 runs phase 0 with its compare offsets and all five DMA requests enabled.
    assert(*test_platform_register(0x40010400 + 0x2C) == 998);
    assert(*test_platform_register(0x40010400 + 0x34) == 8 && *test_platform_register(0x40010400 + 0x38) == 120);
    assert(*test_platform_register(0x40010400 + 0x3C) == 40 && *test_platform_register(0x40010400 + 0x40) == 80);
    assert(*test_platform_register(0x40010400 + 0x0C) == 0x1F00 && *test_platform_register(0x40010400) == 1);
    const auto stream = [](uint32_t index) { return 0x40026400u + 0x10 + index * 0x18; };
    const uint32_t peripherals[][2] = {{1, 0x4001042C}, {2, 0x40020418}, {3, 0x4001300C}, {4, 0x40020818}, {7, 0x40020818}};
    for (const auto& item : peripherals) {
        assert(*test_platform_register(stream(item[0]) + 0x08) == item[1]);
        assert(*test_platform_register(stream(item[0]) + 0x04) == (item[0] == 3 ? SLATE_AUDIO_BLOCK_WORDS : SLATE_AUDIO_PHASES));
        assert((*test_platform_register(stream(item[0])) & 0x0E000001) == 0x0E000001);
    }
    assert((*test_platform_register(word_stream) & 0x40016) == 0x40016);
    assert(*test_platform_register(0xE000E104) & (1u << 27));
    // Each completed block queues the next published block, then silence on underrun.
    slate_audio_counters counters{};
    assert(slate_audio_publish(block));
    dma_block();
    assert(idle_buffer_address() != silence_address());
    dma_block();
    assert(idle_buffer_address() == silence_address());
    slate_platform_audio_counters(&counters);
    assert(counters.underrun_frames == SLATE_AUDIO_BLOCK_FRAMES && counters.underrun_episodes == 1);
    dma_block();
    slate_platform_audio_counters(&counters);
    assert(counters.underrun_frames == 2 * SLATE_AUDIO_BLOCK_FRAMES && counters.underrun_episodes == 1);
    assert(slate_audio_publish(block));
    dma_block();
    assert(idle_buffer_address() != silence_address());
    stop_audio();
    assert((*test_platform_register(0x40020418) & 0x210) == 0x210);
}

SLATE_TEST(stop_publication_interleaving) {
    *test_platform_register(word_stream) = 0;
    assert(slate_platform_audio_init());
    slate_audio_ring_reset(224);
    slate_audio_frame block[SLATE_AUDIO_BLOCK_FRAMES]{};
    assert(slate_audio_publish(block) && slate_audio_publish(block));
    assert(slate_platform_audio_start());
    stop_on_interrupt = true;
    interrupt_publication = true;
    assert(slate_audio_publish(block));
    assert(slate_platform_audio_state() == SLATE_AUDIO_STOPPED);
    assert(slate_audio_ring_occupancy() == SLATE_AUDIO_BLOCK_FRAMES);
    assert(!slate_audio_publish(block));
    stop_on_interrupt = false;
    assert(!slate_platform_audio_start());
    assert(slate_platform_audio_service_stop() == SLATE_AUDIO_STOPPED);
    assert(slate_audio_ring_occupancy() == 0);
    dma_block();
    assert(slate_audio_ring_occupancy() == 0);
    slate::AudioProducer producer{};
    assert(slate::start_audio_session(producer));
    *test_platform_register(0x40013008) = 0x42;
    // A fault can interrupt an already admitted publication without resetting
    // its cursors. Recovery discards it before starting a new producer epoch.
    interrupt_publication = true;
    assert(slate::produce_audio_block(producer));
    assert(slate_platform_audio_state() == SLATE_AUDIO_FAULT_HELD);
    assert((*test_platform_register(0x40010400) & 1) == 0);
    assert(!slate::produce_audio_block(producer));
    assert(!slate::start_audio_session(producer));
    assert(slate_platform_audio_state() == SLATE_AUDIO_FAULT_HELD);
    *test_platform_register(0x40013008) = 2;
    assert(slate::start_audio_session(producer));
    assert(slate_audio_ring_occupancy() == SLATE_AUDIO_REFILL_FRAMES);
    dma_block();
    assert(slate_audio_ring_occupancy() == SLATE_AUDIO_REFILL_FRAMES - SLATE_AUDIO_BLOCK_FRAMES);
    assert(!slate::start_audio_session(producer));
    stop_audio();
    assert(slate_platform_audio_service_stop() == SLATE_AUDIO_STOPPED);
}

SLATE_TEST(foreground_audio) {
    *test_platform_register(word_stream) = 0;
    assert(slate_platform_audio_init());
    slate::AudioProducer producer{};
    slate::initialize_audio_producer(producer);
    slate::DiagnosticControls controls{};
    const auto refill = [&] {
        if (!controls.audio_paused(now_us)) slate::refill_audio(producer);
    };
    refill();
    assert(slate_platform_audio_start());
    uint32_t overruns = 0;
    for (uint32_t slice = 0; slice < 20; ++slice) {
        slate::service_slice(overruns, refill, [&] {
            assert(slate_audio_ring_occupancy() == SLATE_AUDIO_REFILL_FRAMES);
            dma_block();
            now_us += SLATE_SERVICE_SLICE_LIMIT_US;
        });
    }
    slate_audio_counters counters{};
    slate_platform_audio_counters(&counters);
    assert(counters.underrun_frames == 0 && overruns == 0);
    controls.accept_diagnostic_operation(slate::DiagnosticOperation::pause_audio, now_us);
    for (uint32_t slice = 0; slice < 4; ++slice) slate::service_slice(overruns, refill, dma_block);
    slate_platform_audio_counters(&counters);
    assert(counters.underrun_frames == 4 * SLATE_AUDIO_BLOCK_FRAMES && counters.underrun_episodes == 1);
    now_us += slate::diagnostic_audio_pause_us;
    slate::service_slice(overruns, refill, dma_block);
    slate_platform_audio_counters(&counters);
    assert(counters.underrun_frames == 4 * SLATE_AUDIO_BLOCK_FRAMES && counters.underrun_episodes == 1 &&
           !controls.audio_paused(now_us));
    slate::service_slice(overruns, refill, [&] { now_us += SLATE_SERVICE_SLICE_LIMIT_US + 1; });
    assert(overruns == 1);
    stop_audio();
}

SLATE_TEST(din_interrupts) {
    slate_midi_capture_init();
    slate_platform_din_init();
    assert(*test_platform_register(0x40004808) == 1344);
    assert(*test_platform_register(0x4000480C) == 0x212C);
    assert(*test_platform_register(0x40004814) == 1);
    assert((*test_platform_register(0x40020400) & 0xC00000) == 0x800000);
    assert((*test_platform_register(0x40020400) & 0x300000) == 0x200000);
    assert((*test_platform_register(0x40020424) & 0xF000) == 0x7000);
    assert(*test_platform_register(0xE000E104) == 0x80);
    assert((*test_platform_register(0x40020424) & 0xFF00) == 0x7700);
    assert((*test_platform_register(0xE000E424) & 0xFF000000) == 0x10000000);
    slate::MidiService midi{};
    slate::initialize_midi(midi);
    *test_platform_register(0x40004800) = 0xC0;
    begin_trace();
    assert(slate_platform_din_tx_byte(0xF0));
    finish_access();
    assert(accesses.size() == 2);
    assert(accesses[0].address == 0x40004800 && accesses[0].value == 0xC0);
    assert(accesses[1].address == 0x40004804 && accesses[1].value == 0xF0);
    *test_platform_register(0x40004800) = 0x80;
    assert(!slate_platform_din_tx_complete());
    *test_platform_register(0x40004800) = 0;
    begin_trace();
    assert(!slate_platform_din_tx_byte(0xF7));
    finish_access();
    assert(accesses.size() == 1 && accesses[0].address == 0x40004800);
    assert(!slate_platform_din_tx_complete());
    *test_platform_register(0x40004800) = 0xC0;
    assert(slate_platform_din_tx_complete());
    const auto full_duplex = [&](uint8_t input, uint8_t output) {
        *test_platform_register(0x40004800) = 0xA0;
        *test_platform_register(0x40004804) = input;
        USART3_IRQHandler();
        assert(slate_platform_din_tx_byte(output));
        slate::service_midi(midi, now_us);
        slate::service_midi(midi, now_us);
    };
    full_duplex(0x90, 0xF0);
    full_duplex(60, 1);
    full_duplex(100, 2);
    slate_midi_event event{};
    assert(slate::test::pop_at_input_boundary(midi, event));
    assert(event.kind == 0x90 && event.channel == 0 && event.payload == (60 | (100 << 7)));
    const auto receive = [&](uint32_t status, uint8_t byte) {
        *test_platform_register(0x40004800) = status;
        *test_platform_register(0x40004804) = byte;
        USART3_IRQHandler();
        slate::service_midi(midi, now_us);
        slate::service_midi(midi, now_us);
    };
    receive(0, 0x90);
    assert(!slate::test::pop_at_input_boundary(midi, event));
    for (uint32_t error : {1u, 2u, 4u, 8u}) {
        receive(0x20, 0x90); receive(0x20, 60);
        receive(0x20 | error, 100);
        slate::MidiInputBoundary input_boundary{};
        assert(slate::begin_midi_input_boundary(midi, input_boundary));
        uint32_t generation = 0;
        assert(slate::pending_midi_recovery(midi, input_boundary,
                                            SLATE_MIDI_DIN, generation) && generation != 0);
        assert(!slate::test::pop_at_input_boundary(midi, event));
        assert(slate::acknowledge_midi_recovery(midi, input_boundary,
                                                SLATE_MIDI_DIN, generation));
        receive(0x20, 100);
        assert(!slate::test::pop_at_input_boundary(midi, event));
        const uint32_t captured = ++now_us;
        receive(0x20, 0x91); receive(0x20, 61); receive(0x20, 100);
        assert(slate::test::pop_at_input_boundary(midi, event));
        assert(event.kind == 0x90 && event.channel == 1 && event.capture_us == captured);
    }
    slate_midi_capture_diagnostics diagnostics{};
    slate_midi_capture_status(SLATE_MIDI_DIN, &diagnostics);
    assert(diagnostics.faults == 4 && diagnostics.generation == 5);
}

// One audio driver session: restarts at each block, underrun counters and fault hold.
SLATE_TEST(audio_restart_underrun_and_fault_hold) {
    for (uint32_t stop_block = 0; stop_block < 3; ++stop_block) {
        assert(slate_platform_audio_init());
        assert(!slate_platform_audio_start());
        prefill();
        assert(slate_platform_audio_start());
        assert(!slate_platform_audio_init());
        for (uint32_t block = 0; block < stop_block; ++block) dma_block();
        stop_audio();
        assert(slate_platform_audio_service_stop() == SLATE_AUDIO_STOPPED);
        assert((*test_platform_register(0x40020818) & (1u << 12)) != 0);
        assert(slate_audio_ring_occupancy() == 0);
    }
    slate_audio_counters counters{};
    slate_platform_audio_counters(&counters);
    const slate_audio_counters entering = counters;
    prefill();
    assert(slate_platform_audio_start());
    for (uint32_t block = 0; block < 2; ++block) dma_block();
    slate_platform_audio_counters(&counters);
    assert(counters.underrun_frames - entering.underrun_frames == SLATE_AUDIO_BLOCK_FRAMES &&
           counters.underrun_episodes - entering.underrun_episodes == 1);
    stop_audio();
    assert(slate_platform_audio_service_stop() == SLATE_AUDIO_STOPPED);
    prefill();
    assert(slate_platform_audio_start());
    slate_audio_counters resumed_counters{};
    slate_platform_audio_counters(&resumed_counters);
    assert(resumed_counters.underrun_frames == counters.underrun_frames &&
           resumed_counters.underrun_episodes == counters.underrun_episodes &&
           resumed_counters.output_faults == counters.output_faults);
    stop_audio();
    assert(slate_platform_audio_service_stop() == SLATE_AUDIO_STOPPED);
    assert(slate_platform_audio_init());
    prefill();
    assert(slate_platform_audio_start());
    for (uint32_t block = 0; block < 2; ++block) dma_block();
    slate_platform_audio_counters(&counters);
    assert(counters.underrun_frames == SLATE_AUDIO_BLOCK_FRAMES && counters.underrun_episodes == 1);
    prefill();
    dma_block();
    assert(slate_audio_ring_occupancy() == SLATE_AUDIO_REFILL_FRAMES - SLATE_AUDIO_BLOCK_FRAMES);
    *test_platform_register(0x40013008) = 0x42;
    dma_block();
    assert(slate_platform_audio_state() == SLATE_AUDIO_FAULT_HELD);
    slate_platform_audio_counters(&counters);
    assert(counters.output_faults == 1);
    slate_platform_audio_request_stop();
    assert(slate_platform_audio_service_stop() == SLATE_AUDIO_FAULT_HELD);
    *test_platform_register(0x40013008) = 2;
    assert(slate_platform_audio_init());
    prefill();
    assert(slate_platform_audio_start());
    slate_platform_audio_request_stop();
    now_us += 10000;
    assert(slate_platform_audio_service_stop() == SLATE_AUDIO_FAULT_HELD);
}

SLATE_TEST(display_addressing) {
    assert(slate_platform_display_init());
    const uint8_t row_commands[] = {0x80, 0xC0, 0x94, 0xD4};
    for (uint32_t row = 0; row < SLATE_DISPLAY_ROWS; ++row) {
        for (uint32_t column : {0u, 19u}) {
            now_us += 50;
            begin_trace();
            assert(slate_platform_display_cursor(row * SLATE_DISPLAY_COLUMNS + column, now_us) == 1);
            finish_access();
            uint32_t pins = 0;
            uint32_t byte = 0;
            uint32_t nibbles = 0;
            for (const auto& access : accesses) {
                if (access.address != 0x40020018) continue;
                pins = (pins | (access.value & 0xFFFF)) & ~(access.value >> 16);
                if (access.value == 2) {
                    assert((pins & 1) == 0);
                    byte = (byte << 4) | ((pins >> 2) & 15);
                    ++nibbles;
                }
            }
            assert(nibbles == 2 && byte == row_commands[row] + column);
        }
    }
    tracing = false;
}

SLATE_TEST(display_cursor_timing_and_frame_service) {
    now_us += 50;
    const uint32_t ready = now_us;
    assert(slate_platform_display_cursor(80, ready) == -1);
    assert(slate_platform_display_cursor(0, ready) == 1);
    assert(now_us - ready == 4);
    assert(slate_platform_display_byte('A', 1, now_us) == 0);
    now_us += 50;
    assert(slate_platform_display_byte('A', 1, now_us) == 1);
    now_us += 50;
    fail_wait = true;
    assert(slate_platform_display_byte('A', 1, now_us) == -1);
    fail_wait = false;
    assert(slate_platform_display_init());
    slate::DisplayService display{};
    slate::initialize_display_service(display);
    char desired[80];
    std::memset(desired, 'a', sizeof(desired));
    assert(!slate::set_display_frame(display, desired, 79));
    assert(slate::set_display_frame(display, desired, 80));
    begin_trace();
    for (uint32_t step = 0; step < 400; ++step) {
        const uint32_t before = now_us;
        assert(slate::service_display(display, now_us));
        assert(now_us - before <= 4);
        now_us += 50;
        if (step == 100) { desired[0] = 'z'; assert(slate::set_display_frame(display, desired, 80)); }
    }
    display_glyph_upload(display_transfers());
    assert(display_nibble_pulses() >= 4 * (slate::display_cells + 1));
    begin_trace();
    assert(slate::set_display_frame(display, desired, sizeof(desired)));
    assert(slate::service_display(display, now_us));
    assert(display_nibble_pulses() == 0);
    desired[0] = 'q';
    assert(slate::set_display_frame(display, desired, sizeof(desired)));
    for (uint32_t step = 0; step < 3; ++step) {
        now_us += 50;
        assert(slate::service_display(display, now_us));
    }
    assert(display_nibble_pulses() == 4);
    tracing = false;
    display_recovery(display);
}

SLATE_TEST(display_graph_cells) {
    constexpr char bar = 5, full = 8;
    char frame[slate::display_cells];
    std::memset(frame, ' ', sizeof(frame));
    frame[0] = bar;
    frame[1] = full;
    slate::DisplayService display{};
    slate::initialize_display_service(display);
    assert(slate_platform_display_init());
    assert(slate::set_display_frame(display, frame, sizeof(frame)));
    begin_trace();
    for (uint32_t step = 0; step < 400; ++step) {
        assert(slate::service_display(display, now_us));
        now_us += 50;
    }
    const auto transfers = display_transfers();
    tracing = false;
    constexpr uint32_t after_glyphs = 8 * 9;
    assert(transfers[after_glyphs + 1].data && transfers[after_glyphs + 1].byte == bar);
    assert(!transfers[after_glyphs + 2].data && transfers[after_glyphs + 2].byte == 0x81);
    assert(transfers[after_glyphs + 3].data && transfers[after_glyphs + 3].byte == 0);
}

SLATE_TEST(panel_serial_sample) {
    slate_platform_panel_init();
    (void)test_platform_register(0x40020010);
    for (uint32_t bits : {0u, 0xFFFFu, 0xA695u}) {
        panel_serial_bits = bits;
        panel_serial_reads = 0;
        sampling_panel = true;
        begin_trace();
        slate_runtime_panel_sample actual{};
        assert(slate_platform_runtime_panel_sample(&actual));
        finish_access();
        sampling_panel = false;
        assert(panel_serial_reads == 16 && accesses.size() == 50);
        assert(accesses[0].address == 0x40020018 && accesses[0].value == 0x400000);
        assert(accesses[1].address == 0x40020018 && accesses[1].value == 0x40);
        for (uint32_t bit = 0; bit < 16; ++bit) {
            const uint32_t index = 2 + bit * 3;
            assert(accesses[index].address == 0x40020018 && accesses[index].value == 0x1000000);
            assert(accesses[index + 1].address == 0x40020010);
            assert(accesses[index + 2].address == 0x40020018 && accesses[index + 2].value == 0x100);
        }
        slate_runtime_panel_sample expected{};
        slate_panel_decode_bits(bits, &expected);
        assert(actual.buttons == expected.buttons);
        for (uint32_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder)
            assert(actual.encoders[encoder] == expected.encoders[encoder]);
        tracing = false;
    }
}

SLATE_TEST(panel_mapping) {
    static_assert(sizeof(slate_panel_event) == 8);
    static_assert(offsetof(slate_panel_event, capture_us) == 0);
    static_assert(offsetof(slate_panel_event, kind) == 4);
    static_assert(offsetof(slate_panel_event, control) == 5);
    static_assert(offsetof(slate_panel_event, value) == 6);
    static_assert(offsetof(slate_panel_event, flags) == 7);
    const uint8_t button_bits[] = {8, 15, 9, 14, 10, 4, 3, 5};
    const uint8_t encoder_bits[][2] = {{13, 11}, {12, 0}, {7, 1}, {6, 2}};
    slate_runtime_panel_sample sample{};
    for (uint32_t button = 0; button < SLATE_PANEL_BUTTONS; ++button) {
        slate_panel_decode_bits(0xFFFFu ^ (1u << button_bits[button]), &sample);
        assert(sample.buttons == (1u << button));
        for (auto phase : sample.encoders) assert(phase == 3);
    }
    for (uint32_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
        for (uint32_t phase = 0; phase < 4; ++phase) {
            uint32_t bits = 0xFFFFu & ~((1u << encoder_bits[encoder][0]) | (1u << encoder_bits[encoder][1]));
            bits |= (phase & 1) << encoder_bits[encoder][0];
            bits |= ((phase >> 1) & 1) << encoder_bits[encoder][1];
            slate_panel_decode_bits(bits, &sample);
            assert(sample.buttons == 0);
            for (uint32_t other = 0; other < SLATE_PANEL_ENCODERS; ++other)
                assert(sample.encoders[other] == (other == encoder ? phase : 3));
        }
        slate_panel_decode_bits(0xFFFF, &sample);
        slate::PanelService panel{};
        slate::initialize_panel(panel, sample, 0);
        slate_panel_event event{};
        for (uint8_t phase : {1, 3}) { // Bounce returns without a detent.
            sample.encoders[encoder] = phase;
            slate::normalize_panel(panel, sample, 100);
        }
        assert(!slate::pop_panel_event(panel, event));
        for (int8_t direction : {1, -1}) {
            const uint8_t forward[] = {1, 0, 2, 3};
            const uint8_t reverse[] = {2, 0, 1, 3};
            const uint8_t* phases = direction == 1 ? forward : reverse;
            for (uint32_t step = 0; step < 4; ++step) {
                sample.encoders[encoder] = phases[step];
                slate::normalize_panel(panel, sample, 1000 + step);
            }
            assert(slate::pop_panel_event(panel, event));
            assert(event.kind == SLATE_PANEL_ENCODER_DELTA && event.control == encoder && event.value == direction);
            assert(event.capture_us == 1003 && event.flags == SLATE_PANEL_PHYSICAL_DETENT);
            assert(!slate::pop_panel_event(panel, event));
        }
    }
    slate_panel_decode_bits(0xFFFF, &sample);
    slate::PanelService panel{};
    slate::initialize_panel(panel, sample, 0);
    slate_panel_event event{};
    for (uint32_t button = 0; button < SLATE_PANEL_BUTTONS; ++button) {
        for (uint8_t pressed : {1, 0}) {
            const uint8_t previous = sample.buttons;
            const uint8_t changed = static_cast<uint8_t>(previous ^ (1u << button));
            sample.buttons = changed; slate::normalize_panel(panel, sample, 100);
            sample.buttons = previous; slate::normalize_panel(panel, sample, 200);
            sample.buttons = changed; slate::normalize_panel(panel, sample, 300);
            slate::normalize_panel(panel, sample, 10299);
            assert(!slate::pop_panel_event(panel, event));
            slate::normalize_panel(panel, sample, 10300);
            assert(slate::pop_panel_event(panel, event));
            assert(event.kind == SLATE_PANEL_BUTTON_EDGE && event.control == button && event.value == pressed);
            assert(event.capture_us == 10300 && event.flags == 0);
        }
    }
}

SLATE_TEST(panel_loss_reconciliation) {
    slate_runtime_panel_sample sample{};
    for (auto& phase : sample.encoders) phase = 3;
    slate::PanelService panel{};
    slate::initialize_panel(panel, sample, 0);

    sample.buttons = static_cast<uint8_t>(UINT32_C(1) << SLATE_CONTROL_MENU);
    slate::normalize_panel(panel, sample, 100);
    slate::normalize_panel(panel, sample, 10100);
    slate_panel_event event{};
    assert(slate::pop_panel_event(panel, event));
    assert(event.control == SLATE_CONTROL_MENU && event.value == SLATE_PANEL_PRESSED);

    sample.buttons |= static_cast<uint8_t>(UINT32_C(1) << SLATE_CONTROL_PUSH);
    slate::normalize_panel(panel, sample, 20000);
    slate::normalize_panel(panel, sample, 30000);
    constexpr uint8_t forward[] = {1, 0, 2, 3};
    for (uint32_t detent = 0; detent < SLATE_PANEL_EVENT_CAPACITY; ++detent)
        for (uint8_t phase : forward) {
            sample.encoders[0] = phase;
            slate::normalize_panel(panel, sample, 30001 + detent * 4 + phase);
        }

    // Record a raw button press and the first edge of a turn before acknowledging loss.
    sample.buttons |= static_cast<uint8_t>(UINT32_C(1) << SLATE_CONTROL_SOUND);
    sample.encoders[0] = forward[0];
    slate::normalize_panel(panel, sample, 31000);
    assert(slate::panel_service_metrics(panel).loss == 1);
    const slate_panel_event submitted{31000, SLATE_PANEL_ENCODER_DELTA, 1, -2, 0};
    assert(!slate::submit_panel_event(panel, submitted));
    assert(slate::acknowledge_panel_loss(panel));
    assert(slate::submit_panel_event(panel, submitted));
    assert(slate::pop_panel_event(panel, event) && event.control == 1 && event.value == -2 && event.flags == 0);
    assert(!slate::acknowledge_panel_loss(panel));
    for (uint32_t index = 1; index < sizeof(forward); ++index) {
        sample.encoders[0] = forward[index];
        slate::normalize_panel(panel, sample, 41000 + index);
    }
    assert(!slate::pop_panel_event(panel, event));

    sample.buttons = 0;
    slate::normalize_panel(panel, sample, 42000);
    slate::normalize_panel(panel, sample, 52000);
    uint32_t releases = 0;
    while (slate::pop_panel_event(panel, event)) {
        assert(event.kind == SLATE_PANEL_BUTTON_EDGE && event.value == SLATE_PANEL_RELEASED);
        ++releases;
    }
    assert(releases == 3);

    sample.buttons = static_cast<uint8_t>(UINT32_C(1) << SLATE_CONTROL_PUSH);
    slate::normalize_panel(panel, sample, 53000);
    slate::normalize_panel(panel, sample, 63000);
    assert(slate::pop_panel_event(panel, event));
    assert(event.control == SLATE_CONTROL_PUSH && event.value == SLATE_PANEL_PRESSED);
}

SLATE_TEST(panel_decode_normalize_and_loss) {
    slate_runtime_panel_sample sample{};
    slate_panel_decode_bits(0xFFFF, &sample);
    assert(sample.buttons == 0);
    for (auto encoder : sample.encoders) assert(encoder == 3);
    slate::PanelService panel{};
    slate::initialize_panel(panel, sample, UINT32_MAX - 1000);
    sample.buttons = 0xFF;
    slate::normalize_panel(panel, sample, UINT32_MAX - 500);
    slate::normalize_panel(panel, sample, 10000);
    slate_panel_event event{};
    for (uint32_t button = 0; button < 8; ++button) {
        assert(slate::pop_panel_event(panel, event));
        assert(event.kind == 0 && event.control == button && event.value == 1);
    }
    for (uint8_t phase : {1, 0, 2, 3}) {
        sample.encoders[0] = phase;
        slate::normalize_panel(panel, sample, 11000);
    }
    assert(slate::pop_panel_event(panel, event));
    assert(event.kind == 1 && event.control == 0 && event.value == 1);
    sample.encoders[0] = 0;
    slate::normalize_panel(panel, sample, 12000);
    assert(slate::panel_service_metrics(panel).invalid_transitions == 1);
    for (uint32_t repeat = 0; repeat < 40; ++repeat) {
        for (uint8_t phase : {1, 3, 2, 0}) {
            sample.encoders[0] = phase;
            slate::normalize_panel(panel, sample, 13000);
        }
    }
    auto panel_metrics = slate::panel_service_metrics(panel);
    assert(panel_metrics.loss == 1 && !slate::pop_panel_event(panel, event));
    assert(slate::acknowledge_panel_loss(panel));
    assert(!slate::acknowledge_panel_loss(panel) && !slate::pop_panel_event(panel, event));
}
