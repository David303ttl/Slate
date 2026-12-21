/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "audio_output.h"
#include "audio_test_support.h"
#include "audio_producer.h"
#include "usb_audio_stream.h"
#include "cycle_statistics.h"
#include <cassert>
#include <cstdint>
#include <thread>
#include <initializer_list>
#include "timing.h"
// Faked clocks and producer callback count; reset before every test.
struct AudioFakes {
    uint32_t now_us = 0;
    uint32_t cycle_counter = 0;
    uint32_t prepared_blocks = 0;
};
static AudioFakes fake;
static void reset_fakes() { fake = AudioFakes{}; }
static const bool fakes_setup = slate::test::set_host_test_setup(reset_fakes);
extern "C" uint32_t slate_platform_cycles_now(void) { return fake.cycle_counter; }
#if defined(SLATE_TIMING)
extern "C" uint32_t slate_platform_interrupt_save(void) { return 0; }
extern "C" void slate_platform_interrupt_restore(uint32_t) {}
#endif
extern "C" uint32_t slate_platform_time_us(void) { return fake.now_us++; }
extern "C" int slate_platform_audio_init(void) { return 0; }
extern "C" int slate_platform_audio_start(void) { return 0; }
static void prepare_block(void*, slate_audio_frame* frames, uint16_t count, bool& silent) {
    silent = false;
    ++fake.prepared_blocks;
    for (uint16_t frame = 0; frame < count; ++frame)
        frames[frame] = {SLATE_AUDIO_CODE_MAX, 0};
}
struct LoadFixture {
    uint32_t cycles;
    bool fill_ring;
};
static void render_load(void* context, slate_audio_frame* frames, uint16_t, bool& silent) {
    const auto& fixture = *static_cast<const LoadFixture*>(context);
    fake.cycle_counter += fixture.cycles;
    slate_audio_fill_silence(frames);
    silent = true;
    if (fixture.fill_ring)
        while (slate_audio_publish_silence()) {}
}
SLATE_TEST(audio_load_tracks_published_blocks) {
    using namespace slate;
    AudioProducer producer{};
    LoadFixture fixture{96000, false};
    initialize_audio_producer(producer);
    connect_audio_block(producer, &fixture, render_load);
    const auto produce = [&] {
        slate_audio_ring_reset(0);
        return produce_audio_block(producer);
    };
    const auto readings = [&] { return audio_producer_metrics(producer).load; };

    assert(produce() && !readings().available && !readings().sampled);
    initialize_audio_load(producer, true);
    reset_audio_load_peak(producer);
    assert(readings().available && !readings().sampled);
    fake.cycle_counter = UINT32_MAX - 100;
    assert(produce());
    assert(readings().sampled && readings().current_cycles == 96000 && readings().worst_cycles == 96000);
    fixture.cycles = 64000;
    assert(produce());
    assert(readings().current_cycles == 64000 && readings().worst_cycles == 96000);

#if defined(SLATE_TIMING)
    CycleStatistics before[SLATE_TIMING_SCOPE_COUNT]{};
    timing_snapshot(before);
#endif
    reset_audio_load_peak(producer);
    assert(readings().current_cycles == 64000 && readings().worst_cycles == 64000);
#if defined(SLATE_TIMING)
    CycleStatistics after[SLATE_TIMING_SCOPE_COUNT]{};
    timing_snapshot(after);
    assert(before[SLATE_TIMING_PRODUCER].maximum == 96000);
    assert(after[SLATE_TIMING_PRODUCER].maximum == before[SLATE_TIMING_PRODUCER].maximum);
    assert(after[SLATE_TIMING_PRODUCER].samples == before[SLATE_TIMING_PRODUCER].samples);
#endif
    fixture = {130000, true};
    assert(!produce() && readings().current_cycles == 64000 && readings().worst_cycles == 64000);
    fixture.fill_ring = false;
    assert(produce() && readings().current_cycles == 130000 && readings().worst_cycles == 130000);
    slate_audio_ring_reset(0);
}
SLATE_TEST(usb_audio_publication) {
    constexpr uint32_t preroll_blocks = 4;
    uint32_t packet[SLATE_USB_AUDIO_PACKET_FRAMES];
    for (uint32_t offset = 1; offset <= 3; ++offset) {
        slate_usb_audio_buffer_enable(1);
        slate_audio_frame steady[SLATE_AUDIO_BLOCK_FRAMES];
        for (auto& frame : steady) frame = {SLATE_AUDIO_SILENCE - offset, SLATE_AUDIO_SILENCE + offset};
        for (uint32_t block = 0; block < preroll_blocks; ++block) slate_usb_audio_publish(steady);
        assert(slate_usb_audio_prepare_packet(packet));
        const uint32_t expected = offset == 1 ? 0u : 0x0001ffffu;
        for (auto sample : packet) assert(sample == expected);
    }
    for (uint32_t blocks_per_refill : {1U, 2U, 3U}) {
        for (uint32_t interval : {999U, 1000U, 1001U}) {
            slate_usb_audio_buffer_enable(1);
            uint64_t elapsed_us = 0, rendered = 0;
            slate_audio_frame steady[SLATE_AUDIO_BLOCK_FRAMES];
            for (auto& sample : steady) sample = {SLATE_AUDIO_CODE_MAX, 0};
            const auto before = slate_usb_audio_buffer_stats();
            const uint32_t refill_frames = blocks_per_refill * SLATE_AUDIO_BLOCK_FRAMES;
            for (uint32_t frame = 0; frame < 20000; ++frame) {
                elapsed_us += interval;
                const auto native_frames = elapsed_us * 168 / 3997;
                while (rendered + refill_frames <= native_frames) {
                    for (uint32_t block = 0; block < blocks_per_refill; ++block) slate_usb_audio_publish(steady);
                    rendered += refill_frames;
                }
                const int prepared = slate_usb_audio_prepare_packet(packet);
                if (frame >= 6) {
                    assert(prepared);
                    for (auto sample : packet) assert(sample == 0x80007fff);
                }
            }
            const auto after = slate_usb_audio_buffer_stats();
            assert(after.dropped_frames == before.dropped_frames);
            assert(after.buffered_frames > 0 && after.buffered_frames < 192);
        }
    }
    slate_usb_audio_buffer_enable(1);
    slate_audio_ring_reset(0);
    slate::AudioProducer source{};
    slate::initialize_audio_producer(source);
    slate::connect_audio_block(source, nullptr, prepare_block);
    for (uint32_t i = 0; i < preroll_blocks; ++i) assert(slate::produce_audio_block(source));
    slate_audio_frame consumed{};
    for (uint32_t i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i) assert(test_audio_consume(&consumed));
    slate_audio_ring_close();
    assert(!slate::produce_audio_block(source));
    const auto before = slate_usb_audio_buffer_stats();
    assert(before.buffered_frames == preroll_blocks * SLATE_AUDIO_BLOCK_FRAMES);
    for (uint32_t i = 0; i < 3; ++i) {
        assert(slate_usb_audio_prepare_packet(packet));
        for (auto sample : packet) assert(sample == 0x80007fff);
    }
    const auto after = slate_usb_audio_buffer_stats();
    assert(!slate_usb_audio_prepare_packet(packet));
    assert(slate_usb_audio_buffer_stats().buffered_frames == after.buffered_frames);
    assert(slate_usb_audio_buffer_stats().dropped_frames == after.dropped_frames);
    slate_usb_audio_buffer_enable(1);
    for (uint32_t i = 0; i < preroll_blocks; ++i) {
        slate_audio_frame ramp[SLATE_AUDIO_BLOCK_FRAMES];
        for (uint32_t j = 0; j < SLATE_AUDIO_BLOCK_FRAMES; ++j) {
            const uint32_t offset = (i * SLATE_AUDIO_BLOCK_FRAMES + j) * 1024U;
            ramp[j] = {SLATE_AUDIO_SILENCE + offset, SLATE_AUDIO_SILENCE - offset};
        }
        slate_usb_audio_publish(ramp);
    }
    assert(slate_usb_audio_prepare_packet(packet));
    assert(packet[0] == 0 && packet[1] == 0xff2000e0 && packet[2] == 0xfe4001c0);
    slate_usb_audio_buffer_enable(1);
    slate_audio_frame block[SLATE_AUDIO_BLOCK_FRAMES]{};
    for (auto& frame : block) frame = {SLATE_AUDIO_SILENCE, SLATE_AUDIO_SILENCE + 256};
    for (uint32_t i = 0; i < 9; ++i) slate_usb_audio_publish(block);
    assert(slate_usb_audio_buffer_stats().dropped_frames - after.dropped_frames == SLATE_AUDIO_BLOCK_FRAMES);
    assert(slate_usb_audio_prepare_packet(packet));
    for (auto sample : packet) assert(sample == 0x00400000);
    slate_usb_audio_buffer_enable(0);
    slate_usb_audio_buffer_enable(1);
    assert(!slate_usb_audio_prepare_packet(packet));
    slate_usb_audio_buffer_enable(0);
}
SLATE_TEST(ring_publication_consumption_and_wrap) {
    slate_audio_frame block[SLATE_AUDIO_BLOCK_FRAMES];
    slate_audio_frame frame{};
    for (uint32_t origin : {UINT32_C(0), UINT32_MAX - 15}) {
        slate_audio_ring_reset(origin);
        assert(!test_audio_consume(&frame));
        assert(frame.left == 131071 && frame.right == 131071);
        for (uint32_t index = 0; index < SLATE_AUDIO_BLOCK_FRAMES; ++index) block[index] = {index, UINT32_MAX};
        for (uint32_t count = 0; count < 4; ++count) assert(slate_audio_publish(block));
        assert(slate_audio_ring_occupancy() == 128);
        assert(!slate_audio_publish(block));
        for (uint32_t index = 0; index < 31; ++index) assert(test_audio_consume(&frame));
        assert(!slate_audio_publish(block));
        assert(test_audio_consume(&frame));
        assert(slate_audio_publish(block));
        for (uint32_t index = 0; index < 128; ++index) {
            assert(test_audio_consume(&frame));
            assert(frame.left == index % 32 && frame.right == 262143);
        }
        assert(slate_audio_ring_occupancy() == 0);
        assert(!test_audio_consume(&frame));
        for (uint32_t pass = 0; pass < 2; ++pass) {
            for (uint32_t i = 0; i < SLATE_AUDIO_RING_FRAMES / SLATE_AUDIO_BLOCK_FRAMES + 1; ++i) {
                assert(slate_audio_publish_silence());
                for (uint32_t j = 0; j < SLATE_AUDIO_BLOCK_FRAMES; ++j) {
                    assert(test_audio_consume(&frame));
                    assert(frame.left == SLATE_AUDIO_SILENCE && frame.right == SLATE_AUDIO_SILENCE);
                }
            }
            assert(slate_audio_publish(block));
            for (uint32_t j = 0; j < SLATE_AUDIO_BLOCK_FRAMES; ++j) {
                assert(test_audio_consume(&frame));
                assert(frame.left == j && frame.right == SLATE_AUDIO_CODE_MAX);
            }
        }
        slate_audio_ring_close();
        assert(!slate_audio_publish_silence());
    }
}

