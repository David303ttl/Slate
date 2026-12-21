/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_audio_stream.h"
#include "saturating_counter.h"
#include <algorithm>
#include <climits>
#include <cstring>

enum {
 capture_frames = 256,
 preroll_frames = capture_frames / 2,
 phase_one = 1U << 16,
 interpolation_one = 1U << 12,
 interpolation_divisor = phase_one / interpolation_one,
 input_cycles_per_second = SLATE_USB_AUDIO_RATE_HZ * SLATE_AUDIO_FRAME_CYCLES,
 nominal_step = ((uint64_t)SLATE_CORE_CLOCK_HZ * phase_one + input_cycles_per_second / 2U) / input_cycles_per_second,
 occupancy_deadband_frames = SLATE_AUDIO_BLOCK_FRAMES / 2U,
 correction_phase_units_per_frame = 4,
 maximum_correction_phase_units = 128,
 interpolation_frames = 2,
 pcm_bits = SLATE_USB_AUDIO_SAMPLE_BYTES * CHAR_BIT,
 code_to_pcm_scale = (SLATE_AUDIO_CODE_MAX + 1U) / (UINT32_C(1) << pcm_bits),
 half_pcm_code = code_to_pcm_scale / 2,
 pcm_sign_bit = UINT32_C(1) << (pcm_bits - 1),
 pcm_zero_offset = pcm_sign_bit * code_to_pcm_scale - SLATE_AUDIO_SILENCE
};
static_assert(capture_frames % SLATE_AUDIO_BLOCK_FRAMES == 0 &&
               (capture_frames & (capture_frames - 1)) == 0 &&
               preroll_frames + SLATE_AUDIO_BLOCK_FRAMES <= capture_frames, "USB capture ring geometry");
static_assert(SLATE_USB_AUDIO_FRAME_BYTES == sizeof(uint32_t), "one FIFO word per stereo frame");
static_assert(nominal_step > maximum_correction_phase_units && nominal_step + maximum_correction_phase_units < phase_one,
               "USB resampling advances at most one native frame per output frame");
static_assert(SLATE_AUDIO_CODE_MAX <= INT32_MAX / interpolation_one, "interpolation fits signed arithmetic");

enum capture_phase { stopped, preroll, playing };
struct slate_usb_audio_capture_state {
 struct slate_audio_frame frames[capture_frames];
 uint32_t read, write;
 uint32_t fraction;
 uint32_t dropped_frames;
 uint8_t phase;

 uint32_t buffered_frames() const { return write - read; }
 void clear() { read = write; fraction = 0; }
};
struct slate_usb_audio_capture_state slate_usb_audio_capture;

void slate_usb_audio_buffer_enable(int active) {
 slate_usb_audio_capture.phase = active ? preroll : stopped;
 slate_usb_audio_capture.clear();
}

void slate_usb_audio_publish(const struct slate_audio_frame* block) {
 struct slate_usb_audio_capture_state* const capture = &slate_usb_audio_capture;
 if (capture->phase == stopped) return;
 if (capture->buffered_frames() > capture_frames - SLATE_AUDIO_BLOCK_FRAMES) {
  capture->dropped_frames = slate_saturating_add(capture->dropped_frames, SLATE_AUDIO_BLOCK_FRAMES);
  return;
 }
 std::memcpy(&capture->frames[capture->write % capture_frames], block, SLATE_AUDIO_BLOCK_FRAMES * sizeof(*block));
 capture->write += SLATE_AUDIO_BLOCK_FRAMES;
}

static uint16_t pcm_word(uint32_t code) {
 // Round half ties away from silence in offset binary, then encode signed PCM.
 const uint32_t rounded = (code + pcm_zero_offset + half_pcm_code - (code < SLATE_AUDIO_SILENCE)) / code_to_pcm_scale;
 return static_cast<uint16_t>(std::min<uint32_t>(rounded, UINT16_MAX) ^ pcm_sign_bit);
}

static uint16_t interpolate_pcm(uint32_t first, uint32_t next, int32_t weight) {
 const int32_t a = (int32_t)std::min(first, SLATE_AUDIO_CODE_MAX);
 const int32_t b = (int32_t)std::min(next, SLATE_AUDIO_CODE_MAX);
 return pcm_word(a + (b - a) * weight / interpolation_one);
}

static uint32_t resampling_step(uint32_t buffered) {
 const int32_t error = (int32_t)buffered - preroll_frames;
 const int32_t outside_deadband = error - std::clamp<int32_t>(error, -occupancy_deadband_frames, occupancy_deadband_frames);
 const int32_t correction = std::clamp<int32_t>(outside_deadband * correction_phase_units_per_frame,
                                              -maximum_correction_phase_units, maximum_correction_phase_units);
 return (uint32_t)(nominal_step + correction);
}

int slate_usb_audio_prepare_packet(uint32_t* words) {
 struct slate_usb_audio_capture_state* const capture = &slate_usb_audio_capture;
 const uint32_t buffered = capture->buffered_frames();
 if (capture->phase == stopped || (capture->phase == preroll && buffered < preroll_frames)) return 0;
 const uint32_t step = resampling_step(buffered);
 uint32_t fraction = capture->fraction;
 const uint32_t last_input = (fraction + step * (SLATE_USB_AUDIO_PACKET_FRAMES - 1U)) / phase_one;
 if (buffered < last_input + interpolation_frames) return 0;

 uint32_t read = capture->read;
 for (uint32_t frame = 0; frame < SLATE_USB_AUDIO_PACKET_FRAMES; ++frame) {
  const struct slate_audio_frame a = capture->frames[read % capture_frames];
  const struct slate_audio_frame b = capture->frames[(read + 1U) % capture_frames];
  const int32_t weight = (int32_t)(fraction / interpolation_divisor);
  words[frame] = (uint32_t)interpolate_pcm(a.left, b.left, weight) |
                 ((uint32_t)interpolate_pcm(a.right, b.right, weight) << pcm_bits);
  const uint32_t phase = fraction + step;
  read += phase / phase_one;
  fraction = phase % phase_one;
 }
 capture->read = read;
 capture->fraction = fraction;
 capture->phase = playing;
 return 1;
}

struct slate_usb_audio_buffer_stats slate_usb_audio_buffer_stats(void) {
 const struct slate_usb_audio_capture_state* const capture = &slate_usb_audio_capture;
 return {
  capture->dropped_frames, capture->buffered_frames()
 };
}
