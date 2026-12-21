/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "capture.h"

#include <winioctl.h>
#include <mmsystem.h>
#include <ks.h>
#include <ksmedia.h>
#include <setupapi.h>
#include <avrt.h>

#include <system_error>
#include <vector>

extern "C" HDEVINFO SlateCaptureInterfaces(const GUID* category);

namespace slate_capture {
namespace {

constexpr ULONGLONG inputTimeoutMs = 750;
constexpr wchar_t captureMutexName[] = L"Local\\Slate Capture USB Audio";
static_assert(bytesPerFrame == channelCount * sizeof(std::int16_t), "PCM16 frame size mismatch");
constexpr ULONG notificationCount = 2;
// Smallest first: the usbaudio2 driver rejects buffers under 192 frames and rounds others up.
constexpr ULONG bufferFrameCandidates[] = {192, 480, 1024};

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE handle) noexcept : handle_(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { reset(); }
    HANDLE get() const noexcept { return handle_; }
    explicit operator bool() const noexcept { return handle_ != nullptr; }
    void reset(HANDLE handle = nullptr) noexcept {
        if (handle_)
            CloseHandle(handle_);
        handle_ = handle;
    }

private:
    HANDLE handle_ = nullptr;
};

// Synchronous kernel-streaming property request.
class Control {
public:
    Control() : done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~Control() { if (done_) CloseHandle(done_); }
    Control(const Control&) = delete;
    Control& operator=(const Control&) = delete;
    explicit operator bool() const noexcept { return done_ != nullptr; }

    bool property(HANDLE target, void* in, DWORD inBytes, void* out = nullptr, DWORD outBytes = 0) const noexcept {
        OVERLAPPED overlapped{};
        overlapped.hEvent = done_;
        DWORD returned = 0;
        BOOL ok = DeviceIoControl(target, IOCTL_KS_PROPERTY, in, inBytes, out, outBytes, &returned, &overlapped);
        if (!ok && GetLastError() == ERROR_IO_PENDING)
            ok = GetOverlappedResult(target, &overlapped, &returned, TRUE);
        return ok != FALSE;
    }
    bool pinProperty(HANDLE filter, ULONG pin, ULONG id, void* out, DWORD bytes) const noexcept {
        KSP_PIN request{};
        request.Property = {KSPROPSETID_Pin, id, KSPROPERTY_TYPE_GET};
        request.PinId = pin;
        return property(filter, &request, sizeof(request), out, bytes);
    }
    bool state(HANDLE pin, KSSTATE value) const noexcept {
        KSPROPERTY request{KSPROPSETID_Connection, KSPROPERTY_CONNECTION_STATE, KSPROPERTY_TYPE_SET};
        return property(pin, &request, sizeof(request), &value, sizeof(value));
    }
    bool event(HANDLE pin, ULONG id, HANDLE notification) const noexcept {
        KSRTAUDIO_NOTIFICATION_EVENT_PROPERTY request{};
        request.Property = {KSPROPSETID_RtAudio, id, KSPROPERTY_TYPE_GET};
        request.NotificationEvent = notification;
        return property(pin, &request, sizeof(request));
    }

private:
    HANDLE done_;
};

enum class Find { none, one, many };

// The filter path of the Slate USB Audio capture function.
Find findFilter(std::wstring& path) {
    HDEVINFO set = SlateCaptureInterfaces(&KSCATEGORY_CAPTURE);
    if (set == INVALID_HANDLE_VALUE)
        return Find::none;
    SP_DEVICE_INTERFACE_DATA item{};
    item.cbSize = sizeof(item);
    unsigned found = 0;
    for (DWORD index = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &KSCATEGORY_CAPTURE, index, &item); ++index) {
        DWORD bytes = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &item, nullptr, 0, &bytes, nullptr);
        std::vector<BYTE> storage(bytes);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
        detail->cbSize = sizeof(*detail);
        if (bytes != 0 && SetupDiGetDeviceInterfaceDetailW(set, &item, detail, bytes, nullptr, nullptr)) {
            path = detail->DevicePath;
            ++found;
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return found == 0 ? Find::none : found == 1 ? Find::one : Find::many;
}

// The capture pin: data flows out of the filter into the host.
bool findCapturePin(const Control& control, HANDLE filter, ULONG& pin) {
    ULONG count = 0;
    if (!control.pinProperty(filter, 0, KSPROPERTY_PIN_CTYPES, &count, sizeof(count)))
        return false;
    for (ULONG id = 0; id < count; ++id) {
        KSPIN_DATAFLOW flow{};
        KSPIN_COMMUNICATION communication{};
        if (control.pinProperty(filter, id, KSPROPERTY_PIN_DATAFLOW, &flow, sizeof(flow)) &&
            control.pinProperty(filter, id, KSPROPERTY_PIN_COMMUNICATION, &communication, sizeof(communication)) &&
            flow == KSPIN_DATAFLOW_OUT &&
            (communication == KSPIN_COMMUNICATION_SINK || communication == KSPIN_COMMUNICATION_BOTH)) {
            pin = id;
            return true;
        }
    }
    return false;
}

bool createPin(HANDLE filter, ULONG pin, Handle& stream) {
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
    HANDLE created = nullptr;
    if (KsCreatePin(filter, &request.connect, GENERIC_READ | GENERIC_WRITE, &created) != ERROR_SUCCESS)
        return false;
    stream.reset(created);
    return true;
}

bool mapBuffer(const Control& control, HANDLE pin, KSRTAUDIO_BUFFER& buffer) {
    for (const ULONG frames : bufferFrameCandidates) {
        KSRTAUDIO_BUFFER_PROPERTY_WITH_NOTIFICATION request{};
        request.Property = {KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION, KSPROPERTY_TYPE_GET};
        request.RequestedBufferSize = frames * bytesPerFrame;
        request.NotificationCount = notificationCount;
        buffer = {};
        if (control.property(pin, &request, sizeof(request), &buffer, sizeof(buffer)) && buffer.BufferAddress &&
            buffer.ActualBufferSize % (notificationCount * bytesPerFrame) == 0)
            return true;
    }
    return false;
}

} // namespace

