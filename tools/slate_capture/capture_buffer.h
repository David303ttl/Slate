/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once

#include "usb_audio_stream.h"
#include "usb_device.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace slate_capture {

inline constexpr unsigned sampleRateHz = SLATE_USB_AUDIO_RATE_HZ;
inline constexpr unsigned channelCount = SLATE_USB_AUDIO_CHANNELS;
inline constexpr unsigned sampleBits = SLATE_USB_AUDIO_SAMPLE_BYTES * SLATE_USB_BITS_PER_BYTE;
inline constexpr unsigned bytesPerFrame = SLATE_USB_AUDIO_FRAME_BYTES;
inline constexpr unsigned usbPacketFrames = SLATE_USB_AUDIO_PACKET_FRAMES;

class CaptureBuffer {
public:
    static constexpr std::size_t capacityFrames = 8192;
    static constexpr std::size_t sincTaps = 24;
    static constexpr std::size_t marginFrames = 2 * usbPacketFrames;
    static constexpr std::size_t toleratedExcessFrames = capacityFrames / 4;
    static constexpr std::uint64_t disconnected = std::numeric_limits<std::uint64_t>::max();

    static constexpr std::size_t targetFor(std::size_t packetFrames, std::size_t blockFrames) noexcept {
        return std::min(capacityFrames / 2, packetFrames + blockFrames + sincTaps + marginFrames);
    }

    void observePacket(std::size_t frames) noexcept {
        if (frames > largestPacket_.load(std::memory_order_relaxed))
            largestPacket_.store(frames, std::memory_order_relaxed);
    }
    std::size_t largestPacketFrames() const noexcept { return largestPacket_.load(std::memory_order_relaxed); }

    std::uint64_t writePosition() const noexcept { return write_.load(std::memory_order_acquire); }
    std::uint32_t errors() const noexcept { return errors_.load(std::memory_order_relaxed); }
    float queueFrames() const noexcept { return queueFrames_.load(std::memory_order_relaxed); }
    float ageSeconds() const noexcept { return ageSeconds_.load(std::memory_order_relaxed); }
    float ageJitterSeconds() const noexcept { return ageJitterSeconds_.load(std::memory_order_relaxed); }
    void countError() noexcept { errors_.fetch_add(1, std::memory_order_relaxed); }

    void anchor(std::uint64_t write, double seconds) noexcept {
        anchorSequence_.fetch_add(1, std::memory_order_acq_rel);
        anchorWrite_.store(write, std::memory_order_relaxed);
        anchorAdc_.store(seconds, std::memory_order_relaxed);
        anchorSequence_.fetch_add(1, std::memory_order_acq_rel);
    }

    void push(const std::int16_t* pcm, std::size_t frames) noexcept {
        const auto write = write_.load(std::memory_order_relaxed);
        const auto read = read_.load(std::memory_order_acquire);
        const auto accepted = std::min<std::size_t>(frames, capacityFrames - (write - read));
        constexpr float pcmScale = 1.0f / static_cast<float>(1u << (sampleBits - 1));
        for (std::size_t i = 0; i < accepted; ++i) {
            samples_[(write + i) & frameMask] = {
                pcm[channelCount * i] * pcmScale, pcm[channelCount * i + 1] * pcmScale};
        }
        write_.store(write + accepted, std::memory_order_release);
        const bool isFull = accepted != frames;
        if (isFull && !wasFull_)
            countError();
        wasFull_ = isFull;
    }

    std::size_t render(std::uint64_t streamStart, float* left, float* right,
                       std::size_t frames, float gain, double nowSeconds = 0.0) noexcept {
        auto read = read_.load(std::memory_order_relaxed);
        const auto produced = renderFrom(read, streamStart, left, right, frames, gain);
        if (produced != 0 && nowSeconds > 0.0)
            observeAge(read, produced, nowSeconds);
        return produced;
    }

private:
    void observeAge(std::uint64_t read, std::size_t frames, double nowSeconds) noexcept {
        const auto sequence = anchorSequence_.load(std::memory_order_acquire);
        const auto write = anchorWrite_.load(std::memory_order_relaxed);
        const auto adc = anchorAdc_.load(std::memory_order_relaxed);
        if ((sequence & 1u) != 0 || sequence != anchorSequence_.load(std::memory_order_acquire) || adc <= 0.0)
            return;
        const double age = nowSeconds - adc - (static_cast<double>(read) - static_cast<double>(write)) / sampleRateHz;
        const float weight = std::min(1.0f, static_cast<float>(frames) / (sampleRateHz * ageSmoothingSeconds));
        ageAverage_ += weight * (static_cast<float>(age) - ageAverage_);
        ageMinimum_ = std::min(ageMinimum_, static_cast<float>(age));
        ageMaximum_ = std::max(ageMaximum_, static_cast<float>(age));
        windowFrames_ += frames;
        ageSeconds_.store(ageAverage_, std::memory_order_relaxed);
        if (windowFrames_ >= sampleRateHz) {
            ageJitterSeconds_.store(ageMaximum_ - ageMinimum_, std::memory_order_relaxed);
            ageMinimum_ = std::numeric_limits<float>::max();
            ageMaximum_ = std::numeric_limits<float>::lowest();
            windowFrames_ = 0;
        }
    }

