/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once

#include "audio_driver.h"

#include <cstddef>
#include <cstring>
#include <memory>
#include <type_traits>

namespace slate_capture {

inline constexpr DWORD driverTimeoutMs = 1000;
inline constexpr DWORD cancelTimeoutMs = 250;

class DeviceControl {
public:
    explicit DeviceControl(AudioDriver& driver) : driver_(driver), request_(std::make_unique<Request>()) {}
    DeviceControl(const DeviceControl&) = delete;
    DeviceControl& operator=(const DeviceControl&) = delete;
    ~DeviceControl() {
        // The driver may still write to a request it did not finish.
        if (isPending())
            static_cast<void>(request_.release());
    }

    bool reset() noexcept {
        if (!request_->done || isPending())
            return false;
        isSubmitted_ = false;
        hasTimedOut_ = false;
        return true;
    }
    bool hasTimedOut() const noexcept { return hasTimedOut_; }

    template <class In, class Out>
    bool exchange(HANDLE target, const In& in, Out& out) noexcept {
        static_assert(sizeof(Out) <= capacity && std::is_trivially_copyable_v<Out>);
        if (hasTimedOut_)
            return false;
        std::memcpy(request_->out, &out, sizeof(out));
        if (!transfer(target, in, sizeof(out)))
            return false;
        std::memcpy(&out, request_->out, sizeof(out));
        return true;
    }

    template <class In>
    bool send(HANDLE target, const In& in) noexcept { return !hasTimedOut_ && transfer(target, in, 0); }

private:
    static constexpr std::size_t capacity = 128;

    struct Request {
        OVERLAPPED overlapped{};
        const Handle done{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        alignas(std::max_align_t) std::byte in[capacity]{};
        alignas(std::max_align_t) std::byte out[capacity]{};
    };

    bool isPending() const noexcept {
        return isSubmitted_ && WaitForSingleObject(request_->done.get(), 0) == WAIT_TIMEOUT;
    }

    template <class In>
    bool transfer(HANDLE target, const In& in, DWORD outBytes) noexcept {
        static_assert(sizeof(In) <= capacity && std::is_trivially_copyable_v<In>);
        std::memcpy(request_->in, &in, sizeof(in));
        return complete(target, sizeof(in), outBytes);
    }

    bool complete(HANDLE target, DWORD inBytes, DWORD outBytes) noexcept {
        auto& overlapped = request_->overlapped;
        overlapped = {};
        overlapped.hEvent = request_->done.get();
        ResetEvent(request_->done.get());
        if (driver_.submit(target, request_->in, inBytes, outBytes ? request_->out : nullptr, outBytes, overlapped))
            return true;
        if (GetLastError() != ERROR_IO_PENDING)
            return false;
        isSubmitted_ = true;
        if (WaitForSingleObject(request_->done.get(), driverTimeoutMs) != WAIT_OBJECT_0) {
            hasTimedOut_ = true;
            driver_.cancel(target, overlapped);
            WaitForSingleObject(request_->done.get(), cancelTimeoutMs);
            return false;
        }
        isSubmitted_ = false;
        DWORD returned = 0;
        return GetOverlappedResult(target, &overlapped, &returned, FALSE) != FALSE;
    }

    AudioDriver& driver_;
    std::unique_ptr<Request> request_;
    bool isSubmitted_ = false;
    bool hasTimedOut_ = false;
};

} // namespace slate_capture