void Capture::start() {
    if (worker_.joinable())
        return;
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEvent_) {
        try {
            worker_ = std::thread(&Capture::run, this);
            return;
        } catch (const std::system_error&) {
            CloseHandle(stopEvent_);
            stopEvent_ = nullptr;
        }
    }
    status_.store(Status::unavailable, std::memory_order_relaxed);
}

void Capture::stop() {
    request(false);
    if (worker_.joinable()) {
        SetEvent(stopEvent_);
        worker_.join();
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    status_.store(Status::idle, std::memory_order_relaxed);
}

void Capture::run() {
    DWORD task = 0;
    const HANDLE scheduling = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    const HANDLE owner = CreateMutexW(nullptr, FALSE, captureMutexName);
    if (!owner) {
        status_.store(Status::unavailable, std::memory_order_relaxed);
        return;
    }
    while (!stopping(0)) {
        if (!requested()) {
            status_.store(Status::idle, std::memory_order_relaxed);
            stopping(statePollMs);
            continue;
        }
        const auto lock = WaitForSingleObject(owner, 0);
        if (lock == WAIT_OBJECT_0 || lock == WAIT_ABANDONED) {
            status_.store(Status::waiting, std::memory_order_relaxed);
            openAndMonitor();
            ReleaseMutex(owner);
        } else {
            status_.store(lock == WAIT_TIMEOUT ? Status::busy : Status::unavailable,
                          std::memory_order_relaxed);
        }
        for (DWORD waited = 0; requested() && waited < retryMs; waited += statePollMs) {
            if (stopping(statePollMs))
                break;
        }
    }
    CloseHandle(owner);
    if (scheduling)
        AvRevertMmThreadCharacteristics(scheduling);
}

void Capture::openAndMonitor() {
    std::wstring path;
    switch (findFilter(path)) {
    case Find::none: return;
    case Find::many: status_.store(Status::ambiguous, std::memory_order_relaxed); return;
    case Find::one: break;
    }
    Control control;
    const Handle filter(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OVERLAPPED, nullptr));
    Handle pin;
    ULONG pinId = 0;
    KSRTAUDIO_BUFFER buffer{};
    const Handle notification(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!control || !filter || !notification || !findCapturePin(control, filter.get(), pinId) ||
        !createPin(filter.get(), pinId, pin)) {
        status_.store(Status::unavailable, std::memory_order_relaxed);
        return;
    }
    if (!mapBuffer(control, pin.get(), buffer) ||
        !control.event(pin.get(), KSPROPERTY_RTAUDIO_REGISTER_NOTIFICATION_EVENT, notification.get())) {
        status_.store(Status::unavailable, std::memory_order_relaxed);
        return;
    }

    const auto* base = static_cast<const std::uint8_t*>(buffer.BufferAddress);
    const ULONG packetBytes = buffer.ActualBufferSize / notificationCount;
    const std::size_t packetFrames = packetBytes / bytesPerFrame;
    inputLatency_.store(static_cast<float>(packetFrames) / sampleRateHz, std::memory_order_relaxed);
    largestBurst_.store(0, std::memory_order_relaxed);
    const auto start = buffer_.writePosition();

    if (requested() && !stopping(0) && control.state(pin.get(), KSSTATE_ACQUIRE) &&
        control.state(pin.get(), KSSTATE_PAUSE) && control.state(pin.get(), KSSTATE_RUN)) {
        const HANDLE waits[] = {notification.get(), stopEvent_};
        auto lastInput = GetTickCount64();
        std::uint64_t expected = 0;
        bool first = true;
        while (requested()) {
            const auto woken = WaitForMultipleObjects(2, waits, FALSE, statePollMs);
            if (woken == WAIT_OBJECT_0 + 1)
                break;
            if (woken != WAIT_OBJECT_0) {
                if (GetTickCount64() - lastInput >= inputTimeoutMs)
                    break;
                continue;
            }
            KSRTAUDIO_GETREADPACKET_INFO packet{};
            do {
                KSPROPERTY query{KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_GETREADPACKET, KSPROPERTY_TYPE_GET};
                packet = {};
                if (!control.property(pin.get(), &query, sizeof(query), &packet, sizeof(packet)))
                    break;
                lastInput = GetTickCount64();
                const std::uint64_t number = packet.PacketNumber;
                if (consuming_.load(std::memory_order_acquire)) {
                    if ((!first && number != expected) || (packet.Flags & KSSTREAM_HEADER_OPTIONSF_DATADISCONTINUITY))
                        buffer_.countError();
                    const auto* pcm = reinterpret_cast<const std::int16_t*>(
                        base + (number % notificationCount) * packetBytes);
                    buffer_.push(pcm, packetFrames);
                    buffer_.anchor(buffer_.writePosition(), counterSeconds(packet.PerformanceCounterValue));
                    buffer_.observePacket(packetFrames);
                    if (packetFrames > largestBurst_.load(std::memory_order_relaxed))
                        largestBurst_.store(static_cast<std::uint32_t>(packetFrames), std::memory_order_relaxed);
                }
                first = false;
                expected = number + 1;
                streamStart_.store(start, std::memory_order_release);
                status_.store(Status::connected, std::memory_order_relaxed);
            } while (packet.MoreData);
        }
    }
    streamStart_.store(CaptureBuffer::disconnected, std::memory_order_release);
    status_.store(Status::waiting, std::memory_order_relaxed);
    control.state(pin.get(), KSSTATE_PAUSE);
    control.state(pin.get(), KSSTATE_ACQUIRE);
    control.state(pin.get(), KSSTATE_STOP);
    control.event(pin.get(), KSPROPERTY_RTAUDIO_UNREGISTER_NOTIFICATION_EVENT, notification.get());
}

} // namespace slate_capture
