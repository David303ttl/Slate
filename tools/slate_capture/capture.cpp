/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "capture.h"

#include <avrt.h>

#include <iterator>

namespace slate_capture {
namespace {

static_assert(bytesPerFrame == channelCount * sizeof(std::int16_t), "PCM16 frame size mismatch");
constexpr ULONG notificationCount = 2;
// Smallest first: the usbaudio2 driver rejects buffers under 192 frames and rounds others up.
constexpr ULONG bufferFrameCandidates[] = {192, 480, 1024};

template <class Value>
bool readPin(DeviceControl& control, HANDLE filter, ULONG pin, ULONG id, Value& value) {
    KSP_PIN request{};
    request.Property = {KSPROPSETID_Pin, id, KSPROPERTY_TYPE_GET};
    request.PinId = pin;
    return control.exchange(filter, request, value);
}

bool setState(DeviceControl& control, HANDLE pin, KSSTATE state) {
    const KSPROPERTY request{KSPROPSETID_Connection, KSPROPERTY_CONNECTION_STATE, KSPROPERTY_TYPE_SET};
    return control.exchange(pin, request, state);
}

bool setNotification(DeviceControl& control, HANDLE pin, ULONG id, HANDLE notification) {
    KSRTAUDIO_NOTIFICATION_EVENT_PROPERTY request{};
    request.Property = {KSPROPSETID_RtAudio, id, KSPROPERTY_TYPE_GET};
    request.NotificationEvent = notification;
    return control.send(pin, request);
}

bool readPacket(DeviceControl& control, HANDLE pin, KSRTAUDIO_GETREADPACKET_INFO& packet) {
    const KSPROPERTY request{KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_GETREADPACKET, KSPROPERTY_TYPE_GET};
    packet = {};
    return control.exchange(pin, request, packet);
}

bool findCapturePin(DeviceControl& control, HANDLE filter, ULONG& pin) {
    ULONG count = 0;
    if (!readPin(control, filter, 0, KSPROPERTY_PIN_CTYPES, count))
        return false;
    for (ULONG id = 0; id < count && !control.hasTimedOut(); ++id) {
        KSPIN_DATAFLOW flow{};
        KSPIN_COMMUNICATION communication{};
        if (readPin(control, filter, id, KSPROPERTY_PIN_DATAFLOW, flow) &&
            readPin(control, filter, id, KSPROPERTY_PIN_COMMUNICATION, communication) &&
            flow == KSPIN_DATAFLOW_OUT &&
            (communication == KSPIN_COMMUNICATION_SINK || communication == KSPIN_COMMUNICATION_BOTH)) {
            pin = id;
            return true;
        }
    }
    return false;
}

HANDLE createPin(AudioDriver& driver, HANDLE filter, ULONG pin) {
    struct {
        KSPIN_CONNECT connect;
        KSDATAFORMAT_WAVEFORMATEX format;
    } request{};
    request.connect.Interface = {KSINTERFACESETID_Standard, KSINTERFACE_STANDARD_LOOPED_STREAMING, 0};
    request.connect.Medium = {KSMEDIUMSETID_Standard, KSMEDIUM_TYPE_ANYINSTANCE, 0};
    request.connect.PinId = pin;
    request.connect.Priority = {KSPRIORITY_NORMAL, 1};
    request.format.DataFormat.FormatSize = sizeof(request.format);
    request.format.DataFormat.SampleSize = bytesPerFrame;
    request.format.DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    request.format.DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    request.format.DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
    request.format.WaveFormatEx = {WAVE_FORMAT_PCM, channelCount, sampleRateHz,
                                   sampleRateHz * bytesPerFrame, bytesPerFrame,
                                   static_cast<WORD>(sampleBits), 0};
    return driver.createPin(filter, request.connect);
}

bool mapBuffer(DeviceControl& control, HANDLE pin, KSRTAUDIO_BUFFER& buffer) {
    for (const ULONG frames : bufferFrameCandidates) {
        KSRTAUDIO_BUFFER_PROPERTY_WITH_NOTIFICATION request{};
        request.Property = {KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION, KSPROPERTY_TYPE_GET};
        request.RequestedBufferSize = frames * bytesPerFrame;
        request.NotificationCount = notificationCount;
        buffer = {};
        if (control.exchange(pin, request, buffer) && buffer.BufferAddress && buffer.ActualBufferSize != 0 &&
            buffer.ActualBufferSize % (notificationCount * bytesPerFrame) == 0)
            return true;
    }
    return false;
}

} // namespace

Stream::Stream(AudioDriver& driver)
    : driver_(driver), control_(driver), stopEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

void Stream::stop() noexcept { SetEvent(stopEvent_.get()); }

void Stream::run() {
    DWORD task = 0;
    const HANDLE scheduling = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    {
        const Handle owner(CreateMutexW(nullptr, FALSE, driver_.lockName()));
        while (!stopping(statePollMs)) {
            if (!requested()) {
                setStatus(Status::idle);
                continue;
            }
            const auto lock = owner ? WaitForSingleObject(owner.get(), 0) : WAIT_FAILED;
            if (lock == WAIT_OBJECT_0 || lock == WAIT_ABANDONED) {
                openAndMonitor();
                ReleaseMutex(owner.get());
            } else {
                setStatus(lock == WAIT_TIMEOUT ? Status::busy : Status::unavailable);
            }
            pauseBeforeRetry();
        }
    }
    setStatus(Status::idle);
    if (scheduling)
        AvRevertMmThreadCharacteristics(scheduling);
}

void Stream::openAndMonitor() {
    if (!control_.reset()) {
        setStatus(Status::unavailable);
        return;
    }
    std::wstring path;
    const auto found = driver_.find(path);
    if (found != AudioDriver::Search::one) {
        setStatus(found == AudioDriver::Search::none ? Status::waiting : Status::ambiguous);
        return;
    }
    const Handle notification(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    const DeviceHandle filter(driver_.open(path), DeviceCloser{&driver_});
    ULONG pinId = 0;
    if (!notification || !filter || !findCapturePin(control_, filter.get(), pinId)) {
        setStatus(Status::unavailable);
        return;
    }
    const DeviceHandle pin(createPin(driver_, filter.get(), pinId), DeviceCloser{&driver_});
    KSRTAUDIO_BUFFER buffer{};
    if (!pin || !mapBuffer(control_, pin.get(), buffer) ||
        !setNotification(control_, pin.get(), KSPROPERTY_RTAUDIO_REGISTER_NOTIFICATION_EVENT, notification.get())) {
        setStatus(Status::unavailable);
        return;
    }
    if (requested() && !stopping(0) && setState(control_, pin.get(), KSSTATE_ACQUIRE) &&
        setState(control_, pin.get(), KSSTATE_PAUSE) && setState(control_, pin.get(), KSSTATE_RUN))
        monitor(pin.get(), notification.get(), buffer);
    setState(control_, pin.get(), KSSTATE_PAUSE);
    setState(control_, pin.get(), KSSTATE_ACQUIRE);
    setState(control_, pin.get(), KSSTATE_STOP);
    setNotification(control_, pin.get(), KSPROPERTY_RTAUDIO_UNREGISTER_NOTIFICATION_EVENT, notification.get());
    setStatus(control_.hasTimedOut() ? Status::unavailable : Status::waiting);
}

void Stream::monitor(HANDLE pin, HANDLE notification, const KSRTAUDIO_BUFFER& buffer) {
    const auto* base = static_cast<const std::int16_t*>(buffer.BufferAddress);
    const std::size_t packetFrames = buffer.ActualBufferSize / (notificationCount * bytesPerFrame);
    inputLatency_.store(static_cast<float>(packetFrames) / sampleRateHz, std::memory_order_relaxed);
    largestBurst_.store(0, std::memory_order_relaxed);
    const auto start = buffer_.writePosition();
    const HANDLE waits[] = {stopEvent_.get(), notification};
    std::uint64_t expected = 0;
    bool isFirst = true;
    auto lastInput = steadyMs();
    while (requested() && !control_.hasTimedOut() && steadyMs() - lastInput < inputTimeoutMs) {
        const auto woken = WaitForMultipleObjects(static_cast<DWORD>(std::size(waits)), waits, FALSE, statePollMs);
        if (woken == WAIT_TIMEOUT)
            continue;
        if (woken != WAIT_OBJECT_0 + 1)
            break;
        KSRTAUDIO_GETREADPACKET_INFO packet{};
        do {
            if (!readPacket(control_, pin, packet))
                break;
            lastInput = steadyMs();
            const std::uint64_t number = packet.PacketNumber;
            if (!isFirst && (number != expected || (packet.Flags & KSSTREAM_HEADER_OPTIONSF_DATADISCONTINUITY)))
                buffer_.countError();
            buffer_.push(base + (number % notificationCount) * packetFrames * channelCount, packetFrames);
            buffer_.anchor(buffer_.writePosition(), counterSeconds(packet.PerformanceCounterValue));
            buffer_.observePacket(packetFrames);
            largestBurst_.store(static_cast<std::uint32_t>(packetFrames), std::memory_order_relaxed);
            isFirst = false;
            expected = number + 1;
            streamStart_.store(start, std::memory_order_release);
            setStatus(Status::connected);
        } while (packet.MoreData && requested() && !stopping(0));
    }
    streamStart_.store(CaptureBuffer::disconnected, std::memory_order_release);
}

void Capture::stop() {
    stream_->request(false);
    if (!worker_.joinable())
        return;
    stream_->stop();
    const HANDLE worker = worker_.native_handle();
    if (WaitForSingleObject(worker, driverTimeoutMs) == WAIT_TIMEOUT) {
        CancelSynchronousIo(worker);
        if (WaitForSingleObject(worker, stopTimeoutMs - driverTimeoutMs) == WAIT_TIMEOUT) {
            HMODULE module = nullptr;
            // The blocked worker still runs code of this module.
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                               reinterpret_cast<LPCWSTR>(&windowsAudioDriver), &module);
            worker_.detach();
            return;
        }
    }
    worker_.join();
}

} // namespace slate_capture
