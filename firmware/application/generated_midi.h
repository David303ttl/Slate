/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_GENERATED_MIDI_H
#define SLATE_GENERATED_MIDI_H

#include "audio_block_timing.h"
#include "bounded_queue.h"
#include "instrument_limits.h"
#include "shared_transport.h"

namespace slate {
struct GeneratedMessage {
    uint32_t due_us;
    uint16_t group;
    uint8_t bytes[SLATE_MIDI_USB_PAYLOAD_BYTES];
    uint8_t length;
};

class GeneratedMidi {
public:
    static constexpr uint8_t channel_off = SLATE_PARAMETER_MIDI_OUT_CHANNEL_DEFAULT_A;
    static constexpr uint8_t queue_capacity = 64;

    void begin_block(uint64_t first_sample, uint32_t start_us) {
        first_sample_ = first_sample;
        start_us_ = start_us;
    }
    bool set_channel(uint8_t timbre, uint8_t channel);
    uint8_t channel(uint8_t timbre) const { return timbre < voice_allocation_timbre_count ? timbres_[timbre].channel : channel_off; }
    void play(uint8_t timbre, uint8_t key, uint8_t velocity, uint64_t sample);
    void settle(uint8_t timbre, bool held, uint64_t sample);
    void clock(const SharedTransport& transport, uint64_t first_sample, uint64_t end_sample);
    void transport(TransportCommand command, bool was_running, const SharedTransport& transport,
                   uint64_t sample, uint16_t song_position);
    void observe_running(bool running, uint64_t sample);

    bool take(GeneratedMessage& message) { return queue_.try_pop(message); }
    bool consume_loss() {
        const bool lost = lost_;
        lost_ = false;
        return lost;
    }
    uint32_t rejected() const { return rejected_; }

private:
    struct Timbre {
        uint8_t channel;
        uint8_t key;
        bool sounding;
    };
    uint32_t due_us(uint64_t sample) const;
    void push(uint64_t sample, uint16_t group, uint8_t status, uint8_t data, uint8_t value, uint8_t length);
    void note(uint8_t channel, uint8_t key, uint8_t velocity, uint64_t sample);

    BoundedQueue<GeneratedMessage, queue_capacity> queue_{};
    Timbre timbres_[voice_allocation_timbre_count]{};
    uint64_t first_sample_{};
    uint32_t start_us_{};
    uint32_t rejected_{};
    bool running_{};
    bool lost_{};
};
}
#endif
