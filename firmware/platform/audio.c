/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "audio_hardware.h"
#include "audio_output.h"
#include "clock.h"
#include "cycles.h"
#include "interrupts.h"
#include "service_limits.h"
#include "timebase.h"
#include "timing.h"
#include "saturating_counter.h"
#include <stdatomic.h>

/* Two queued blocks finish and one silent block is queued and played before the transport stops. */
#define SLATE_AUDIO_STOP_FRAMES (UINT32_C(3) * SLATE_AUDIO_BLOCK_FRAMES)
#define SLATE_AUDIO_CYCLES_TO_US(cycles) ((uint32_t)(((uint64_t)(cycles) * SLATE_MICROSECONDS_PER_SECOND + SLATE_CORE_CLOCK_HZ - 1) / SLATE_CORE_CLOCK_HZ))
#define SLATE_AUDIO_STOP_US SLATE_AUDIO_CYCLES_TO_US(SLATE_AUDIO_STOP_FRAMES * SLATE_AUDIO_FRAME_CYCLES)
/* Allow the queued blocks plus one bounded foreground service interval. */
#define SLATE_AUDIO_STOP_FRAME_US SLATE_AUDIO_CYCLES_TO_US(SLATE_AUDIO_FRAME_CYCLES)
#define SLATE_AUDIO_STOP_DEADLINE_US (SLATE_AUDIO_STOP_US + SLATE_AUDIO_STOP_FRAME_US + SLATE_SERVICE_SLICE_LIMIT_US)
_Static_assert((uint64_t)SLATE_AUDIO_STOP_DEADLINE_US * SLATE_CORE_CLOCK_HZ >=
               (uint64_t)SLATE_AUDIO_STOP_FRAMES * SLATE_AUDIO_FRAME_CYCLES * SLATE_MICROSECONDS_PER_SECOND,
               "stop deadline covers the queued blocks and the silent block");
#define SLATE_AUDIO_BUFFERS UINT32_C(2)
#define SLATE_AUDIO_SET(pin) (UINT32_C(1) << (pin))
#define SLATE_AUDIO_RESET(pin) (UINT32_C(1) << ((pin) + SLATE_GPIO_RESET_SHIFT))

struct slate_audio_driver_state {
    struct slate_audio_counters counters;
    _Atomic unsigned int state;
    uint32_t stop_requested_us;
    uint8_t queued_ring[SLATE_AUDIO_BUFFERS];
    uint8_t starving;
    uint8_t discard_pending;
};

static struct slate_audio_driver_state slate_audio_driver;

/* Per-phase transport tables read by DMA. Period entries load the following phase. */
static const uint32_t slate_audio_periods[SLATE_AUDIO_PHASES] = {
    SLATE_AUDIO_SHORT_PHASE_CYCLES - 1, SLATE_AUDIO_SHORT_PHASE_CYCLES - 1,
    SLATE_AUDIO_LONG_PHASE_CYCLES - 1, SLATE_AUDIO_SHORT_PHASE_CYCLES - 1};
static const uint32_t slate_audio_selects[SLATE_AUDIO_PHASES] = {
    SLATE_AUDIO_SET(SLATE_AUDIO_LEFT_CS_PIN) | SLATE_AUDIO_RESET(SLATE_AUDIO_RIGHT_CS_PIN),
    SLATE_AUDIO_SET(SLATE_AUDIO_RIGHT_CS_PIN) | SLATE_AUDIO_RESET(SLATE_AUDIO_LEFT_CS_PIN),
    SLATE_AUDIO_SET(SLATE_AUDIO_LEFT_CS_PIN) | SLATE_AUDIO_RESET(SLATE_AUDIO_RIGHT_CS_PIN),
    SLATE_AUDIO_SET(SLATE_AUDIO_RIGHT_CS_PIN) | SLATE_AUDIO_RESET(SLATE_AUDIO_LEFT_CS_PIN)};
static const uint32_t slate_audio_latch_low[SLATE_AUDIO_PHASES] = {SLATE_AUDIO_RESET(SLATE_AUDIO_LDAC_PIN), 0, 0, 0};
static const uint32_t slate_audio_latch_high[SLATE_AUDIO_PHASES] = {SLATE_AUDIO_SET(SLATE_AUDIO_LDAC_PIN), 0, 0, 0};

static void fault(void) {
    slate_audio_ring_close();
    slate_audio_hw_fault_stop();
    slate_audio_driver.counters.output_faults = slate_saturating_increment(slate_audio_driver.counters.output_faults);
    atomic_store_explicit(&slate_audio_driver.state, SLATE_AUDIO_FAULT_HELD, memory_order_release);
}

static void queue_next(uint32_t buffer, int stopping) {
    const uint16_t* words = stopping ? 0 : slate_audio_take_block();
    slate_audio_driver.queued_ring[buffer] = words != 0;
    if (words == 0 && !stopping) {
        slate_audio_driver.counters.underrun_frames =
            slate_saturating_add(slate_audio_driver.counters.underrun_frames, SLATE_AUDIO_BLOCK_FRAMES);
        if (!slate_audio_driver.starving)
            slate_audio_driver.counters.underrun_episodes = slate_saturating_increment(slate_audio_driver.counters.underrun_episodes);
    }
    if (!stopping) slate_audio_driver.starving = (uint8_t)(words == 0);
    slate_audio_hw_queue_block(buffer, words != 0 ? words : slate_audio_silence_block());
}

