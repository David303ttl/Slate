/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PENDING_DIRECT_INPUT_H
#define SLATE_PENDING_DIRECT_INPUT_H

#include "direct_midi_owner.h"

namespace slate {
class PendingDirectInput {
public:
    void reset() {
        for (auto& valid : transition_valid_) valid = false;
        for (auto& valid : generation_valid_) valid = false;
    }
    bool matches_generation(uint8_t port, uint32_t generation) const {
        return generation_valid_[port] && generations_[port] == generation;
    }
    void defer_generation(uint8_t port, uint32_t generation) {
        generations_[port] = generation;
        generation_valid_[port] = true;
    }
    bool take_generation(uint8_t port, uint32_t& generation) {
        if (!generation_valid_[port]) return false;
        generation = generations_[port];
        generation_valid_[port] = false;
        return true;
    }
    void defer_transition(uint8_t timbre, const DirectInputTransition& transition) {
        transitions_[timbre] = transition;
        transition_valid_[timbre] = true;
    }
    bool empty() const {
        for (const auto valid : transition_valid_)
            if (valid) return false;
        for (const auto valid : generation_valid_)
            if (valid) return false;
        return true;
    }
    void discard_transition(uint8_t timbre) { transition_valid_[timbre] = false; }
    bool take_transition(uint8_t timbre, DirectInputTransition& transition) {
        if (!transition_valid_[timbre]) return false;
        transition = transitions_[timbre];
        discard_transition(timbre);
        return true;
    }
private:
    DirectInputTransition transitions_[direct_midi_timbre_count];
    uint32_t generations_[SLATE_MIDI_PORT_COUNT];
    bool transition_valid_[direct_midi_timbre_count];
    bool generation_valid_[SLATE_MIDI_PORT_COUNT];
};
}
#endif