    std::size_t renderFrom(std::uint64_t& readStart, std::uint64_t streamStart, float* left, float* right,
                           std::size_t frames, float gain) noexcept {
        auto read = readStart;
        const auto write = writePosition();
        if (streamStart != streamStart_ || streamStart == disconnected) {
            streamStart_ = streamStart;
            resetReader();
            read = streamStart == disconnected ? write : std::max(read, streamStart);
            read_.store(read, std::memory_order_release);
        }
        if (streamStart == disconnected)
            return 0;

        const auto target = targetFor(largestPacketFrames(), frames);
        if (!primed_) {
            if (write - read < target)
                return 0;
            read = write - target;
            primed_ = true;
        } else if (write - read > target + toleratedExcessFrames) {
            countError();
            resetReader();
            read = write - target;
            primed_ = true;
        }

        // Smooth interleaved USB and host scheduling bursts before steering the read clock.
        constexpr float smoothingSeconds = 0.5f;
        constexpr float correctionSeconds = 2.0f;
        constexpr float maxCorrection = 0.005f;
        const float error = static_cast<float>(write - read) - static_cast<float>(target);
        const float weight = std::min(1.0f, static_cast<float>(frames) / (sampleRateHz * smoothingSeconds));
        occupancyError_ += weight * (error - occupancyError_);
        queueFrames_.store(static_cast<float>(target) + occupancyError_, std::memory_order_relaxed);
        const float rate = 1.0f + std::clamp(occupancyError_ / (sampleRateHz * correctionSeconds),
                                            -maxCorrection, maxCorrection);

        readStart = read;
        const auto& table = sincTable();
        std::size_t produced = 0;
        while (produced < frames && write - read > sincTaps) {
            const float scaled = fraction_ * static_cast<float>(sincPhases);
            const auto phase = std::min<std::size_t>(static_cast<std::size_t>(scaled), sincPhases - 1);
            const float blend = scaled - static_cast<float>(phase);
            const auto& row0 = table[phase];
            const auto& row1 = table[phase + 1];
            const auto& center = samples_[(read + sincHalf - 1) & frameMask];
            float accLeft = center.left;
            float accRight = center.right;
            for (std::size_t tap = 0; tap < sincTaps; ++tap) {
                const auto& sample = samples_[(read + tap) & frameMask];
                const float tapWeight = row0[tap] + blend * (row1[tap] - row0[tap]);
                accLeft += tapWeight * (sample.left - center.left);
                accRight += tapWeight * (sample.right - center.right);
            }
            left[produced] = gain * accLeft;
            right[produced] = gain * accRight;
            fraction_ += rate;
            const auto advance = static_cast<unsigned>(fraction_);
            read += advance;
            fraction_ -= static_cast<float>(advance);
            ++produced;
        }
        if (produced != frames) {
            countError();
            resetReader();
            read = write;
        }
        read_.store(read, std::memory_order_release);
        return produced;
    }

    struct Frame { float left, right; };
    static constexpr auto frameMask = capacityFrames - 1;
    static constexpr std::size_t sincHalf = sincTaps / 2;
    static constexpr std::size_t sincPhases = 256;
    using SincTable = std::array<std::array<float, sincTaps>, sincPhases + 1>;
    static_assert((capacityFrames & frameMask) == 0);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    static const SincTable& sincTable() noexcept {
        static const SincTable table = [] {
            constexpr double pi = 3.14159265358979323846;
            SincTable built{};
            for (std::size_t phase = 0; phase <= sincPhases; ++phase) {
                const double t = static_cast<double>(phase) / static_cast<double>(sincPhases);
                std::array<double, sincTaps> weights{};
                double sum = 0.0;
                for (std::size_t tap = 0; tap < sincTaps; ++tap) {
                    const double x = static_cast<double>(tap) - static_cast<double>(sincHalf - 1);
                    const double u = t - x;
                    const double arg = pi * (u + static_cast<double>(sincHalf)) / static_cast<double>(sincTaps);
                    const double window = 0.42 - 0.5 * std::cos(2.0 * arg) + 0.08 * std::cos(4.0 * arg);
                    const double sinc = std::abs(u) < 1e-12 ? 1.0 : std::sin(pi * u) / (pi * u);
                    weights[tap] = sinc * window;
                    sum += weights[tap];
                }
                for (std::size_t tap = 0; tap < sincTaps; ++tap)
                    built[phase][tap] = static_cast<float>(weights[tap] / sum);
            }
            return built;
        }();
        return table;
    }

    void resetReader() noexcept {
        primed_ = false;
        fraction_ = 0.0f;
        occupancyError_ = 0.0f;
    }

    std::array<Frame, capacityFrames> samples_{};
    std::atomic<std::uint64_t> write_{0};
    std::atomic<std::uint64_t> read_{0};
    std::atomic<std::uint32_t> errors_{0};
    std::atomic<float> queueFrames_{0.0f};
    std::atomic<std::size_t> largestPacket_{0};
    std::atomic<float> ageSeconds_{0.0f};
    std::atomic<float> ageJitterSeconds_{0.0f};
    std::atomic<std::uint32_t> anchorSequence_{0};
    std::atomic<std::uint64_t> anchorWrite_{0};
    std::atomic<double> anchorAdc_{0.0};
    static constexpr float ageSmoothingSeconds = 0.5f;
    float ageAverage_ = 0.0f;
    float ageMinimum_ = std::numeric_limits<float>::max();
    float ageMaximum_ = std::numeric_limits<float>::lowest();
    std::size_t windowFrames_ = 0;
    bool wasFull_ = false;
    std::uint64_t streamStart_ = disconnected;
    bool primed_ = false;
    float fraction_ = 0.0f;
    float occupancyError_ = 0.0f;
};

} // namespace slate_capture
