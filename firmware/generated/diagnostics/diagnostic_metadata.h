/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/diagnostics/runtime.json. Do not edit. */
#ifndef SLATE_DIAGNOSTIC_METADATA_H
#define SLATE_DIAGNOSTIC_METADATA_H
#include "diagnostic_format.h"
namespace slate {
enum class DiagnosticMetric : uint32_t { storage_status, storage_epoch, storage_entries, midi_edit_din_completed, midi_edit_usb_completed, midi_edit_din_published, midi_edit_usb_published, midi_edit_din_max_publish_us, midi_edit_usb_max_publish_us, midi_edit_queue_high_water, midi_edit_overflow, midi_performance_edit_din_completed, midi_performance_edit_usb_completed, midi_performance_edit_din_max_accept_us, midi_performance_edit_usb_max_accept_us, midi_performance_edit_queue_high_water, midi_performance_edit_overflow, midi_performance_edit_pending, midi_tx_din_high_water, midi_tx_din_rejected, midi_tx_din_aborted, midi_tx_din_undeliverable, midi_tx_din_max_gap_us, midi_tx_din_max_arm_us, midi_tx_din_generated_rejected, midi_tx_din_max_generated_late_us, midi_tx_din_generated_late, midi_tx_usb_high_water, midi_tx_usb_rejected, midi_tx_usb_aborted, midi_tx_usb_undeliverable, midi_tx_usb_max_gap_us, midi_tx_usb_max_arm_us, midi_tx_usb_generated_rejected, midi_tx_usb_max_generated_late_us, midi_tx_usb_generated_late, filter_state_resets, version, captured_us, timing_available, block_budget_cycles, underrun_frames, underrun_episodes, audio_faults, protected_high_water, usb_faults, producer_deadline_misses, foreground_overruns, encoder_events, button_events, panel_loss, panel_invalid, dac_current_cycles, dac_maximum_cycles, dac_samples, dac_sequence, producer_current_cycles, producer_maximum_cycles, producer_samples, producer_sequence, block_prepare_maximum_cycles, event_collection_maximum_cycles, event_render_maximum_cycles, output_conversion_maximum_cycles, foreground_current_cycles, foreground_maximum_cycles, foreground_samples, foreground_sequence, din_accepted, din_raw_loss, din_io_faults, din_raw_high_water, din_event_loss, din_malformed, din_event_high_water, din_generation, usb_accepted, usb_raw_loss, usb_io_faults, usb_raw_high_water, usb_event_loss, usb_malformed, usb_event_high_water, usb_generation, usb_setups, usb_in_completions, usb_control_stage, usb_request, usb_value, producer_margin_cycles, next_pause_transaction, timbre_a_engine, timbre_a_members, timbre_a_held, timbre_a_selected_key, timbre_a_state_word, timbre_a_event_word, timbre_b_engine, timbre_b_members, timbre_b_held, timbre_b_selected_key, timbre_b_state_word, timbre_b_event_word, rejection_pair, stack_high_water_bytes, clipped_samples, non_finite_samples, conversion_saturations };
template <typename Readings>
inline uint32_t diagnostic_metric(DiagnosticMetric metric, const Readings& readings) {
 const auto& status = readings.status;
 const uint32_t now_us = readings.now_us;
 const uint32_t block_budget_cycles = Readings::block_budget_cycles;
 using diagnostic_format::snapshot_version;
#if defined(SLATE_TIMING)
 const auto& scopes = readings.scopes;
 const uint32_t observed = scopes[Readings::timing_producer].maximum;
 const uint32_t producer_margin_cycles = observed <= block_budget_cycles ? block_budget_cycles - observed : observed - block_budget_cycles;
#endif
 switch (metric) {
 case DiagnosticMetric::storage_status:
  return status.storage_status;
 case DiagnosticMetric::storage_epoch:
  return status.storage_epoch;
 case DiagnosticMetric::storage_entries:
  return status.storage_entries;
 case DiagnosticMetric::midi_edit_din_completed:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_din].completed;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_edit_usb_completed:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_usb].completed;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_edit_din_published:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_din].published;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_edit_usb_published:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_usb].published;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_edit_din_max_publish_us:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_din].max_publish_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_edit_usb_max_publish_us:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_usb].max_publish_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_edit_queue_high_water:
#if defined(SLATE_TIMING)
  return status.midi_edit_queue_high_water;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_edit_overflow:
#if defined(SLATE_TIMING)
  return status.midi_edit_overflow;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_performance_edit_din_completed:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_din].performance_completed;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_performance_edit_usb_completed:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_usb].performance_completed;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_performance_edit_din_max_accept_us:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_din].performance_max_accept_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_performance_edit_usb_max_accept_us:
