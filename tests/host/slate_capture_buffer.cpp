/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "capture_buffer.h"
#include "stream_request.h"

#include <cmath>

namespace {

using slate_capture::CaptureBuffer;
using slate_capture::sampleRateHz;
using slate_capture::channelCount;

constexpr auto packetFrames = 192u;
constexpr auto asioBlock = 256u;
constexpr auto largestBlock = 1024u;
constexpr auto partsPerMillion = 1000000;
constexpr auto captureSeconds = 30 * 60;
constexpr std::int16_t leftPcm = 8192;
constexpr std::int16_t rightPcm = -16384;
using HostChannel = std::array<float, largestBlock>;
static_assert(CaptureBuffer::targetFor(packetFrames, asioBlock) ==
              packetFrames + asioBlock + CaptureBuffer::sincTaps + CaptureBuffer::marginFrames);
static_assert(CaptureBuffer::targetFor(CaptureBuffer::capacityFrames, largestBlock) == CaptureBuffer::capacityFrames / 2);

void pushPacket(CaptureBuffer& buffer, std::int16_t left = leftPcm, std::int16_t right = rightPcm) {
    std::array<std::int16_t, packetFrames * channelCount> packet{};
    for (std::size_t i = 0; i < packetFrames; ++i) {
        packet[channelCount * i] = left;
        packet[channelCount * i + 1] = right;
    }
    buffer.push(packet.data(), packetFrames);
    buffer.observePacket(packetFrames);
}

bool preservesOutputChannels() {
    constexpr float gain = 0.5f;
    constexpr float pcmScale = 1.0f / 32768.0f;
    constexpr std::int16_t routes[][channelCount] = {
        {leftPcm, leftPcm}, {leftPcm, rightPcm}, {leftPcm, 0}, {0, rightPcm}, {0, 0}};
    for (const auto& route : routes) {
        CaptureBuffer buffer;
        HostChannel left{}, right{};
        while (buffer.writePosition() < CaptureBuffer::targetFor(packetFrames, asioBlock))
            pushPacket(buffer, route[0], route[1]);
        if (buffer.render(0, left.data(), right.data(), asioBlock, gain) != asioBlock || buffer.errors() != 0)
            return false;
        for (std::size_t frame = 0; frame < asioBlock; ++frame)
            if (left[frame] != route[0] * pcmScale * gain || right[frame] != route[1] * pcmScale * gain)
                return false;
    }
    return true;
}

bool tracksDrift(int driftPpm, unsigned blockSize) {
    CaptureBuffer buffer;
    HostChannel left{}, right{};
    while (buffer.writePosition() < CaptureBuffer::targetFor(packetFrames, blockSize))
        pushPacket(buffer);
    const auto startFrames = buffer.writePosition();
    const auto packetUnits = std::uint64_t{packetFrames} * partsPerMillion;
    for (unsigned hostFrames = 0; hostFrames < captureSeconds * sampleRateHz; hostFrames += blockSize) {
        const auto inputUnits = std::uint64_t{hostFrames} * (partsPerMillion + driftPpm);
        while (buffer.writePosition() < startFrames + inputUnits / packetUnits * packetFrames)
            pushPacket(buffer);
        if (buffer.render(0, left.data(), right.data(), blockSize, 0.5f) != blockSize ||
            left[blockSize - 1] != 0.125f || right[0] != -0.25f)
            return false;
    }
    return buffer.errors() == 0;
}

bool handlesDiscontinuity() {
    CaptureBuffer buffer;
    HostChannel left{}, right{};
    for (std::size_t frames = 0; frames < CaptureBuffer::capacityFrames; frames += packetFrames)
        pushPacket(buffer);
    if (buffer.errors() != 1 || buffer.render(0, left.data(), right.data(), largestBlock, 1.0f) != largestBlock)
        return false;

    const auto boundary = buffer.writePosition();
    pushPacket(buffer);
    if (buffer.render(boundary, left.data(), right.data(), largestBlock, 1.0f) != 0 || buffer.errors() != 1)
        return false;

    while (buffer.writePosition() < boundary + CaptureBuffer::targetFor(packetFrames, largestBlock))
        pushPacket(buffer);
    if (buffer.render(boundary, left.data(), right.data(), largestBlock, 1.0f) != largestBlock)
        return false;
    if (buffer.render(boundary, left.data(), right.data(), largestBlock, 1.0f) >= largestBlock || buffer.errors() != 2)
        return false;
    return buffer.render(CaptureBuffer::disconnected, left.data(), right.data(), largestBlock, 1.0f) == 0;
}

bool catchesUpAfterStall() {
    CaptureBuffer buffer;
    HostChannel left{}, right{};
    const auto target = CaptureBuffer::targetFor(packetFrames, asioBlock);
    while (buffer.writePosition() < target)
        pushPacket(buffer);
    if (buffer.render(0, left.data(), right.data(), asioBlock, 1.0f) != asioBlock)
        return false;
    for (std::size_t frames = 0; frames < 2 * CaptureBuffer::capacityFrames; frames += packetFrames)
        pushPacket(buffer);
    return buffer.errors() == 1 &&
           buffer.render(0, left.data(), right.data(), asioBlock, 1.0f) == asioBlock &&
           buffer.errors() == 2 && buffer.queueFrames() == static_cast<float>(target);
}

bool prefillsOnConnect() {
    CaptureBuffer buffer;
    HostChannel left{}, right{};
    const auto target = CaptureBuffer::targetFor(packetFrames, asioBlock);
    while (buffer.writePosition() + packetFrames < target)
        pushPacket(buffer);
    if (buffer.render(0, left.data(), right.data(), asioBlock, 1.0f) != 0 || buffer.errors() != 0)
        return false;
    pushPacket(buffer);
    return buffer.render(0, left.data(), right.data(), asioBlock, 1.0f) == asioBlock && buffer.errors() == 0;
}

bool preservesHighFrequencyFlatnessUnderDrift() {
    constexpr double pi = 3.14159265358979323846;
    constexpr double toneHz = 18500.0;
    constexpr double amplitude = 16384.0;
    constexpr int driftPpm = 500;
    CaptureBuffer buffer;
    HostChannel left{}, right{};
    std::uint64_t pushed = 0;
    const auto pushTone = [&] {
        std::array<std::int16_t, packetFrames * channelCount> packet{};
        for (std::size_t i = 0; i < packetFrames; ++i) {
            const double sample = amplitude * std::sin(2.0 * pi * toneHz * static_cast<double>(pushed++) / sampleRateHz);
            const auto code = static_cast<std::int16_t>(std::lround(sample));
            packet[channelCount * i] = code;
            packet[channelCount * i + 1] = code;
        }
        buffer.push(packet.data(), packetFrames);
        buffer.observePacket(packetFrames);
    };
    while (buffer.writePosition() < CaptureBuffer::targetFor(packetFrames, asioBlock))
        pushTone();
    const auto startFrames = buffer.writePosition();
    const auto packetUnits = std::uint64_t{packetFrames} * partsPerMillion;
    double minRms = 1e9;
    double maxRms = 0.0;
    for (unsigned hostFrames = 0; hostFrames < 2 * sampleRateHz; hostFrames += asioBlock) {
        const auto inputUnits = std::uint64_t{hostFrames} * (partsPerMillion + driftPpm);
        while (buffer.writePosition() < startFrames + inputUnits / packetUnits * packetFrames)
            pushTone();
        if (buffer.render(0, left.data(), right.data(), asioBlock, 1.0f) != asioBlock)
            return false;
        if (hostFrames < sampleRateHz / 4)
            continue;
        double power = 0.0;
        for (std::size_t i = 0; i < asioBlock; ++i)
            power += static_cast<double>(left[i]) * static_cast<double>(left[i]);
        const double rms = std::sqrt(power / asioBlock);
        minRms = std::min(minRms, rms);
        maxRms = std::max(maxRms, rms);
    }
    const double rippleDb = 20.0 * std::log10(maxRms / minRms);
    return buffer.errors() == 0 && rippleDb < 0.1;
}

} // namespace

