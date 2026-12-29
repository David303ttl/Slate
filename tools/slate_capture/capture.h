/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once

#include "capture_buffer.h"
#include "stream_request.h"

#if defined(_WIN32)
#include "device_control.h"

#include <ksmedia.h>
#else
#include <condition_variable>
#include <mutex>
#endif

#include <atomic>
#include <chrono>
#include <memory>
#include <system_error>
#include <thread>

namespace slate_capture {

inline constexpr unsigned statePollMs = 25;
inline constexpr unsigned retryMs = 1000;
inline constexpr std::int64_t inputTimeoutMs = 750;
#if defined(_WIN32)
inline constexpr DWORD stopTimeoutMs = 2 * driverTimeoutMs;
#endif

enum class Status { idle, waiting, connected, busy, ambiguous, unavailable };

// Worker state. The worker shares its ownership, so it stays valid when Capture leaves a blocked worker behind.
class Stream {
public:
#if defined(_WIN32)
    explicit Stream(AudioDriver& driver);
#else
    Stream() = default;
#endif
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;

    void run();
    void stop() noexcept;
    void request(bool live) noexcept {
        if (live)
            request_.renew(steadyMs());
        else
            request_.clear();
    }
    void setStatus(Status status) noexcept { status_.store(status, std::memory_order_relaxed); }
    Status status() const noexcept { return status_.load(std::memory_order_relaxed); }
    const CaptureBuffer& buffer() const noexcept { return buffer_; }
    float inputLatencySeconds() const noexcept { return inputLatency_.load(std::memory_order_relaxed); }
    std::uint32_t largestBurstFrames() const noexcept { return largestBurst_.load(std::memory_order_relaxed); }

    std::size_t render(bool live, float* left, float* right, std::size_t frames, float gain) noexcept {
        const auto start = live ? streamStart_.load(std::memory_order_acquire) : CaptureBuffer::disconnected;
        return buffer_.render(start, left, right, frames, gain, now());
    }

private:
    static std::int64_t steadyMs() noexcept {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

#if defined(_WIN32)
    static double counterSeconds(std::uint64_t counter) noexcept {
        static const double invFrequency = [] {
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            return frequency.QuadPart > 0 ? 1.0 / static_cast<double>(frequency.QuadPart) : 0.0;
        }();
        return static_cast<double>(counter) * invFrequency;
    }
    static double now() noexcept {
        LARGE_INTEGER counter{};
        QueryPerformanceCounter(&counter);
        return counterSeconds(static_cast<std::uint64_t>(counter.QuadPart));
    }
    bool stopping(unsigned waitMs) noexcept { return WaitForSingleObject(stopEvent_.get(), waitMs) != WAIT_TIMEOUT; }
    void monitor(HANDLE pin, HANDLE notification, const KSRTAUDIO_BUFFER& buffer);
#else
    static double now() noexcept {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    bool stopping(unsigned waitMs) noexcept {
        std::unique_lock<std::mutex> lock(stopMutex_);
        return stopCv_.wait_for(lock, std::chrono::milliseconds(waitMs), [this] { return stopRequested_; });
    }
#endif
    void openAndMonitor();
    bool requested() const noexcept { return request_.active(steadyMs()); }
    void pauseBeforeRetry() noexcept {
        for (unsigned waited = 0; requested() && waited < retryMs && !stopping(statePollMs); waited += statePollMs) {
        }
    }

    CaptureBuffer buffer_;
    StreamRequest request_;
    std::atomic<Status> status_{Status::idle};
    std::atomic<std::uint64_t> streamStart_{CaptureBuffer::disconnected};
    std::atomic<float> inputLatency_{0.0f};
    std::atomic<std::uint32_t> largestBurst_{0};
#if defined(_WIN32)
    AudioDriver& driver_;
    DeviceControl control_;
    const Handle stopEvent_;
#else
    std::mutex stopMutex_;
    std::condition_variable stopCv_;
    bool stopRequested_ = false;
#endif
};

class Capture {
public:
    using Status = slate_capture::Status;

#if defined(_WIN32)
    explicit Capture(AudioDriver& driver = windowsAudioDriver()) : driver_(driver), stream_(newStream()) {}
#else
    Capture() : stream_(newStream()) {}
#endif
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;
    ~Capture() { stop(); }

    void start() {
        if (worker_.joinable())
            return;
        stream_ = newStream();
        try {
            worker_ = std::thread([stream = stream_] { stream->run(); });
        } catch (const std::system_error&) {
            stream_->setStatus(Status::unavailable);
        }
    }
    void stop();
    void request(bool live) noexcept { stream_->request(live); }
    Status status() const noexcept { return stream_->status(); }
    std::uint32_t errors() const noexcept { return stream_->buffer().errors(); }
    float queueFrames() const noexcept { return stream_->buffer().queueFrames(); }
    float ageSeconds() const noexcept { return stream_->buffer().ageSeconds(); }
    float ageJitterSeconds() const noexcept { return stream_->buffer().ageJitterSeconds(); }
    float inputLatencySeconds() const noexcept { return stream_->inputLatencySeconds(); }
    std::uint32_t largestBurstFrames() const noexcept { return stream_->largestBurstFrames(); }

    std::size_t render(bool live, float* left, float* right, std::size_t frames, float gain) noexcept {
        return stream_->render(live, left, right, frames, gain);
    }

private:
#if defined(_WIN32)
    std::shared_ptr<Stream> newStream() const { return std::make_shared<Stream>(driver_); }
    AudioDriver& driver_;
#else
    static std::shared_ptr<Stream> newStream() { return std::make_shared<Stream>(); }
#endif
    std::shared_ptr<Stream> stream_;
    std::thread worker_;
};

} // namespace slate_capture
