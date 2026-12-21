/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "diagnostic_snapshot.h"
#if defined(SLATE_TIMING)
#include <climits>
#include "diagnostic_metadata.h"
#include "diagnostic_readings.h"
#include "diagnostics.h"
#include "timing_profile.h"
#include "preset_storage.h"
#include "production_engines.h"
#include "usb_audio_endpoint.h"
uint32_t slate::capture_diagnostics(DiagnosticSnapshot& snapshot, const RuntimeStatus& status, uint32_t now_us,
                                    DiagnosticOperation operation, uint16_t next_pause_transaction) {
    if (operation == DiagnosticOperation::usb_timing) {
        const auto irq = timing_usb_irq_snapshot();
        snapshot[DiagnosticUsbTimingField::version] = diagnostic_snapshot_version;
        snapshot[DiagnosticUsbTimingField::usb_irq_samples] = irq.samples;
        snapshot[DiagnosticUsbTimingField::usb_irq_current_cycles] = irq.current;
        snapshot[DiagnosticUsbTimingField::usb_irq_maximum_cycles] = irq.maximum;
        snapshot[DiagnosticUsbTimingField::audio_ring_minimum_frames] = slate_audio_ring_minimum();
        const auto& window = timing_profile_window();
        snapshot[DiagnosticUsbTimingField::usb_service_maximum_gap_us] = window.usb_service_maximum_gap_us;
        snapshot[DiagnosticUsbTimingField::host_service_maximum_gap_us] = window.host_service_maximum_gap_us;
        snapshot[DiagnosticUsbTimingField::usb_last_fault] = status.usb.last_fault;
        snapshot[DiagnosticUsbTimingField::sector_workspace_bytes] = preset::storage_sector_workspace_bytes;
        snapshot[DiagnosticUsbTimingField::preset_candidate_bytes] = sizeof(preset::Candidate);
        snapshot[DiagnosticUsbTimingField::control_snapshot_bytes] = ControlPublication::snapshot_workspace_bytes();
        snapshot[DiagnosticUsbTimingField::linear_phrase_bytes] = SequencerRuntime::phrase_workspace_bytes();
        snapshot[DiagnosticUsbTimingField::engine_timbre_bank_bytes] =
            timbre_count * (ProductionEngineSet::timbre_bytes + ProductionEngineSet::staged_bytes);
        const auto audio = slate_usb_audio_status();
        snapshot[DiagnosticUsbTimingField::usb_audio_active] = audio.active;
        snapshot[DiagnosticUsbTimingField::usb_audio_packets] = audio.packets;
        snapshot[DiagnosticUsbTimingField::usb_audio_missed_packets] = audio.missed_packets;
        snapshot[DiagnosticUsbTimingField::usb_audio_silence_frames] = audio.silence_frames;
        snapshot[DiagnosticUsbTimingField::usb_audio_dropped_frames] = audio.dropped_frames;
        snapshot[DiagnosticUsbTimingField::usb_audio_faults] = audio.faults;
        snapshot[DiagnosticUsbTimingField::usb_audio_buffered_frames] = audio.buffered_frames;
        const auto host_irq = timing_host_irq_snapshot();
        snapshot[DiagnosticUsbTimingField::host_irq_samples] = host_irq.samples;
        snapshot[DiagnosticUsbTimingField::host_irq_maximum_cycles] = host_irq.maximum;
        snapshot[DiagnosticUsbTimingField::wavetable_fade_blocks] = window.wavetable_fade_blocks;
        snapshot[DiagnosticUsbTimingField::wavetable_dual_fade_blocks] = window.wavetable_dual_fade_blocks;
        return diagnostic_usb_timing_words;
    }
    if (operation == DiagnosticOperation::workload_status) {
        constexpr uint32_t workload_generation_word_bits = diagnostic_format::word_bytes * CHAR_BIT;
        snapshot[DiagnosticWorkloadField::version] = diagnostic_snapshot_version;
        snapshot[DiagnosticWorkloadField::requested_selector] = status.workload.requested_selector;
        snapshot[DiagnosticWorkloadField::staged_timbre_mask] = status.workload.staged_timbre_mask;
        snapshot[DiagnosticWorkloadField::exact_active_values_match_mask] =
            status.workload.exact_active_values_match_mask;
        snapshot[DiagnosticWorkloadField::receive_channel_match_mask] =
            status.workload.receive_channel_match_mask;
        snapshot[DiagnosticWorkloadField::failure_code] = status.workload.failure_code;
        snapshot[DiagnosticWorkloadField::generation_a_low] =
            static_cast<uint32_t>(status.workload.generation[0]);
        snapshot[DiagnosticWorkloadField::generation_a_high] =
            static_cast<uint32_t>(status.workload.generation[0] >> workload_generation_word_bits);
        snapshot[DiagnosticWorkloadField::generation_b_low] =
            static_cast<uint32_t>(status.workload.generation[1]);
        snapshot[DiagnosticWorkloadField::generation_b_high] =
            static_cast<uint32_t>(status.workload.generation[1] >> workload_generation_word_bits);
        return diagnostic_workload_snapshot_words;
    }
    DiagnosticReadings readings{status, now_us, next_pause_transaction};
    if (operation == DiagnosticOperation::midi_edit_status) {
        for (uint32_t field = 0; field < diagnostic_midi_edit_snapshot_words; ++field)
            snapshot.words[field] = diagnostic_metric(diagnostic_midi_edit_wire_metrics[field], readings);
        return diagnostic_midi_edit_snapshot_words;
    }
    timing_snapshot(readings.scopes);
    const bool phase_snapshot = operation == DiagnosticOperation::phase_snapshot;
    const DiagnosticMetric* metrics = phase_snapshot ? diagnostic_phase_wire_metrics : diagnostic_wire_metrics;
    const uint32_t word_count = phase_snapshot ? diagnostic_phase_snapshot_words : diagnostic_snapshot_words;
    for (uint32_t field = 0; field < word_count; ++field)
        snapshot.words[field] = diagnostic_metric(metrics[field], readings);
    return word_count;
}
#endif