SLATE_TEST(dac_word_encoding) {
    slate_audio_frame frame{};
    frame = {131071, 131071};
    assert(slate_audio_encode(&frame, 0) == 0x37FF);
    assert(slate_audio_encode(&frame, 1) == 0x37FF);
    assert(slate_audio_encode(&frame, 2) == 0xB03F);
    assert(slate_audio_encode(&frame, 3) == 0xB03F);
    frame = {0, 262143};
    assert(slate_audio_encode(&frame, 0) == 0x3FFF);
    assert(slate_audio_encode(&frame, 1) == 0x3000);
    assert(slate_audio_encode(&frame, 2) == 0xB03F);
    assert(slate_audio_encode(&frame, 3) == 0xB000);
    uint32_t frame_cycles = 0;
    for (uint32_t phase = 0; phase < SLATE_AUDIO_PHASES; ++phase) frame_cycles += slate_audio_phase_cycles(phase);
    assert(frame_cycles == SLATE_AUDIO_FRAME_CYCLES && frame_cycles == 3997);
    frame = {0x12345, 0x23456};
    uint16_t words[SLATE_AUDIO_PHASES];
    for (uint32_t phase = 0; phase < SLATE_AUDIO_PHASES; ++phase) words[phase] = slate_audio_encode(&frame, phase);
    const auto decoded = test_audio_decode(words);
    assert(decoded.left == frame.left && decoded.right == frame.right);
}

