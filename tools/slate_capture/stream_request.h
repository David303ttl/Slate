/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace slate_capture {

// The host's demand for the USB stream. Each processed block renews it; it expires when the host stops processing.
class StreamRequest {
public:
    static constexpr std::int64_t lifetimeMs = 1000;

    void renew(std::int64_t nowMs) noexcept { expiresMs_.store(nowMs + lifetimeMs, std::memory_order_release); }
    void clear() noexcept { expiresMs_.store(inactive, std::memory_order_release); }
    bool active(std::int64_t nowMs) const noexcept { return nowMs < expiresMs_.load(std::memory_order_acquire); }

private:
    static constexpr std::int64_t inactive = 0;
    std::atomic<std::int64_t> expiresMs_{inactive};
};

} // namespace slate_capture