int slate_platform_audio_init(void) {
    const uint32_t mask = slate_platform_interrupt_save();
    if (slate_platform_audio_state() == SLATE_AUDIO_RUNNING || slate_platform_audio_state() == SLATE_AUDIO_STOPPING) {
        slate_platform_interrupt_restore(mask);
        return 0;
    }
    slate_audio_hw_stop_transport();
    slate_audio_hw_configure();
    slate_audio_ring_reset(0);
    slate_audio_driver.starving = 0;
    slate_audio_driver.discard_pending = 0;
    slate_audio_driver.counters = (struct slate_audio_counters){0};
    const struct slate_audio_frame silence = slate_audio_silence_frame();
    for (uint32_t phase = 0; phase < SLATE_AUDIO_PHASES; ++phase) {
        slate_audio_hw_transmit(slate_audio_encode(&silence, phase), phase);
        if (!slate_audio_hw_wait_for_transfer()) {
            fault();
            slate_platform_interrupt_restore(mask);
            return 0;
        }
        SLATE_PLATFORM_SPACING_CYCLES(SLATE_AUDIO_CS_HOLD_CYCLES);
        slate_audio_hw_release_devices();
    }
    slate_audio_hw_latch_frame();
    atomic_store_explicit(&slate_audio_driver.state, SLATE_AUDIO_STOPPED, memory_order_release);
    slate_platform_interrupt_restore(mask);
    return 1;
}

int slate_platform_audio_start(void) {
    const uint32_t mask = slate_platform_interrupt_save();
    if (slate_platform_audio_state() != SLATE_AUDIO_STOPPED || slate_audio_driver.discard_pending ||
        slate_audio_ring_occupancy() < SLATE_AUDIO_PREFILL_FRAMES) {
        slate_platform_interrupt_restore(mask);
        return 0;
    }
    const uint16_t* first = slate_audio_take_block();
    const uint16_t* second = slate_audio_take_block();
    slate_audio_driver.queued_ring[0] = 1;
    slate_audio_driver.queued_ring[1] = 1;
    slate_audio_driver.starving = 0;
    atomic_store_explicit(&slate_audio_driver.state, SLATE_AUDIO_RUNNING, memory_order_release);
    slate_audio_hw_start_transport(slate_audio_periods, slate_audio_selects, slate_audio_latch_low,
                                   slate_audio_latch_high, first, second);
    slate_platform_interrupt_restore(mask);
    return 1;
}

void DMA2_Stream3_IRQHandler(void) {
#if defined(SLATE_TIMING)
    const uint32_t start = slate_platform_cycles_now();
#endif
    const uint32_t flags = slate_audio_hw_take_word_flags();
    const enum slate_audio_output_state state = slate_platform_audio_state();
    if (state != SLATE_AUDIO_RUNNING && state != SLATE_AUDIO_STOPPING) return;
    if ((flags & SLATE_AUDIO_WORD_ERRORS) != 0 || slate_audio_hw_spi_error()) {
        fault();
    } else if ((flags & SLATE_AUDIO_WORD_COMPLETE) != 0) {
        const uint32_t buffer = slate_audio_hw_idle_buffer();
        const uint32_t playing = SLATE_AUDIO_BUFFERS - 1 - buffer;
        if (slate_audio_driver.queued_ring[buffer]) slate_audio_release_block();
        if (state == SLATE_AUDIO_STOPPING && !slate_audio_driver.queued_ring[buffer] &&
            !slate_audio_driver.queued_ring[playing]) {
            slate_audio_hw_stop_transport();
            atomic_store_explicit(&slate_audio_driver.state, SLATE_AUDIO_STOPPED, memory_order_release);
        } else {
            queue_next(buffer, state == SLATE_AUDIO_STOPPING);
        }
    }
#if defined(SLATE_TIMING)
    slate_timing_record(SLATE_TIMING_DAC_ISR, start, slate_platform_cycles_now());
#endif
}

enum slate_audio_output_state slate_platform_audio_state(void) {
    return (enum slate_audio_output_state)atomic_load_explicit(&slate_audio_driver.state, memory_order_acquire);
}

void slate_platform_audio_request_stop(void) {
    const uint32_t mask = slate_platform_interrupt_save();
    if (slate_platform_audio_state() == SLATE_AUDIO_RUNNING) {
        slate_audio_ring_close();
        slate_audio_driver.discard_pending = 1;
        slate_audio_driver.stop_requested_us = slate_platform_time_us();
        atomic_store_explicit(&slate_audio_driver.state, SLATE_AUDIO_STOPPING, memory_order_release);
    }
    slate_platform_interrupt_restore(mask);
}

enum slate_audio_output_state slate_platform_audio_service_stop(void) {
    if (slate_platform_audio_state() == SLATE_AUDIO_STOPPING && slate_platform_time_us() - slate_audio_driver.stop_requested_us >= SLATE_AUDIO_STOP_DEADLINE_US) {
        const uint32_t mask = slate_platform_interrupt_save();
        if (slate_platform_audio_state() == SLATE_AUDIO_STOPPING) fault();
        slate_platform_interrupt_restore(mask);
    }
    if (slate_platform_audio_state() == SLATE_AUDIO_STOPPED && slate_audio_driver.discard_pending) {
        /* Foreground cannot overlap its own producer; the transport is now stopped. */
        slate_audio_ring_reset(0);
        slate_audio_driver.discard_pending = 0;
    }
    return slate_platform_audio_state();
}

void slate_platform_audio_counters(struct slate_audio_counters* result) {
    if (result == 0) return;
    const uint32_t mask = slate_platform_interrupt_save();
    *result = slate_audio_driver.counters;
    slate_platform_interrupt_restore(mask);
}