#if defined(SLATE_TIMING)
SLATE_TEST(ring_minimum_and_cycle_statistics) {
    slate_audio_frame frame{};
    slate_audio_frame block[SLATE_AUDIO_BLOCK_FRAMES];
    for (uint32_t index = 0; index < SLATE_AUDIO_BLOCK_FRAMES; ++index) block[index] = {index, UINT32_MAX};
    slate_audio_ring_reset(0);
    assert(slate_audio_ring_minimum() == SLATE_AUDIO_RING_FRAMES);
    assert(slate_audio_publish(block) && slate_audio_publish(block));
    assert(test_audio_consume(&frame));
    assert(slate_audio_ring_minimum() == SLATE_AUDIO_BLOCK_FRAMES);
    while (test_audio_consume(&frame)) {}
    assert(slate_audio_ring_minimum() == 0);
    slate::CycleStatistics statistics{};
    slate::record_cycles(statistics, UINT32_MAX - 4, 5);
    assert(statistics.current == 10 && statistics.maximum == 10 && statistics.samples == 1);
    statistics.samples = UINT32_MAX;
    slate::record_cycles(statistics, 1, 4);
    assert(statistics.current == 3 && statistics.maximum == 10 && statistics.samples == UINT32_MAX);
}
#endif

SLATE_TEST(unconnected_producer_publishes_silence) {
    slate_audio_frame frame{};
    slate_audio_ring_reset(0);
    slate::AudioProducer producer{};
    slate::initialize_audio_producer(producer);
    slate::refill_audio(producer);
    assert(slate_audio_ring_occupancy() == 96);
    assert(slate::produce_audio_block(producer));
    assert(!slate::produce_audio_block(producer));
    while (test_audio_consume(&frame))
        assert(frame.left == SLATE_AUDIO_SILENCE && frame.right == SLATE_AUDIO_SILENCE);
    assert(slate_audio_ring_occupancy() == 0);
}

