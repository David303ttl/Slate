/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "saturating_counter.h"
#include "audio_producer.h"
#include "audio_block_timing.h"
#include "cycles.h"
#include "timebase.h"
#include "usb_audio_stream.h"
#include "timing.h"
#if defined(SLATE_TIMING)
#include "timing_profile.h"
#endif
namespace {
constexpr uint32_t block_deadline_us = slate::audio_block_duration_us(SLATE_AUDIO_BLOCK_FRAMES);
}
void slate::initialize_audio_producer(AudioProducer& producer) {
    producer.deadline_misses_ = 0;
}
void slate::initialize_audio_load(AudioProducer& producer, bool available) {
    producer.load_ = {0, 0, available, false};
}
void slate::reset_audio_load_peak(AudioProducer& producer) {
    producer.load_.worst_cycles = producer.load_.current_cycles;
}
void slate::connect_audio_block(AudioProducer& producer, void* context,
                                AudioBlockRenderer render) {
    producer.block_context_ = context;
    producer.render_block_ = render;
}
bool slate::start_audio_session(AudioProducer& producer) {
    if (!slate_platform_audio_init()) return false;
    initialize_audio_producer(producer);
    refill_audio(producer);
    return slate_platform_audio_start() != 0;
}
bool slate::produce_audio_block(AudioProducer& producer) {
    if (slate_audio_ring_occupancy() > SLATE_AUDIO_RING_FRAMES - SLATE_AUDIO_BLOCK_FRAMES) return false;
    const uint32_t start_us = slate_platform_time_us();
    const uint32_t start = slate_platform_cycles_now();
#if defined(SLATE_TIMING)
    timing_block_begin();
#endif
    if (producer.render_block_ != nullptr)
        producer.render_block_(producer.block_context_, producer.block_, SLATE_AUDIO_BLOCK_FRAMES,
                               producer.buffer_silent_);
    else if (!producer.buffer_silent_) {
        slate_audio_fill_silence(producer.block_);
        producer.buffer_silent_ = true;
    }
    const auto published = [&] {
        return producer.buffer_silent_ ? slate_audio_publish_silence() : slate_audio_publish(producer.block_);
    }();
    if (!published) {
#if defined(SLATE_TIMING)
        timing_block_cancel();
#endif
        return false;
    }
    slate_usb_audio_publish(producer.block_);
#if defined(SLATE_TIMING)
    const uint32_t cycles = timing_block_complete(start);
#else
    const uint32_t cycles = slate_platform_cycles_now() - start;
#endif
    if (slate_platform_time_us() - start_us >= block_deadline_us)
        producer.deadline_misses_ = slate_saturating_increment(producer.deadline_misses_);
    auto& load = producer.load_;
    if (load.available) {
        load.current_cycles = cycles;
        if (cycles > load.worst_cycles) load.worst_cycles = cycles;
        load.sampled = true;
    }
    return true;
}
void slate::refill_audio(AudioProducer& producer) {
    if (slate_audio_ring_occupancy() > SLATE_AUDIO_LOW_WATERMARK_FRAMES) return;
    for (uint32_t block = 0; block < SLATE_AUDIO_RING_FRAMES / SLATE_AUDIO_BLOCK_FRAMES; ++block) {
        if (slate_audio_ring_occupancy() >= SLATE_AUDIO_REFILL_FRAMES || !produce_audio_block(producer)) break;
    }
}
slate::AudioProducerMetrics slate::audio_producer_metrics(const AudioProducer& producer) {
    return {producer.deadline_misses_, producer.load_};
}
