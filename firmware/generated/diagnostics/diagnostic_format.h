/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/diagnostics/runtime.json. Do not edit. */
#ifndef SLATE_DIAGNOSTIC_FORMAT_H
#define SLATE_DIAGNOSTIC_FORMAT_H
#include <stdint.h>
#include "midi_wire.h"
namespace slate {
namespace diagnostic_format {
constexpr uint32_t start = 240;
constexpr uint32_t end = 247;
constexpr uint32_t prototype_manufacturer = 125;
constexpr uint32_t model = 1;
constexpr uint32_t device = 0;
constexpr uint32_t major = 1;
constexpr uint32_t minor = 0;
constexpr uint32_t command = 49;
constexpr uint32_t reply_bit = 64;
constexpr uint32_t crc_bits = 16;
constexpr uint32_t crc_polynomial = 4129;
constexpr uint32_t crc_initial = 65535;
constexpr uint32_t integer_bytes = 2;
constexpr uint32_t model_offset = 2;
constexpr uint32_t command_offset = 6;
constexpr uint32_t transaction_offset = 7;
constexpr uint32_t sequence_offset = 9;
constexpr uint32_t length_offset = 11;
constexpr uint32_t payload_offset = 13;
constexpr uint32_t max_wire_bytes = 256;
constexpr uint32_t max_payload_bytes = 192;
constexpr uint32_t transfer_timeout_us = 500000;
constexpr uint32_t snapshot_version = 6;
constexpr uint32_t word_bytes = 4;
constexpr uint32_t data_bits = SLATE_MIDI_DATA_BITS;
constexpr uint32_t data_mask = SLATE_MIDI_DATA_MASK;
constexpr uint32_t pack_group_bytes = 7;
constexpr uint32_t crc_high_bit = 32768;
constexpr uint32_t crc_parts = 3;
constexpr uint32_t trailer_bytes = 4;
constexpr uint32_t transaction_limit = 16384;
constexpr uint32_t request_bytes = 19;
constexpr uint32_t profile_request_bytes = 25;
constexpr uint32_t parameter_tag = 1396920369;
constexpr uint32_t parameter_request_payload_bytes = 10;
constexpr uint32_t parameter_timbre_offset = 1;
constexpr uint32_t parameter_parameter_offset = 2;
constexpr uint32_t parameter_value_offset = 6;
constexpr uint32_t parameter_request_bytes = 29;
constexpr uint32_t program_state_tag = 827347536;
constexpr uint32_t program_request_payload_bytes = 2;
constexpr uint32_t program_request_bytes = 20;
constexpr uint32_t program_values_per_page = 37;
constexpr uint32_t tone_tag = 826627924;
constexpr uint32_t msc_tag = 826495821;
constexpr uint32_t msc_max_reads = 2048;
constexpr uint32_t msc_lba_offset = 1;
constexpr uint32_t msc_count_offset = 5;
constexpr uint32_t msc_request_payload_bytes = 9;
constexpr uint32_t msc_request_bytes = 28;
}
enum class DiagnosticOperation : uint8_t { snapshot, pause_audio, pause_midi, phase_snapshot, stop_audio, resume_audio, profile_arm, profile_stop, profile_status, profile_page, workload_neutral, workload_steady, workload_full_open, workload_full_low, workload_alternate, workload_status, parameter_read, parameter_write, midi_edit_status, usb_timing, msc_status, msc_read, fat_browse, fat_read, preset_recall, preset_save, preset_save_alternate, preset_load_a, preset_load_b, preset_capture_a, preset_capture_b, program_state_a, program_state_b, output_tone };
enum class DiagnosticField : uint32_t { version, captured_us, timing_available, block_budget_cycles, dac_current_cycles, dac_maximum_cycles, dac_samples, producer_current_cycles, producer_maximum_cycles, producer_samples, foreground_current_cycles, foreground_maximum_cycles, foreground_samples, underrun_frames, underrun_episodes, audio_faults, producer_deadline_misses, foreground_overruns, encoder_events, button_events, panel_loss, panel_invalid, din_accepted, din_raw_loss, din_io_faults, din_raw_high_water, din_event_loss, din_malformed, din_event_high_water, din_generation, usb_accepted, usb_raw_loss, usb_io_faults, usb_raw_high_water, usb_event_loss, usb_malformed, usb_event_high_water, usb_generation, protected_high_water, usb_faults, dac_sequence, producer_sequence, foreground_sequence, next_pause_transaction, timbre_a_state_word, timbre_a_event_word, timbre_b_state_word, timbre_b_event_word, count };
enum class DiagnosticPhaseField : uint32_t { version, captured_us, timing_available, block_budget_cycles, producer_maximum_cycles, block_prepare_maximum_cycles, event_collection_maximum_cycles, event_render_maximum_cycles, output_conversion_maximum_cycles, next_pause_transaction, stack_high_water_bytes, clipped_samples, non_finite_samples, conversion_saturations, filter_state_resets, count };
enum class DiagnosticWorkloadField : uint32_t { version, requested_selector, staged_timbre_mask, exact_active_values_match_mask, receive_channel_match_mask, failure_code, generation_a_low, generation_a_high, generation_b_low, generation_b_high, count };
constexpr uint32_t diagnostic_snapshot_version = diagnostic_format::snapshot_version;
constexpr uint32_t diagnostic_snapshot_words = static_cast<uint32_t>(DiagnosticField::count);
constexpr uint32_t diagnostic_phase_snapshot_words = static_cast<uint32_t>(DiagnosticPhaseField::count);
constexpr uint32_t diagnostic_workload_snapshot_words = static_cast<uint32_t>(DiagnosticWorkloadField::count);
constexpr uint32_t diagnostic_midi_edit_snapshot_words = 34;
enum class DiagnosticUsbTimingField : uint32_t { version, usb_irq_samples, usb_irq_current_cycles, usb_irq_maximum_cycles, audio_ring_minimum_frames, usb_service_maximum_gap_us, host_service_maximum_gap_us, sector_workspace_bytes, preset_candidate_bytes, control_snapshot_bytes, linear_phrase_bytes, engine_timbre_bank_bytes, usb_audio_active, usb_audio_packets, usb_audio_missed_packets, usb_audio_silence_frames, usb_audio_dropped_frames, usb_audio_faults, usb_audio_buffered_frames, usb_last_fault, host_irq_samples, host_irq_maximum_cycles, wavetable_fade_blocks, wavetable_dual_fade_blocks, count };
constexpr uint32_t diagnostic_usb_timing_words = static_cast<uint32_t>(DiagnosticUsbTimingField::count);
enum class DiagnosticMscField : uint32_t { tag, state, attached, epoch, last_lba, enumeration_us, vendor, product, admission, request, lba, remaining, completed, result, digest, read_us, maximum_read_us, host_irq_samples, host_irq_current_cycles, host_irq_maximum_cycles, controller, fault_phase, port, reset, irq, core_config, phy_config, clock_enable, pin_mode, pin_alternate, pin_input, channel_events, channel_size, fat_state, fat_admission, fat_result, fat_epoch, fat_request, fat_occupied, fat_bytes, fat_digest, fat_elapsed_us, fat_interrupted, program_project, preset_dirty_mask, startup_config, startup_result, startup_elapsed_us, count };
constexpr uint32_t diagnostic_msc_words = static_cast<uint32_t>(DiagnosticMscField::count);
struct DiagnosticMscRequest { uint32_t lba; uint32_t count; };
enum class DiagnosticProgramField : uint32_t { tag, status, project, slot, mask, engine, binding, control_generation, total_count, page, value_count, count };
constexpr uint32_t diagnostic_program_header_words = static_cast<uint32_t>(DiagnosticProgramField::count);
enum class DiagnosticToneField : uint32_t { tag, accepted, left_peak_bits, right_peak_bits, count };
constexpr uint32_t diagnostic_tone_words = static_cast<uint32_t>(DiagnosticToneField::count);
enum class DiagnosticParameterField : uint32_t { tag, result, timbre, parameter, value_bits, generation_low, generation_high, count };
enum class DiagnosticParameterResult : uint32_t { success, busy, invalid };
constexpr uint32_t diagnostic_parameter_words = static_cast<uint32_t>(DiagnosticParameterField::count);
struct DiagnosticParameterRequest { uint32_t timbre; uint32_t parameter; uint32_t value_bits; };
struct DiagnosticParameterReply { uint32_t words[diagnostic_parameter_words]; };
}
#endif