bool reportsCaptureAge() {
    constexpr double origin = 50000.0;
    constexpr double packetSeconds = static_cast<double>(packetFrames) / sampleRateHz;
    constexpr double deliveryDelaySeconds = 0.003;
    CaptureBuffer buffer;
    HostChannel left{}, right{};
    std::array<std::int16_t, packetFrames * channelCount> packet{};
    double adc = origin;
    double now = origin;
    for (int block = 0; block < 2000; ++block) {
        while (buffer.writePosition() < (block + 1) * asioBlock + CaptureBuffer::targetFor(packetFrames, asioBlock)) {
            buffer.push(packet.data(), packetFrames);
            buffer.observePacket(packetFrames);
            adc += packetSeconds;
            buffer.anchor(buffer.writePosition(), adc);
        }
        now = adc + deliveryDelaySeconds;
        if (buffer.render(0, left.data(), right.data(), asioBlock, 1.0f, now) != asioBlock)
            return false;
    }
    const double expected = deliveryDelaySeconds + static_cast<double>(CaptureBuffer::targetFor(packetFrames, asioBlock)) / sampleRateHz;
    return std::abs(buffer.ageSeconds() - expected) < static_cast<double>(packetFrames) / sampleRateHz;
}

SLATE_TEST(capture_age_measures_adc_to_render) { SLATE_REQUIRE(reportsCaptureAge()); }

SLATE_TEST(output_channels_stay_isolated) { SLATE_REQUIRE(preservesOutputChannels()); }

SLATE_TEST(drift_is_tracked_at_every_block_size) {
    for (const auto blockSize : {64u, asioBlock, largestBlock})
        for (const auto driftPpm : {-1000, 1000}) SLATE_REQUIRE(tracksDrift(driftPpm, blockSize));
}

SLATE_TEST(discontinuity_is_handled) { SLATE_REQUIRE(handlesDiscontinuity()); }

SLATE_TEST(stalled_host_catches_up_at_once) { SLATE_REQUIRE(catchesUpAfterStall()); }

SLATE_TEST(connect_prefills_the_buffer) { SLATE_REQUIRE(prefillsOnConnect()); }

SLATE_TEST(high_frequencies_stay_flat_under_drift) { SLATE_REQUIRE(preservesHighFrequencyFlatnessUnderDrift()); }

SLATE_TEST(stream_request_expires_without_processing) {
    using slate_capture::StreamRequest;
    constexpr std::int64_t start = 5000;
    constexpr std::int64_t block = 5;
    StreamRequest request;
    SLATE_REQUIRE(!request.active(start));
    request.renew(start);
    SLATE_REQUIRE(request.active(start + StreamRequest::lifetimeMs - 1));
    SLATE_REQUIRE(!request.active(start + StreamRequest::lifetimeMs));
    request.renew(start + block);
    SLATE_REQUIRE(request.active(start + StreamRequest::lifetimeMs));
    request.clear();
    SLATE_REQUIRE(!request.active(start + block));
}
