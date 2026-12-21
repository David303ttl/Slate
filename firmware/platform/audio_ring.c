/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "audio_output.h"
#include "spsc_cursor.h"
#include <stddef.h>
_Static_assert((SLATE_AUDIO_RING_FRAMES & (SLATE_AUDIO_RING_FRAMES - 1)) == 0, "ring capacity must be a power of two");
_Static_assert(SLATE_AUDIO_RING_FRAMES % SLATE_AUDIO_BLOCK_FRAMES == 0, "ring holds whole blocks");
struct slate_audio_ring_state {
    uint16_t words[SLATE_AUDIO_RING_FRAMES * SLATE_AUDIO_PHASES];
    uint16_t silence[SLATE_AUDIO_BLOCK_WORDS];
    struct slate_spsc_cursor cursor;
    uint32_t origin;
    uint32_t taken;
    uint32_t silent_frames;
    _Atomic unsigned int accepting;
#if defined(SLATE_TIMING)
    _Atomic unsigned int minimum_frames;
#endif
};
struct slate_audio_ring_state slate_audio_ring;
static void encode_frame(uint16_t* words, struct slate_audio_frame frame) {
    if (frame.left > SLATE_AUDIO_CODE_MAX) frame.left = SLATE_AUDIO_CODE_MAX;
    if (frame.right > SLATE_AUDIO_CODE_MAX) frame.right = SLATE_AUDIO_CODE_MAX;
    for (uint32_t phase = 0; phase < SLATE_AUDIO_PHASES; ++phase) words[phase] = slate_audio_encode(&frame, phase);
}
void slate_audio_ring_reset(uint32_t cursor) {
    slate_spsc_reset(&slate_audio_ring.cursor, cursor);
    slate_audio_ring.origin = cursor;
    slate_audio_ring.taken = cursor;
    slate_audio_ring.silent_frames = 0;
    for (uint32_t frame = 0; frame < SLATE_AUDIO_BLOCK_FRAMES; ++frame)
        encode_frame(slate_audio_ring.silence + frame * SLATE_AUDIO_PHASES, slate_audio_silence_frame());
#if defined(SLATE_TIMING)
    atomic_store_explicit(&slate_audio_ring.minimum_frames, SLATE_AUDIO_RING_FRAMES, memory_order_relaxed);
#endif
    atomic_store_explicit(&slate_audio_ring.accepting, 1, memory_order_release);
}
void slate_audio_ring_close(void) {
    atomic_store_explicit(&slate_audio_ring.accepting, 0, memory_order_release);
}
uint32_t slate_audio_ring_occupancy(void) {
    return slate_spsc_occupancy(&slate_audio_ring.cursor);
}
/* Blocks are contiguous because cursors advance in whole blocks from the reset origin. */
static uint16_t* block_words(uint32_t cursor) {
    return slate_audio_ring.words + ((cursor - slate_audio_ring.origin) % SLATE_AUDIO_RING_FRAMES) * SLATE_AUDIO_PHASES;
}
static int publish_block(const struct slate_audio_frame* frames) {
    if (!atomic_load_explicit(&slate_audio_ring.accepting, memory_order_acquire)) return 0;
    const struct slate_spsc_position position = slate_spsc_producer(&slate_audio_ring.cursor);
    const uint32_t write = position.write, read = position.read;
    if (write - read > SLATE_AUDIO_RING_FRAMES - SLATE_AUDIO_BLOCK_FRAMES) return 0;
    uint16_t* words = block_words(write);
    if (frames != NULL) {
        slate_audio_ring.silent_frames = 0;
        for (uint32_t offset = 0; offset < SLATE_AUDIO_BLOCK_FRAMES; ++offset)
            encode_frame(words + offset * SLATE_AUDIO_PHASES, frames[offset]);
    } else if (slate_audio_ring.silent_frames < SLATE_AUDIO_RING_FRAMES) {
        for (uint32_t word = 0; word < SLATE_AUDIO_BLOCK_WORDS; ++word) words[word] = slate_audio_ring.silence[word];
        slate_audio_ring.silent_frames += SLATE_AUDIO_BLOCK_FRAMES;
    }
    slate_spsc_publish(&slate_audio_ring.cursor, write + SLATE_AUDIO_BLOCK_FRAMES);
    return 1;
}
int slate_audio_publish(const struct slate_audio_frame* frames) {
    return frames != NULL && publish_block(frames);
}
int slate_audio_publish_silence(void) {
    return publish_block(NULL);
}
const uint16_t* slate_audio_take_block(void) {
    const struct slate_spsc_position position = slate_spsc_consumer(&slate_audio_ring.cursor);
    const uint32_t available = position.write - slate_audio_ring.taken;
#if defined(SLATE_TIMING)
    const uint32_t remaining = available < SLATE_AUDIO_BLOCK_FRAMES ? 0 : available - SLATE_AUDIO_BLOCK_FRAMES;
    if (remaining < atomic_load_explicit(&slate_audio_ring.minimum_frames, memory_order_relaxed))
        atomic_store_explicit(&slate_audio_ring.minimum_frames, remaining, memory_order_relaxed);
#endif
    if (available < SLATE_AUDIO_BLOCK_FRAMES) return NULL;
    const uint16_t* words = block_words(slate_audio_ring.taken);
    slate_audio_ring.taken += SLATE_AUDIO_BLOCK_FRAMES;
    return words;
}
void slate_audio_release_block(void) {
    const struct slate_spsc_position position = slate_spsc_consumer(&slate_audio_ring.cursor);
    slate_spsc_release(&slate_audio_ring.cursor, position.read + SLATE_AUDIO_BLOCK_FRAMES);
}
const uint16_t* slate_audio_silence_block(void) {
    return slate_audio_ring.silence;
}
#if defined(SLATE_TIMING)
uint32_t slate_audio_ring_minimum(void) {
    return atomic_load_explicit(&slate_audio_ring.minimum_frames, memory_order_relaxed);
}
#endif