#if defined(SLATE_TIMING)
  return status.midi_edits[Readings::midi_usb].performance_max_accept_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_performance_edit_queue_high_water:
#if defined(SLATE_TIMING)
  return status.midi_performance_edit_queue_high_water;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_performance_edit_overflow:
#if defined(SLATE_TIMING)
  return status.midi_performance_edit_overflow;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_performance_edit_pending:
#if defined(SLATE_TIMING)
  return status.midi_performance_edit_pending;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_din_high_water:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_din].high_water;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_din_rejected:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_din].rejected;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_din_aborted:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_din].aborted;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_din_undeliverable:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_din].undeliverable;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_din_max_gap_us:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_din].max_gap_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_din_max_arm_us:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_din].max_arm_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_din_generated_rejected:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_din].generated_rejected;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_din_max_generated_late_us:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_din].max_generated_late_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_din_generated_late:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_din].generated_late;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_usb_high_water:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_usb].high_water;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_usb_rejected:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_usb].rejected;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_usb_aborted:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_usb].aborted;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_usb_undeliverable:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_usb].undeliverable;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_usb_max_gap_us:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_usb].max_gap_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_usb_max_arm_us:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_usb].max_arm_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_usb_generated_rejected:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_usb].generated_rejected;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_usb_max_generated_late_us:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_usb].max_generated_late_us;
#else
  return 0;
#endif
 case DiagnosticMetric::midi_tx_usb_generated_late:
#if defined(SLATE_TIMING)
  return status.midi_tx[Readings::midi_usb].generated_late;
#else
  return 0;
#endif
 case DiagnosticMetric::filter_state_resets:
#if defined(SLATE_TIMING)
  return status.filter_state_resets;
#else
  return 0;
#endif
 case DiagnosticMetric::version:
  return snapshot_version;
 case DiagnosticMetric::captured_us:
  return now_us;
 case DiagnosticMetric::timing_available:
  return status.timing_available;
 case DiagnosticMetric::block_budget_cycles:
  return block_budget_cycles;
 case DiagnosticMetric::underrun_frames:
  return status.audio.underrun_frames;
 case DiagnosticMetric::underrun_episodes:
  return status.audio.underrun_episodes;
 case DiagnosticMetric::audio_faults:
  return status.audio.output_faults;
 case DiagnosticMetric::protected_high_water:
  return status.midi_protected_high_water;
 case DiagnosticMetric::usb_faults:
  return status.usb.faults;
 case DiagnosticMetric::producer_deadline_misses:
  return status.producer_deadline_misses;
 case DiagnosticMetric::foreground_overruns:
  return status.foreground_overruns;
 case DiagnosticMetric::encoder_events:
  return status.encoder_events;
 case DiagnosticMetric::button_events:
  return status.button_events;
 case DiagnosticMetric::panel_loss:
  return status.panel_loss;
 case DiagnosticMetric::panel_invalid:
  return status.panel_invalid;
 case DiagnosticMetric::dac_current_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_dac_isr].current;
#else
  return 0;
#endif
 case DiagnosticMetric::dac_maximum_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_dac_isr].maximum;
#else
  return 0;
#endif
 case DiagnosticMetric::dac_samples:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_dac_isr].samples;
#else
  return 0;
#endif
 case DiagnosticMetric::dac_sequence:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_dac_isr].sequence;
#else
  return 0;
#endif
 case DiagnosticMetric::producer_current_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_producer].current;
#else
  return 0;
#endif
 case DiagnosticMetric::producer_maximum_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_producer].maximum;
#else
  return 0;
#endif
 case DiagnosticMetric::producer_samples:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_producer].samples;
#else
  return 0;
#endif
 case DiagnosticMetric::producer_sequence:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_producer].sequence;
#else
  return 0;
#endif
 case DiagnosticMetric::block_prepare_maximum_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_block_prepare].maximum;
#else
  return 0;
#endif
 case DiagnosticMetric::event_collection_maximum_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_event_collection].maximum;
#else
  return 0;
#endif
 case DiagnosticMetric::event_render_maximum_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_event_render].maximum;
#else
  return 0;
#endif
 case DiagnosticMetric::output_conversion_maximum_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_output_conversion].maximum;
#else
  return 0;
#endif
 case DiagnosticMetric::foreground_current_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_foreground].current;
#else
  return 0;
#endif
 case DiagnosticMetric::foreground_maximum_cycles:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_foreground].maximum;
#else
  return 0;
#endif
 case DiagnosticMetric::foreground_samples:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_foreground].samples;
#else
  return 0;
#endif
 case DiagnosticMetric::foreground_sequence:
#if defined(SLATE_TIMING)
  return scopes[Readings::timing_foreground].sequence;
#else
  return 0;
