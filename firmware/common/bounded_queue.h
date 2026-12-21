/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BOUNDED_QUEUE_H
#define SLATE_BOUNDED_QUEUE_H
#include <stdint.h>
namespace slate {
template <typename T, uint32_t Capacity>
class BoundedQueue {
    static_assert(Capacity != 0, "queue capacity must be positive");
    static_assert((Capacity & (Capacity - 1)) == 0, "queue capacity must preserve wrapped cursor indexing");
    T records_[Capacity];
    uint32_t read_ = 0;
    uint32_t write_ = 0;
public:
    static constexpr uint32_t capacity = Capacity;
    uint32_t size() const { return write_ - read_; }
    bool empty() const { return read_ == write_; }
    bool full() const { return size() == Capacity; }
    const T* front() const { return empty() ? nullptr : &records_[read_ % Capacity]; }
    bool try_push(const T& value) {
        if (full()) return false;
        records_[write_ % Capacity] = value;
        ++write_;
        return true;
    }
    bool try_pop(T& value) {
        if (empty()) return false;
        value = records_[read_ % Capacity];
        ++read_;
        return true;
    }
    void clear() { read_ = write_; }
};
}
#endif
