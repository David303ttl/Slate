/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SPSC_CURSOR_H
#define SLATE_SPSC_CURSOR_H
#include <stdint.h>
#include <stdatomic.h>
#define SLATE_ATOMIC_LOCK_FREE_REQUIRED 2
_Static_assert(ATOMIC_INT_LOCK_FREE == SLATE_ATOMIC_LOCK_FREE_REQUIRED, "queue cursors require lock-free atomics");
_Static_assert(sizeof(unsigned int) == sizeof(uint32_t), "queue cursors require 32-bit atomics");
struct slate_spsc_cursor { _Atomic unsigned int read; _Atomic unsigned int write; };
struct slate_spsc_position { uint32_t read; uint32_t write; };
/* Only while both owners are stopped; publication resumes after caller synchronization. */
static inline void slate_spsc_reset(struct slate_spsc_cursor* cursor, uint32_t position) {
    atomic_store_explicit(&cursor->read, position, memory_order_relaxed);
    atomic_store_explicit(&cursor->write, position, memory_order_relaxed);
}
static inline struct slate_spsc_position slate_spsc_producer(const struct slate_spsc_cursor* cursor) {
    const uint32_t write = atomic_load_explicit(&cursor->write, memory_order_relaxed);
    const uint32_t read = atomic_load_explicit(&cursor->read, memory_order_acquire);
    return (struct slate_spsc_position){read, write};
}
static inline struct slate_spsc_position slate_spsc_consumer(const struct slate_spsc_cursor* cursor) {
    const uint32_t read = atomic_load_explicit(&cursor->read, memory_order_relaxed);
    const uint32_t write = atomic_load_explicit(&cursor->write, memory_order_acquire);
    return (struct slate_spsc_position){read, write};
}
/* Producer-owned observation; the consumer may release entries during the loads. */
static inline uint32_t slate_spsc_occupancy(const struct slate_spsc_cursor* cursor) {
    const uint32_t write = atomic_load_explicit(&cursor->write, memory_order_relaxed);
    const uint32_t read = atomic_load_explicit(&cursor->read, memory_order_acquire);
    return write - read;
}
static inline void slate_spsc_publish(struct slate_spsc_cursor* cursor, uint32_t position) {
    atomic_store_explicit(&cursor->write, position, memory_order_release);
}
static inline void slate_spsc_release(struct slate_spsc_cursor* cursor, uint32_t position) {
    atomic_store_explicit(&cursor->read, position, memory_order_release);
}
#endif
