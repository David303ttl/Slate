/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/wavetables/format.json. Do not edit. */
#ifndef SLATE_GENERATED_WAVETABLE_FORMAT_H
#define SLATE_GENERATED_WAVETABLE_FORMAT_H
#include <stdint.h>
#ifdef __cplusplus
namespace slate::wavetable_format {
inline constexpr char magic[] = "SLATEWT1";
inline constexpr uint32_t version = UINT32_C(1);
inline constexpr uint32_t max_banks = UINT32_C(256);
inline constexpr uint32_t pcm_sample_bytes = UINT32_C(2);
inline constexpr uint32_t header_bytes = UINT32_C(128);
inline constexpr uint32_t frame_digest_bytes = UINT32_C(32);
inline constexpr uint32_t maximum_bank_file_bytes = UINT32_C(42112);
inline constexpr uint32_t morph_pcm_max_bytes = UINT32_C(12288);
inline constexpr uint32_t single_pcm_max_bytes = UINT32_C(1280);
inline constexpr uint32_t name_min_codepoint = UINT32_C(32);
inline constexpr uint32_t name_max_codepoint = UINT32_C(126);
inline constexpr uint32_t morph_kind = UINT32_C(1);
inline constexpr uint32_t morph_frames = UINT32_C(16);
inline constexpr uint32_t morph_cycle_samples = UINT32_C(128);
inline constexpr uint32_t morph_minimum_first_row = UINT32_C(1);
inline constexpr uint32_t single_kind = UINT32_C(2);
inline constexpr uint32_t single_minimum_frame_count = UINT32_C(1);
inline constexpr uint32_t single_maximum_frame_count = UINT32_C(32);
inline constexpr uint32_t single_cycle_samples = UINT32_C(256);
inline constexpr uint32_t header_magic_offset = UINT32_C(0);
inline constexpr uint32_t header_magic_bytes = UINT32_C(8);
inline constexpr uint32_t header_format_offset = UINT32_C(8);
inline constexpr uint32_t header_format_bytes = UINT32_C(4);
inline constexpr uint32_t header_file_length_offset = UINT32_C(12);
inline constexpr uint32_t header_file_length_bytes = UINT32_C(4);
inline constexpr uint32_t header_kind_offset = UINT32_C(16);
inline constexpr uint32_t header_kind_bytes = UINT32_C(1);
inline constexpr uint32_t header_frame_count_offset = UINT32_C(17);
inline constexpr uint32_t header_frame_count_bytes = UINT32_C(1);
inline constexpr uint32_t header_cycle_samples_offset = UINT32_C(18);
inline constexpr uint32_t header_cycle_samples_bytes = UINT32_C(2);
inline constexpr uint32_t header_first_row_offset = UINT32_C(20);
inline constexpr uint32_t header_first_row_bytes = UINT32_C(1);
inline constexpr uint32_t header_row_count_offset = UINT32_C(21);
inline constexpr uint32_t header_row_count_bytes = UINT32_C(1);
inline constexpr uint32_t header_reserved_a_offset = UINT32_C(22);
inline constexpr uint32_t header_reserved_a_bytes = UINT32_C(2);
inline constexpr uint32_t header_pcm_offset_offset = UINT32_C(24);
inline constexpr uint32_t header_pcm_offset_bytes = UINT32_C(4);
inline constexpr uint32_t header_pcm_bytes_offset = UINT32_C(28);
inline constexpr uint32_t header_pcm_bytes_bytes = UINT32_C(4);
inline constexpr uint32_t header_name_offset = UINT32_C(32);
inline constexpr uint32_t header_name_bytes = UINT32_C(16);
inline constexpr uint32_t header_reserved_b_offset = UINT32_C(48);
inline constexpr uint32_t header_reserved_b_bytes = UINT32_C(16);
inline constexpr uint32_t header_content_sha256_offset = UINT32_C(64);
inline constexpr uint32_t header_content_sha256_bytes = UINT32_C(32);
inline constexpr uint32_t header_header_sha256_offset = UINT32_C(96);
inline constexpr uint32_t header_header_sha256_bytes = UINT32_C(32);
inline constexpr uint32_t row_count = UINT32_C(7);
inline constexpr uint32_t row_upper_increment[] = {16777216, 33554432, 67108864, 134217728, 268435456, 536870912, 1932735283};
inline constexpr uint16_t row_samples[] = {256, 128, 64, 64, 64, 32, 32};
inline constexpr uint16_t row_harmonics[] = {127, 63, 31, 15, 7, 3, 1};
}
#endif
#endif
