/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DIAGNOSTIC_READINGS_H
#define SLATE_DIAGNOSTIC_READINGS_H
#include "status.h"
#include "timing.h"
#include "audio_output.h"
namespace slate {
struct DiagnosticReadings {
    const RuntimeStatus& status;
    uint32_t now_us;
    static constexpr uint32_t block_budget_cycles = SLATE_AUDIO_BLOCK_CYCLES;
    static constexpr uint32_t midi_din = SLATE_MIDI_DIN;
    static constexpr uint32_t midi_usb = SLATE_MIDI_USB;
#if defined(SLATE_TIMING)
    static constexpr uint32_t timing_dac_isr = SLATE_TIMING_DAC_ISR;
    static constexpr uint32_t timing_producer = SLATE_TIMING_PRODUCER;
    static constexpr uint32_t timing_foreground = SLATE_TIMING_FOREGROUND;
    static constexpr uint32_t timing_block_prepare = SLATE_TIMING_BLOCK_PREPARE;
    static constexpr uint32_t timing_event_collection = SLATE_TIMING_EVENT_COLLECTION;
    static constexpr uint32_t timing_event_render = SLATE_TIMING_EVENT_RENDER;
    static constexpr uint32_t timing_output_conversion = SLATE_TIMING_OUTPUT_CONVERSION;
    uint16_t next_pause_transaction{};
    CycleStatistics scopes[SLATE_TIMING_SCOPE_COUNT]{};
#endif
};
}
#endif
