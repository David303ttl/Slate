/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_AUDIO_PRODUCER_H
#define SLATE_AUDIO_PRODUCER_H
#include "audio_output.h"
namespace slate {
// True certifies that every retained frame equals slate_audio_silence_frame().
using AudioBlockRenderer = void (*)(void*, slate_audio_frame*, uint16_t, bool& silent);
struct AudioLoad {
    uint32_t current_cycles{};
    uint32_t worst_cycles{};
    bool available{};
    bool sampled{};
};
struct AudioProducerMetrics {
    uint32_t deadline_misses;
    AudioLoad load;
};
class AudioProducer {
public:
    AudioProducer() = default;

private:
    slate_audio_frame block_[SLATE_AUDIO_BLOCK_FRAMES];
    uint32_t deadline_misses_;
    AudioLoad load_;
    void* block_context_{};
    AudioBlockRenderer render_block_{};
    bool buffer_silent_{};

    friend void connect_audio_block(AudioProducer& producer, void* context,
                                    AudioBlockRenderer render);
    friend void initialize_audio_producer(AudioProducer& producer);
    friend void initialize_audio_load(AudioProducer& producer, bool available);
    friend void reset_audio_load_peak(AudioProducer& producer);
    friend bool start_audio_session(AudioProducer& producer);
    friend bool produce_audio_block(AudioProducer& producer);
    friend void refill_audio(AudioProducer& producer);
    friend AudioProducerMetrics audio_producer_metrics(const AudioProducer& producer);
};
void connect_audio_block(AudioProducer& producer, void* context,
                         AudioBlockRenderer render);
void initialize_audio_producer(AudioProducer& producer);
void initialize_audio_load(AudioProducer& producer, bool available);
void reset_audio_load_peak(AudioProducer& producer);
/* Explicit foreground start/recovery, permitted only with output stopped. */
bool start_audio_session(AudioProducer& producer);
bool produce_audio_block(AudioProducer& producer);
void refill_audio(AudioProducer& producer);
AudioProducerMetrics audio_producer_metrics(const AudioProducer& producer);
}
#endif