#endif
 case DiagnosticMetric::din_accepted:
  return status.midi[Readings::midi_din].accepted;
 case DiagnosticMetric::din_raw_loss:
  return status.midi[Readings::midi_din].capture.lost;
 case DiagnosticMetric::din_io_faults:
  return status.midi[Readings::midi_din].capture.faults;
 case DiagnosticMetric::din_raw_high_water:
  return status.midi[Readings::midi_din].capture.high_water;
 case DiagnosticMetric::din_event_loss:
  return status.midi[Readings::midi_din].loss;
 case DiagnosticMetric::din_malformed:
  return status.midi[Readings::midi_din].malformed;
 case DiagnosticMetric::din_event_high_water:
  return status.midi[Readings::midi_din].high_water;
 case DiagnosticMetric::din_generation:
  return status.midi[Readings::midi_din].capture.generation;
 case DiagnosticMetric::usb_accepted:
  return status.midi[Readings::midi_usb].accepted;
 case DiagnosticMetric::usb_raw_loss:
  return status.midi[Readings::midi_usb].capture.lost;
 case DiagnosticMetric::usb_io_faults:
  return status.midi[Readings::midi_usb].capture.faults;
 case DiagnosticMetric::usb_raw_high_water:
  return status.midi[Readings::midi_usb].capture.high_water;
 case DiagnosticMetric::usb_event_loss:
  return status.midi[Readings::midi_usb].loss;
 case DiagnosticMetric::usb_malformed:
  return status.midi[Readings::midi_usb].malformed;
 case DiagnosticMetric::usb_event_high_water:
  return status.midi[Readings::midi_usb].high_water;
 case DiagnosticMetric::usb_generation:
  return status.midi[Readings::midi_usb].capture.generation;
 case DiagnosticMetric::usb_setups:
  return status.usb.setups;
 case DiagnosticMetric::usb_in_completions:
  return status.usb.in_completions;
 case DiagnosticMetric::usb_control_stage:
  return status.usb.control_stage;
 case DiagnosticMetric::usb_request:
  return status.usb.request;
 case DiagnosticMetric::usb_value:
  return status.usb.value;
 case DiagnosticMetric::producer_margin_cycles:
#if defined(SLATE_TIMING)
  return producer_margin_cycles;
#else
  return 0;
#endif
 case DiagnosticMetric::next_pause_transaction:
#if defined(SLATE_TIMING)
  return readings.next_pause_transaction;
#else
  return 0;
#endif
 case DiagnosticMetric::timbre_a_engine:
  return status.timbre_a.engine;
 case DiagnosticMetric::timbre_a_members:
  return status.timbre_a.members;
 case DiagnosticMetric::timbre_a_held:
  return status.timbre_a.held;
 case DiagnosticMetric::timbre_a_selected_key:
  return status.timbre_a.selected_key;
 case DiagnosticMetric::timbre_a_state_word:
  return status.timbre_a.state_word;
 case DiagnosticMetric::timbre_a_event_word:
  return status.timbre_a.event_word;
 case DiagnosticMetric::timbre_b_engine:
  return status.timbre_b.engine;
 case DiagnosticMetric::timbre_b_members:
  return status.timbre_b.members;
 case DiagnosticMetric::timbre_b_held:
  return status.timbre_b.held;
 case DiagnosticMetric::timbre_b_selected_key:
  return status.timbre_b.selected_key;
 case DiagnosticMetric::timbre_b_state_word:
  return status.timbre_b.state_word;
 case DiagnosticMetric::timbre_b_event_word:
  return status.timbre_b.event_word;
 case DiagnosticMetric::rejection_pair:
  return status.rejection_pair;
 case DiagnosticMetric::stack_high_water_bytes:
#if defined(SLATE_TIMING)
  return status.stack_high_water_bytes;
#else
  return 0;
#endif
 case DiagnosticMetric::clipped_samples:
#if defined(SLATE_TIMING)
  return status.output_safety.clipped_samples;
#else
  return 0;
#endif
 case DiagnosticMetric::non_finite_samples:
#if defined(SLATE_TIMING)
  return status.output_safety.non_finite_samples;
#else
  return 0;
#endif
 case DiagnosticMetric::conversion_saturations:
#if defined(SLATE_TIMING)
  return status.output_safety.conversion_saturations;
#else
  return 0;
