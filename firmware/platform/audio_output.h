/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_AUDIO_OUTPUT_H
#define SLATE_AUDIO_OUTPUT_H
#include <stdint.h>
#include "audio_cadence.h"
#define SLATE_AUDIO_RING_FRAMES UINT32_C(128)
#define SLATE_AUDIO_PREFILL_FRAMES UINT32_C(64)
#define SLATE_AUDIO_LOW_WATERMARK_FRAMES SLATE_AUDIO_PREFILL_FRAMES
#define SLATE_AUDIO_REFILL_FRAMES UINT32_C(96)
#define SLATE_AUDIO_CODE_MAX UINT32_C(262143)
#define SLATE_AUDIO_SILENCE UINT32_C(131071)
#define SLATE_AUDIO_PHASES UINT32_C(4)
#define SLATE_AUDIO_LOW_PHASE_BEGIN UINT32_C(2)
#define SLATE_AUDIO_LOW_BITS UINT32_C(6)
#define SLATE_AUDIO_LOW_MASK UINT32_C(0x3F)
#define SLATE_AUDIO_HIGH_COMMAND UINT32_C(0x3000)
#define SLATE_AUDIO_LOW_COMMAND UINT32_C(0xB000)
#define SLATE_AUDIO_SHORT_PHASE_CYCLES UINT32_C(999)
#define SLATE_AUDIO_LONG_PHASE_CYCLES UINT32_C(1000)
#ifdef __cplusplus
extern "C" {
#endif
struct slate_audio_frame { uint32_t left; uint32_t right; };
static inline struct slate_audio_frame slate_audio_silence_frame(void) {
    struct slate_audio_frame frame;
    frame.left = SLATE_AUDIO_SILENCE;
    frame.right = SLATE_AUDIO_SILENCE;
    return frame;
}
static inline void slate_audio_fill_silence(struct slate_audio_frame* block) {
    for (uint32_t i = 0; i < SLATE_AUDIO_BLOCK_FRAMES; ++i)
        block[i] = slate_audio_silence_frame();
}
struct slate_audio_counters { uint32_t underrun_frames; uint32_t underrun_episodes; uint32_t output_faults; };
enum slate_audio_output_state {
    SLATE_AUDIO_STOPPED = 0,
    SLATE_AUDIO_RUNNING = 1,
    SLATE_AUDIO_STOPPING = 2,
    SLATE_AUDIO_FAULT_HELD = 3
};
int slate_platform_audio_init(void);
int slate_platform_audio_start(void);
void slate_platform_audio_request_stop(void);
enum slate_audio_output_state slate_platform_audio_service_stop(void);
enum slate_audio_output_state slate_platform_audio_state(void);
void slate_platform_audio_counters(struct slate_audio_counters* result);
void slate_audio_ring_reset(uint32_t cursor);
void slate_audio_ring_close(void);
uint32_t slate_audio_ring_occupancy(void);
#if defined(SLATE_TIMING)
uint32_t slate_audio_ring_minimum(void);
#endif
int slate_audio_publish(const struct slate_audio_frame* frames);
int slate_audio_publish_silence(void);
#define SLATE_AUDIO_BLOCK_WORDS (SLATE_AUDIO_BLOCK_FRAMES * SLATE_AUDIO_PHASES)
const uint16_t* slate_audio_take_block(void);
void slate_audio_release_block(void);
const uint16_t* slate_audio_silence_block(void);
static inline uint16_t slate_audio_encode(const struct slate_audio_frame* frame, uint32_t phase) {
    const uint32_t sample = (phase & 1) == 0 ? frame->right : frame->left;
    return (uint16_t)(phase < SLATE_AUDIO_LOW_PHASE_BEGIN ?
        SLATE_AUDIO_HIGH_COMMAND | (sample >> SLATE_AUDIO_LOW_BITS) :
        SLATE_AUDIO_LOW_COMMAND | (sample & SLATE_AUDIO_LOW_MASK));
}
static inline uint32_t slate_audio_phase_cycles(uint32_t phase) {
    return phase == SLATE_AUDIO_PHASES - 1 ? SLATE_AUDIO_LONG_PHASE_CYCLES : SLATE_AUDIO_SHORT_PHASE_CYCLES;
}
#ifdef __cplusplus
}
#endif
#endif
