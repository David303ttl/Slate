/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_STATUS_DISPLAY_H
#define SLATE_STATUS_DISPLAY_H

#include <stdint.h>

#include "display_geometry.h"
#include "instrument_limits.h"
#include "midi_port.h"
#include "audio_output.h"
#include "midi_capture.h"
#include "usb_device.h"
#if defined(SLATE_TIMING)
#include "output_safety.h"
#include "midi_transmit.h"
#endif

namespace slate {
struct ApplicationStatus {
    char cells[SLATE_DISPLAY_COLUMNS * SLATE_DISPLAY_ROWS];
};
using AudioStatus = slate_audio_counters;
using MidiCaptureStatus = slate_midi_capture_diagnostics;
using UsbStatus = slate_usb_diagnostics;
struct MidiPortStatus {
    MidiCaptureStatus capture;
    uint32_t accepted;
    uint32_t loss;
    uint32_t malformed;
    uint32_t high_water;
};
struct TimbreRuntimeStatus {
    uint32_t engine;
    uint32_t members;
    uint32_t held;
    uint32_t selected_key;
    uint32_t rejections;
    uint32_t control_generation;
    uint32_t input_loss;
    uint32_t state_word;
    uint32_t event_word;
};
#if defined(SLATE_TIMING)
struct WorkloadRuntimeStatus {
    uint32_t requested_selector;
    uint32_t staged_timbre_mask;
    uint32_t exact_active_values_match_mask;
    uint32_t receive_channel_match_mask;
    uint32_t failure_code;
    uint64_t generation[voice_allocation_timbre_count];
};
struct MidiEditPortStatus {
    uint32_t completed;
    uint32_t published;
    uint32_t max_publish_us;
    uint32_t performance_completed;
    uint32_t performance_max_accept_us;
};
#endif
struct RuntimeStatus {
    AudioStatus audio;
    MidiPortStatus midi[SLATE_MIDI_PORT_COUNT];
    TimbreRuntimeStatus timbre_a;
    TimbreRuntimeStatus timbre_b;
    uint32_t rejection_pair;
    uint32_t midi_protected_high_water;
    UsbStatus usb;
    uint32_t panel_loss;
    uint32_t panel_invalid;
    uint32_t storage_status, storage_epoch, storage_entries;
    uint32_t encoder_events;
    uint32_t button_events;
    uint32_t foreground_overruns;
    uint32_t producer_deadline_misses;
    bool timing_available;
#if defined(SLATE_TIMING)
    uint32_t stack_high_water_bytes;
    OutputSafetyCounters output_safety;
    uint32_t filter_state_resets;
    WorkloadRuntimeStatus workload;
    MidiEditPortStatus midi_edits[SLATE_MIDI_PORT_COUNT];
    MidiTransmit::Metrics midi_tx[SLATE_MIDI_PORT_COUNT];
    uint32_t midi_edit_queue_high_water;
    uint32_t midi_edit_overflow;
    uint32_t midi_performance_edit_queue_high_water;
    uint32_t midi_performance_edit_overflow;
    uint32_t midi_performance_edit_pending;
#endif
};

bool initialize_application_status(ApplicationStatus& status);
struct AudioLoad;
void set_audio_load_status(ApplicationStatus& status, const AudioLoad& load);
}

#endif