#endif
 }
 return 0;
}
constexpr DiagnosticMetric diagnostic_wire_metrics[] = { DiagnosticMetric::version, DiagnosticMetric::captured_us, DiagnosticMetric::timing_available, DiagnosticMetric::block_budget_cycles, DiagnosticMetric::dac_current_cycles, DiagnosticMetric::dac_maximum_cycles, DiagnosticMetric::dac_samples, DiagnosticMetric::producer_current_cycles, DiagnosticMetric::producer_maximum_cycles, DiagnosticMetric::producer_samples, DiagnosticMetric::foreground_current_cycles, DiagnosticMetric::foreground_maximum_cycles, DiagnosticMetric::foreground_samples, DiagnosticMetric::underrun_frames, DiagnosticMetric::underrun_episodes, DiagnosticMetric::audio_faults, DiagnosticMetric::producer_deadline_misses, DiagnosticMetric::foreground_overruns, DiagnosticMetric::encoder_events, DiagnosticMetric::button_events, DiagnosticMetric::panel_loss, DiagnosticMetric::panel_invalid, DiagnosticMetric::din_accepted, DiagnosticMetric::din_raw_loss, DiagnosticMetric::din_io_faults, DiagnosticMetric::din_raw_high_water, DiagnosticMetric::din_event_loss, DiagnosticMetric::din_malformed, DiagnosticMetric::din_event_high_water, DiagnosticMetric::din_generation, DiagnosticMetric::usb_accepted, DiagnosticMetric::usb_raw_loss, DiagnosticMetric::usb_io_faults, DiagnosticMetric::usb_raw_high_water, DiagnosticMetric::usb_event_loss, DiagnosticMetric::usb_malformed, DiagnosticMetric::usb_event_high_water, DiagnosticMetric::usb_generation, DiagnosticMetric::protected_high_water, DiagnosticMetric::usb_faults, DiagnosticMetric::dac_sequence, DiagnosticMetric::producer_sequence, DiagnosticMetric::foreground_sequence, DiagnosticMetric::next_pause_transaction, DiagnosticMetric::timbre_a_state_word, DiagnosticMetric::timbre_a_event_word, DiagnosticMetric::timbre_b_state_word, DiagnosticMetric::timbre_b_event_word };
constexpr DiagnosticMetric diagnostic_phase_wire_metrics[] = { DiagnosticMetric::version, DiagnosticMetric::captured_us, DiagnosticMetric::timing_available, DiagnosticMetric::block_budget_cycles, DiagnosticMetric::producer_maximum_cycles, DiagnosticMetric::block_prepare_maximum_cycles, DiagnosticMetric::event_collection_maximum_cycles, DiagnosticMetric::event_render_maximum_cycles, DiagnosticMetric::output_conversion_maximum_cycles, DiagnosticMetric::next_pause_transaction, DiagnosticMetric::stack_high_water_bytes, DiagnosticMetric::clipped_samples, DiagnosticMetric::non_finite_samples, DiagnosticMetric::conversion_saturations, DiagnosticMetric::filter_state_resets };
constexpr DiagnosticMetric diagnostic_midi_edit_wire_metrics[] = { DiagnosticMetric::version, DiagnosticMetric::midi_edit_din_completed, DiagnosticMetric::midi_edit_usb_completed, DiagnosticMetric::midi_edit_din_published, DiagnosticMetric::midi_edit_usb_published, DiagnosticMetric::midi_edit_din_max_publish_us, DiagnosticMetric::midi_edit_usb_max_publish_us, DiagnosticMetric::midi_edit_queue_high_water, DiagnosticMetric::midi_edit_overflow, DiagnosticMetric::midi_performance_edit_din_completed, DiagnosticMetric::midi_performance_edit_usb_completed, DiagnosticMetric::midi_performance_edit_din_max_accept_us, DiagnosticMetric::midi_performance_edit_usb_max_accept_us, DiagnosticMetric::midi_performance_edit_queue_high_water, DiagnosticMetric::midi_performance_edit_overflow, DiagnosticMetric::midi_performance_edit_pending, DiagnosticMetric::midi_tx_din_high_water, DiagnosticMetric::midi_tx_din_rejected, DiagnosticMetric::midi_tx_din_aborted, DiagnosticMetric::midi_tx_din_undeliverable, DiagnosticMetric::midi_tx_din_max_gap_us, DiagnosticMetric::midi_tx_din_max_arm_us, DiagnosticMetric::midi_tx_din_generated_rejected, DiagnosticMetric::midi_tx_din_max_generated_late_us, DiagnosticMetric::midi_tx_din_generated_late, DiagnosticMetric::midi_tx_usb_high_water, DiagnosticMetric::midi_tx_usb_rejected, DiagnosticMetric::midi_tx_usb_aborted, DiagnosticMetric::midi_tx_usb_undeliverable, DiagnosticMetric::midi_tx_usb_max_gap_us, DiagnosticMetric::midi_tx_usb_max_arm_us, DiagnosticMetric::midi_tx_usb_generated_rejected, DiagnosticMetric::midi_tx_usb_max_generated_late_us, DiagnosticMetric::midi_tx_usb_generated_late };
}
#endif
