/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/diagnostics/runtime.json. Do not edit. */
#ifndef SLATE_TIMING_SCOPES_H
#define SLATE_TIMING_SCOPES_H
#include <stdint.h>
enum slate_timing_scope {
    SLATE_TIMING_DAC_ISR = 0,
    SLATE_TIMING_PRODUCER = 1,
    SLATE_TIMING_FOREGROUND = 2,
    SLATE_TIMING_BLOCK_PREPARE = 3,
    SLATE_TIMING_EVENT_COLLECTION = 4,
    SLATE_TIMING_EVENT_RENDER = 5,
    SLATE_TIMING_OUTPUT_CONVERSION = 6,
    SLATE_TIMING_A_PREPARE = 7,
    SLATE_TIMING_B_PREPARE = 8,
    SLATE_TIMING_A_RENDER = 9,
    SLATE_TIMING_B_RENDER = 10,
    SLATE_TIMING_USB = 11,
    SLATE_TIMING_MIDI = 12,
    SLATE_TIMING_DIAGNOSTICS = 13,
    SLATE_TIMING_PANEL = 14,
    SLATE_TIMING_DISPLAY = 15,
    SLATE_TIMING_STATUS = 16,
    SLATE_TIMING_A_PITCH_SPAN = 17,
    SLATE_TIMING_B_PITCH_SPAN = 18,
    SLATE_TIMING_A_SOURCE = 19,
    SLATE_TIMING_B_SOURCE = 20,
    SLATE_TIMING_A_UTILITY = 21,
    SLATE_TIMING_B_UTILITY = 22,
    SLATE_TIMING_A_LOWPASS = 23,
    SLATE_TIMING_B_LOWPASS = 24,
    SLATE_TIMING_A_ENVELOPE_VCA = 25,
    SLATE_TIMING_B_ENVELOPE_VCA = 26,
    SLATE_TIMING_NOTE_ACTION = 27,
    SLATE_TIMING_COLLECTOR_COMMIT = 28,
    SLATE_TIMING_A_SOURCE_PREPARE = 29,
    SLATE_TIMING_B_SOURCE_PREPARE = 30,
    SLATE_TIMING_A_CONTROL_DESTINATIONS = 31,
    SLATE_TIMING_B_CONTROL_DESTINATIONS = 32,
    SLATE_TIMING_PITCH_CONVERSION = 33,
    SLATE_TIMING_ENVELOPE_NOTE_ACTION = 34,
    SLATE_TIMING_NOTE_ADMISSION = 35,
    SLATE_TIMING_NOTE_RELEASE = 36,
    SLATE_TIMING_HOST = 37,
    SLATE_TIMING_PRESET_ADOPTION = 38,
    SLATE_TIMING_HOST_CONTROLLER = 39,
    SLATE_TIMING_SECTOR_WAIT = 40,
    SLATE_TIMING_FAT_TRAVERSAL = 41,
    SLATE_TIMING_RECORD_IO = 42,
    SLATE_TIMING_RECORD_CODEC = 43,
    SLATE_TIMING_PRESET_SNAPSHOT = 44,
    SLATE_TIMING_SCRATCH_DSP_A = 45,
    SLATE_TIMING_SCRATCH_DSP_B = 46,
    SLATE_TIMING_SCRATCH_RUNTIME_A = 47,
    SLATE_TIMING_SCRATCH_RUNTIME_B = 48,
    SLATE_TIMING_MIDI_INPUT = 49,
    SLATE_TIMING_MIDI_PUBLIC = 50,
    SLATE_TIMING_MIDI_TRANSMIT = 51,
    SLATE_TIMING_MIDI_EDIT_RESOLVE = 52,
    SLATE_TIMING_MIDI_EDIT_APPLY = 53,
    SLATE_TIMING_MIDI_EDIT_STAGE = 54,
    SLATE_TIMING_STATUS_SAMPLE = 55,
    SLATE_TIMING_STATUS_RENDER = 56,
    SLATE_TIMING_STATUS_FRAME = 57,
    SLATE_TIMING_EDIT_COMPILE = 58,
    SLATE_TIMING_EDIT_PREPARE = 59,
    SLATE_TIMING_SCRATCH_FOREGROUND_A = 60,
    SLATE_TIMING_SCRATCH_FOREGROUND_B = 61,
    SLATE_TIMING_SCOPE_COUNT = 7,
    SLATE_PROFILE_SCOPE_COUNT = 62
};
#ifdef __cplusplus
namespace slate {
constexpr uint32_t profile_version = 5;
constexpr uint32_t profile_schema_id = UINT32_C(938254134);
constexpr uint8_t profile_group_baseline = 0;
constexpr uint8_t profile_group_engine = 1;
constexpr uint8_t profile_group_dsp = 2;
constexpr uint8_t profile_group_foreground = 4;
constexpr uint8_t profile_group_dsp_detail = 8;
constexpr uint8_t profile_group_runtime_detail = 16;
enum class ProfileDspOperation : uint8_t { pitch_span = SLATE_TIMING_A_PITCH_SPAN, source = SLATE_TIMING_A_SOURCE, utility = SLATE_TIMING_A_UTILITY, lowpass = SLATE_TIMING_A_LOWPASS, envelope_vca = SLATE_TIMING_A_ENVELOPE_VCA, source_prepare = SLATE_TIMING_A_SOURCE_PREPARE, control_destinations = SLATE_TIMING_A_CONTROL_DESTINATIONS };
enum class ProfileState : uint8_t { idle, armed, active, frozen };
enum ProfileFlag : uint32_t { profile_available = UINT32_C(1), profile_overflow = UINT32_C(2), profile_conversion_fault = UINT32_C(4) };
enum ProfileBlockFlag : uint32_t { profile_control_publication = UINT32_C(1), profile_binding_transition = UINT32_C(2), profile_note_transition = UINT32_C(4), profile_retrigger = UINT32_C(8), profile_recovery = UINT32_C(16), profile_wavetable_fade = UINT32_C(32), profile_wavetable_dual_fade = UINT32_C(64) };
constexpr uint32_t profile_tag = UINT32_C(1179603536);
constexpr uint32_t profile_identity_words = UINT32_C(8);
constexpr uint32_t profile_header_words = UINT32_C(9);
constexpr uint32_t profile_metadata_words = UINT32_C(39);
constexpr uint32_t profile_peak_words = UINT32_C(17);
constexpr uint32_t profile_statistics_words = UINT32_C(7);
constexpr uint32_t profile_peak_scopes_per_page = UINT32_C(22);
constexpr uint32_t profile_statistics_per_page = UINT32_C(5);
constexpr uint32_t profile_peak_pages = UINT32_C(3);
constexpr uint32_t profile_page_count = UINT32_C(17);
constexpr uint32_t profile_request_payload_bytes = UINT32_C(7);
constexpr uint32_t profile_request_groups_offset = UINT32_C(1);
constexpr uint32_t profile_request_epoch_offset = UINT32_C(2);
constexpr uint32_t profile_request_page_offset = UINT32_C(6);
constexpr uint32_t profile_event_offset_words = UINT32_C(3);
constexpr uint32_t profile_mixed_engine = UINT32_C(4294967295);
constexpr uint32_t profile_unobserved_engine = UINT32_C(4294967294);
constexpr uint32_t profile_status_page = UINT32_C(4294967295);
enum class ProfileHeaderField : uint32_t { tag, version, schema_id, epoch, state, groups, flags, page_index, page_count, count };
enum class ProfileMetadataField : uint32_t { blocks, first_block, last_block, scope_count, a_engine, b_engine, core_clock_hz, block_frames, block_budget_cycles, admission_block, admission_context, admission_offsets_0, admission_offsets_1, admission_offsets_2, maximum_deferred_event_age_us, histogram_0, histogram_1, histogram_2, histogram_3, histogram_4, histogram_5, histogram_6, histogram_7, source_identity_0, source_identity_1, source_identity_2, source_identity_3, source_identity_4, source_identity_5, source_identity_6, source_identity_7, image_digest_0, image_digest_1, image_digest_2, image_digest_3, image_digest_4, image_digest_5, image_digest_6, image_digest_7, count };
enum class ProfilePeakField : uint32_t { block, cycles, events, segments, flags, a_engine, b_engine, a_members, b_members, a_invocations, b_invocations, a_frames, b_frames, event_timbres, event_offsets_0, event_offsets_1, event_offsets_2, count };
enum class ProfileStatisticsField : uint32_t { scope, cycles_low, cycles_high, invocations, active_blocks, maximum_cycles, processed_frames, count };
constexpr uint8_t profile_group_mask = profile_group_engine | profile_group_dsp | profile_group_foreground | profile_group_dsp_detail | profile_group_runtime_detail;
constexpr uint8_t profile_scope_groups[SLATE_PROFILE_SCOPE_COUNT] = { profile_group_baseline, profile_group_baseline, profile_group_baseline, profile_group_baseline, profile_group_baseline, profile_group_baseline, profile_group_baseline, profile_group_engine, profile_group_engine, profile_group_engine, profile_group_engine, profile_group_foreground, profile_group_foreground, profile_group_foreground, profile_group_foreground, profile_group_foreground, profile_group_foreground, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_engine, profile_group_baseline, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_dsp, profile_group_engine, profile_group_engine, profile_group_engine, profile_group_engine, profile_group_foreground, profile_group_engine, profile_group_foreground, profile_group_foreground, profile_group_foreground, profile_group_foreground, profile_group_foreground, profile_group_foreground, profile_group_dsp_detail, profile_group_dsp_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail, profile_group_runtime_detail };
constexpr int8_t profile_scope_parents[SLATE_PROFILE_SCOPE_COUNT] = { -1, -1, -1, 1, 1, 1, 1, 3, 3, 5, 5, 2, 2, 2, 2, 2, 2, 9, 10, 9, 10, 9, 10, 9, 10, 9, 10, 1, -1, 17, 18, 9, 10, 1, 27, 27, 27, 2, 3, 37, 37, 37, 37, 37, 37, 1, 1, 1, 1, 12, 12, 12, 12, 12, 53, 16, 16, 16, 54, 54, 2, 2 };
constexpr uint8_t profile_histogram_percent[] = { 25, 40, 50, 60, 65, 75, 100 };
constexpr uint32_t profile_histogram_bins = sizeof(profile_histogram_percent) + 1;
}
#endif
#endif
