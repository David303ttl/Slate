/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once

#include "capture_buffer.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <chrono>
#include <condition_variable>
#include <mutex>
#endif

#include <atomic>
#include <thread>

namespace slate_capture {

inline constexpr unsigned statePollMs = 25;
inline constexpr unsigned retryMs = 1000;

class Capture {
public:
    enum class Status { idle, waiting, connected, busy, ambiguous, unavailable };

    ~Capture() { stop(); }
    void start();
    void stop();
    void request(bool enabled) noexcept { requested_.store(enabled, std::memory_order_relaxed); }
    void setConsuming(bool enabled) noexcept { consuming_.store(enabled, std::memory_order_release); }
    Status status() const noexcept { return status_.load(std::memory_order_relaxed); }
    std::uint32_t errors() const noexcept { return buffer_.errors(); }
    float queueFrames() const noexcept { return buffer_.queueFrames(); }
    float ageSeconds() const noexcept { return buffer_.ageSeconds(); }
    float ageJitterSeconds() const noexcept { return buffer_.ageJitterSeconds(); }
    float inputLatencySeconds() const noexcept { return inputLatency_.load(std::memory_order_relaxed); }
    std::uint32_t largestBurstFrames() const noexcept { return largestBurst_.load(std::memory_order_relaxed); }

    std::size_t render(bool live, float* left, float* right, std::size_t frames, float gain) noexcept {
        const auto start = live ? streamStart_.load(std::memory_order_acquire) : CaptureBuffer::disconnected;
        return buffer_.render(start, left, right, frames, gain, now());
    }

private:
    static double counterSeconds(std::uint64_t counter) noexcept {
#if defined(_WIN32)
        static const double invFrequency = [] {
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            return frequency.QuadPart > 0 ? 1.0 / static_cast<double>(frequency.QuadPart) : 0.0;
        }();
        return static_cast<double>(counter) * invFrequency;
#else
        (void)counter;
        return now();
#endif
    }

    static double now() noexcept {
#if defined(_WIN32)
        LARGE_INTEGER counter{};
        QueryPerformanceCounter(&counter);
        return counterSeconds(static_cast<std::uint64_t>(counter.QuadPart));
#else
        using clock = std::chrono::steady_clock;
        return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
#endif
    }
    void run();
    void openAndMonitor();
#if defined(_WIN32)
    bool stopping(DWORD waitMs) const noexcept { return WaitForSingleObject(stopEvent_, waitMs) != WAIT_TIMEOUT; }
#else
    bool stopping(unsigned waitMs) noexcept {
        std::unique_lock<std::mutex> lock(stopMutex_);
        if (stopRequested_)
            return true;
        if (waitMs == 0)
            return false;
        return stopCv_.wait_for(lock, std::chrono::milliseconds(waitMs), [this] { return stopRequested_; });
    }
#endif
    bool requested() const noexcept { return requested_.load(std::memory_order_relaxed); }

    CaptureBuffer buffer_;
    std::atomic<bool> requested_{false};
    std::atomic<bool> consuming_{false};
    std::atomic<Status> status_{Status::idle};
    std::atomic<std::uint64_t> streamStart_{CaptureBuffer::disconnected};
    std::atomic<float> inputLatency_{0.0f};
    std::atomic<std::uint32_t> largestBurst_{0};
#if defined(_WIN32)
    HANDLE stopEvent_ = nullptr;
#else
    std::mutex stopMutex_;
    std::condition_variable stopCv_;
    bool stopRequested_ = false;
#endif
    std::thread worker_;
};

} // namespace slate_capture