SLATE_TEST(connected_producer_fills_ring_and_recovers) {
    slate_audio_frame frame{};
    slate_audio_ring_reset(0);
    slate::AudioProducer connected{};
    slate::initialize_audio_producer(connected);
    slate::connect_audio_block(connected, nullptr, prepare_block);
    for (uint32_t block_index = 0; block_index < SLATE_AUDIO_RING_FRAMES / SLATE_AUDIO_BLOCK_FRAMES; ++block_index)
        assert(slate::produce_audio_block(connected));
    assert(fake.prepared_blocks == SLATE_AUDIO_RING_FRAMES / SLATE_AUDIO_BLOCK_FRAMES);
    assert(!slate::produce_audio_block(connected) &&
           fake.prepared_blocks == SLATE_AUDIO_RING_FRAMES / SLATE_AUDIO_BLOCK_FRAMES);
    for (uint32_t index = 0; index < SLATE_AUDIO_RING_FRAMES; ++index) {
        assert(test_audio_consume(&frame));
        assert(frame.left == SLATE_AUDIO_CODE_MAX && frame.right == 0);
    }
    slate_audio_ring_close();
    assert(!slate::produce_audio_block(connected));
    assert(fake.prepared_blocks == SLATE_AUDIO_RING_FRAMES / SLATE_AUDIO_BLOCK_FRAMES + 1);
    slate_audio_ring_reset(0);
    assert(slate::produce_audio_block(connected));
    assert(fake.prepared_blocks == SLATE_AUDIO_RING_FRAMES / SLATE_AUDIO_BLOCK_FRAMES + 2);
    // Disconnect after nonzero output: the fallback must replace stale samples.
    slate_audio_ring_reset(0);
    slate::connect_audio_block(connected, nullptr, nullptr);
    assert(slate::produce_audio_block(connected));
    for (uint32_t index = 0; index < SLATE_AUDIO_BLOCK_FRAMES; ++index) {
        assert(test_audio_consume(&frame));
        assert(frame.left == SLATE_AUDIO_SILENCE && frame.right == SLATE_AUDIO_SILENCE);
    }
    slate::connect_audio_block(connected, nullptr, prepare_block);
}

SLATE_TEST(concurrent_publication_wraps_cursors) {
    slate_audio_frame block[SLATE_AUDIO_BLOCK_FRAMES];
    // Exercise publication and cursor wrap with a simultaneous consumer.
    slate_audio_ring_reset(UINT32_MAX - 63);
    constexpr uint32_t blocks = 20000;
    std::thread consumer([] {
        slate_audio_frame consumed{};
        for (uint32_t sequence = 0; sequence < blocks * 32; ++sequence) {
            while (!test_audio_consume(&consumed)) std::this_thread::yield();
            assert(consumed.left == sequence % 262144);
            assert(consumed.right == 262143 - consumed.left);
        }
    });
    for (uint32_t sequence = 0; sequence < blocks; ++sequence) {
        for (uint32_t index = 0; index < 32; ++index) {
            const uint32_t value = (sequence * 32 + index) % 262144;
            block[index] = {value, 262143 - value};
        }
        while (!slate_audio_publish(block)) std::this_thread::yield();
    }
    consumer.join();
    assert(slate_audio_ring_occupancy() == 0);
}
