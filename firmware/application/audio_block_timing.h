/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_AUDIO_BLOCK_TIMING_H
#define SLATE_AUDIO_BLOCK_TIMING_H
#include "audio_output.h"
#include "clock.h"
#include "midi_service.h"
#include "time_units.h"

namespace slate {
constexpr uint32_t core_cycles_per_microsecond =
    SLATE_CORE_CLOCK_HZ / SLATE_MICROSECONDS_PER_SECOND;
static_assert(SLATE_CORE_CLOCK_HZ % SLATE_MICROSECONDS_PER_SECOND == 0,
              "core clock must express an integer number of cycles per microsecond");
static_assert(static_cast<uint64_t>(SLATE_AUDIO_BLOCK_FRAMES) * SLATE_AUDIO_FRAME_CYCLES +
                  core_cycles_per_microsecond - 1u <= UINT32_MAX,
              "rounded audio block cycles must fit the bounded duration calculation");

constexpr uint32_t audio_block_duration_us(uint16_t frames) {
    const uint32_t duration_cycles = static_cast<uint32_t>(frames) * SLATE_AUDIO_FRAME_CYCLES;
    return (duration_cycles + core_cycles_per_microsecond - 1u) / core_cycles_per_microsecond;
}

struct MidiBlockWindow {
    uint32_t start_us;
    uint32_t duration_us;

    bool admits(uint32_t capture_us) const {
        return static_cast<int32_t>(capture_us - start_us) < static_cast<int32_t>(duration_us);
    }

    uint16_t offset(uint32_t capture_us) const {
        const int32_t elapsed = static_cast<int32_t>(capture_us - start_us);
        if (elapsed <= 0) return 0;
        return static_cast<uint16_t>(static_cast<uint32_t>(elapsed) * core_cycles_per_microsecond /
                                     SLATE_AUDIO_FRAME_CYCLES);
    }

    bool precedes(const slate_midi_event& a, const slate_midi_event& b) const {
        const int32_t a_elapsed = static_cast<int32_t>(a.capture_us - start_us);
        const int32_t b_elapsed = static_cast<int32_t>(b.capture_us - start_us);
        const bool accepted_first = a.acceptance_sequence < b.acceptance_sequence;
        if (a_elapsed == b_elapsed) return accepted_first;
        const bool captured_first = a_elapsed < b_elapsed;
        if (captured_first != accepted_first && admits(a.capture_us) && admits(b.capture_us) &&
            offset(a.capture_us) == offset(b.capture_us)) return accepted_first;
        return captured_first;
    }
};
}
#endif
