/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "capture.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace slate_capture;

constexpr std::size_t packetFrames = 192;
constexpr std::size_t packets = 2;
constexpr DWORD packetMs = 4;
constexpr DWORD renewMs = 10;
constexpr DWORD connectMs = 6000;
constexpr DWORD quickMs = 500;
constexpr DWORD toleranceMs = 500;
constexpr DWORD lateMs = 400;
constexpr ULONG_PTR statusCancelled = 0xC0000120;

enum class Reply { answer, late, waitForCancel, ignoreCancel, refuse };

struct Fault {
    const GUID* set;
    ULONG id;
    KSSTATE state = KSSTATE_STOP;
    bool matches(const KSPROPERTY& property, const void* value) const {
        return property.Id == id && IsEqualGUID(property.Set, *set) &&
               (!IsEqualGUID(*set, KSPROPSETID_Connection) || *static_cast<const KSSTATE*>(value) == state);
    }
};

const Fault pinCount{&KSPROPSETID_Pin, KSPROPERTY_PIN_CTYPES};
const Fault mapping{&KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION};
const Fault running{&KSPROPSETID_Connection, KSPROPERTY_CONNECTION_STATE, KSSTATE_RUN};
const Fault reading{&KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_GETREADPACKET};
const Fault stopping{&KSPROPSETID_Connection, KSPROPERTY_CONNECTION_STATE, KSSTATE_STOP};

class FakeDriver final : public AudioDriver {
public:
    FakeDriver() {
        static std::atomic<unsigned> count{0};
        name_ = L"Local\\Slate Capture test " + std::to_wstring(GetCurrentProcessId()) + L" " +
                std::to_wstring(++count);
        pump_ = std::thread([this] {
            while (!isDone) {
                {
                    const std::lock_guard lock(mutex_);
                    if (notification_ && isPlugged)
                        SetEvent(notification_);
                }
                Sleep(packetMs);
            }
        });
    }
    ~FakeDriver() override {
        isDone = true;
        pump_.join();
        for (auto& reply : late_)
            reply.join();
        CloseHandle(unblocked);
    }

    const wchar_t* lockName() const override { return name_.c_str(); }
    Search find(std::wstring& path) override {
        path = L"fake";
        return !isPlugged ? Search::none : isAmbiguous ? Search::many : Search::one;
    }
    HANDLE open(const std::wstring&) override {
        ++opened;
        return newHandle();
    }
    HANDLE createPin(HANDLE, KSPIN_CONNECT&) override {
        if (isPinBlocked) {
            isInPin = true;
            WaitForSingleObject(unblocked, INFINITE);
        }
        return newHandle();
    }
    void close(HANDLE) override { --openHandles; }

    bool submit(HANDLE, void* in, DWORD, void* out, DWORD, OVERLAPPED& overlapped) override {
        const auto& property = *static_cast<const KSPROPERTY*>(in);
        const std::lock_guard lock(mutex_);
        const auto wanted = reply_ != Reply::answer && fault_.matches(property, out) ? reply_ : Reply::answer;
        if (!isPlugged || wanted == Reply::refuse) {
            SetLastError(ERROR_GEN_FAILURE);
            return false;
        }
        answer(property, in, out);
        if (wanted == Reply::answer)
            return true;
        ++faults;
        overlapped.Internal = STATUS_PENDING;
        pending_ = &overlapped;
        if (wanted == Reply::late)
            late_.emplace_back([this] {
                Sleep(lateMs);
                finish(0);
            });
        SetLastError(ERROR_IO_PENDING);
        return false;
    }
    void cancel(HANDLE, OVERLAPPED&) override {
        ++cancels;
        bool isIgnored;
        {
            const std::lock_guard lock(mutex_);
            isIgnored = reply_ == Reply::ignoreCancel;
        }
        if (!isIgnored)
            finish(statusCancelled);
    }

    void finish(ULONG_PTR status) {
        const std::lock_guard lock(mutex_);
        if (auto* const request = std::exchange(pending_, nullptr)) {
            const HANDLE done = request->hEvent;
            request->Internal = status;
            SetEvent(done);
        }
    }
    void setFault(Reply reply, const Fault& fault = pinCount) {
        const std::lock_guard lock(mutex_);
        reply_ = reply;
        fault_ = fault;
    }

    const HANDLE unblocked = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<bool> isPlugged{true};
    std::atomic<bool> isAmbiguous{false};
    std::atomic<bool> hasEndlessData{false};
    std::atomic<bool> isPinBlocked{false};
    std::atomic<bool> isInPin{false};
    std::atomic<bool> isDone{false};
    std::atomic<int> openHandles{0};
    std::atomic<int> opened{0};
    std::atomic<int> delivered{0};
    std::atomic<int> faults{0};
    std::atomic<int> cancels{0};

private:
    HANDLE newHandle() {
        ++openHandles;
        return reinterpret_cast<HANDLE>(this);
    }

    void answer(const KSPROPERTY& property, const void* in, void* out) {
        if (IsEqualGUID(property.Set, KSPROPSETID_Pin)) {
            if (property.Id == KSPROPERTY_PIN_CTYPES)
                *static_cast<ULONG*>(out) = 1;
            else if (property.Id == KSPROPERTY_PIN_DATAFLOW)
                *static_cast<KSPIN_DATAFLOW*>(out) = KSPIN_DATAFLOW_OUT;
            else
                *static_cast<KSPIN_COMMUNICATION*>(out) = KSPIN_COMMUNICATION_SINK;
        } else if (IsEqualGUID(property.Set, KSPROPSETID_RtAudio)) {
            if (property.Id == KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION) {
                auto& buffer = *static_cast<KSRTAUDIO_BUFFER*>(out);
                buffer.BufferAddress = audio_.data();
                buffer.ActualBufferSize = static_cast<ULONG>(sizeof(audio_));
            } else if (property.Id == KSPROPERTY_RTAUDIO_REGISTER_NOTIFICATION_EVENT) {
                notification_ = static_cast<const KSRTAUDIO_NOTIFICATION_EVENT_PROPERTY*>(in)->NotificationEvent;
            } else if (property.Id == KSPROPERTY_RTAUDIO_UNREGISTER_NOTIFICATION_EVENT) {
                notification_ = nullptr;
            } else {
                auto& packet = *static_cast<KSRTAUDIO_GETREADPACKET_INFO*>(out);
                packet.PacketNumber = packet_++;
                ++delivered;
                packet.MoreData = hasEndlessData;
            }
        }
    }

    std::wstring name_;
    std::mutex mutex_;
    Reply reply_ = Reply::answer;
    Fault fault_ = pinCount;
    OVERLAPPED* pending_ = nullptr;
    HANDLE notification_ = nullptr;
    ULONG packet_ = 0;
    std::array<std::int16_t, packets * packetFrames * channelCount> audio_{};
    std::vector<std::thread> late_;
    std::thread pump_;
};

std::atomic<unsigned> failures{0};

void expect(const std::string& name, bool passed) {
    if (!passed) {
        std::fprintf(stderr, "FAIL %s\n", name.c_str());
        ++failures;
    }
}

template <class Condition>
bool wait(Capture* live, DWORD timeoutMs, Condition condition) {
    const auto started = GetTickCount64();
    while (!condition()) {
        if (GetTickCount64() - started > timeoutMs)
            return false;
        if (live)
            live->request(true);
        Sleep(renewMs);
    }
    return true;
}

bool connects(Capture& capture) {
    return wait(&capture, connectMs, [&] { return capture.status() == Status::connected; });
}

// Renders one block per delivered packet once the buffer has filled.
bool playsWithoutErrors(FakeDriver& driver, Capture& capture) {
    std::array<float, packetFrames> left, right;
    int played = 0;
    bool isPlaying = false;
    wait(&capture, quickMs, [&] {
        for (const int delivered = driver.delivered; played < delivered; ++played) {
            const bool wasPlaying = isPlaying;
            isPlaying = capture.render(true, left.data(), right.data(), packetFrames, 1.0f) != 0;
            if (!wasPlaying)
                played = delivered - 1;
        }
        return false;
    });
    return isPlaying && capture.errors() == 0;
}

DWORD timeToStop(Capture& capture) {
    const auto started = GetTickCount64();
    capture.stop();
    return static_cast<DWORD>(GetTickCount64() - started);
}

void releasesOnRequest() {
    FakeDriver driver;
    Capture capture(driver);
    capture.start();
    expect("the input stays closed until it is requested",
           !wait(nullptr, quickMs, [&] { return driver.opened != 0; }));
    expect("the input connects", connects(capture));
    expect("a steady stream plays without errors", playsWithoutErrors(driver, capture));
    capture.request(false);
    expect("the input closes when processing stops",
           wait(nullptr, quickMs, [&] { return driver.openHandles == 0 && capture.status() == Status::idle; }));
    expect("the input connects again", connects(capture));
    expect("the input closes when requests end",
           wait(nullptr, static_cast<DWORD>(StreamRequest::lifetimeMs) + toleranceMs, [&] { return driver.openHandles == 0; }));
    expect("the input connects after requests resume", connects(capture));
    expect("a healthy stream stops at once", timeToStop(capture) < quickMs);
    expect("stopping closes the input", driver.openHandles == 0);
    capture.start();
    expect("a stopped capture starts again", connects(capture));
}

void reportsDevices() {
    FakeDriver driver;
    driver.isPlugged = false;
    Capture capture(driver);
    capture.start();
    expect("a missing unit is waited for",
           wait(&capture, quickMs, [&] { return capture.status() == Status::waiting; }));
    driver.isPlugged = true;
    driver.isAmbiguous = true;
    expect("two units are reported", wait(&capture, connectMs, [&] { return capture.status() == Status::ambiguous; }));
    driver.isAmbiguous = false;
    expect("one unit connects", connects(capture));
    driver.isPlugged = false;
    expect("an unplugged unit is closed",
           wait(&capture, connectMs, [&] { return capture.status() == Status::waiting && driver.openHandles == 0; }));
    driver.isPlugged = true;
    expect("a returning unit connects", connects(capture));
}

void survivesRefusal() {
    FakeDriver driver;
    driver.setFault(Reply::refuse, mapping);
    Capture capture(driver);
    capture.start();
    expect("a refused buffer is reported",
           wait(&capture, connectMs, [&] { return capture.status() == Status::unavailable; }));
    driver.setFault(Reply::answer);
    expect("the input connects after a refusal", connects(capture));
}

void acceptsLateReplies() {
    FakeDriver driver;
    driver.setFault(Reply::late, running);
    Capture capture(driver);
    capture.start();
    expect("a late reply still connects", connects(capture) && driver.faults == 1 && driver.cancels == 0);
}

void cancelsHungRequests(const char* what, const Fault& fault) {
    const std::string name = what;
    FakeDriver driver;
    Capture capture(driver);
    capture.start();
    if (&fault == &stopping)
        expect(name + ": connects first", connects(capture));
    driver.setFault(Reply::waitForCancel, fault);
    if (&fault == &stopping)
        capture.request(false);
    expect(name + ": the request hangs",
           wait(&fault == &stopping ? nullptr : &capture, connectMs, [&] { return driver.faults != 0; }));
    expect(name + ": the input is closed after the timeout",
           wait(nullptr, driverTimeoutMs + toleranceMs, [&] { return driver.openHandles == 0; }));
    expect(name + ": one timeout ends the attempt", driver.faults == 1 && driver.cancels == 1);
    driver.setFault(Reply::answer);
    expect(name + ": recovers", connects(capture));
    driver.faults = 0;
    driver.setFault(Reply::waitForCancel, fault);
    if (&fault == &reading)
        wait(&capture, connectMs, [&] { return driver.faults != 0; });
    expect(name + ": stopping is bounded", timeToStop(capture) < stopTimeoutMs);
    expect(name + ": stopping closes the input", driver.openHandles == 0);
}

void outlivesIgnoredCancel() {
    FakeDriver driver;
    driver.setFault(Reply::ignoreCancel, reading);
    {
        Capture capture(driver);
        capture.start();
        expect("an ignored cancel is reported",
               wait(&capture, connectMs, [&] { return driver.cancels != 0 && capture.status() == Status::unavailable; }));
        expect("the input closes in spite of an ignored cancel", driver.openHandles == 0);
        wait(&capture, 2 * retryMs, [] { return false; });
        expect("an unfinished request blocks another attempt", driver.opened == 1);
        driver.setFault(Reply::answer);
        driver.finish(statusCancelled);
        expect("the input connects once the request ends", connects(capture));
        driver.setFault(Reply::ignoreCancel, reading);
        wait(&capture, connectMs, [&] { return driver.cancels == 2; });
        expect("an ignored cancel does not hold up stopping", timeToStop(capture) < stopTimeoutMs);
    }
    driver.finish(statusCancelled);
}

void abandonsBlockedWorker() {
    FakeDriver driver;
    driver.isPinBlocked = true;
    {
        Capture capture(driver);
        capture.start();
        expect("opening blocks", wait(&capture, connectMs, [&] { return driver.isInPin.load(); }));
        const auto elapsed = timeToStop(capture);
        expect("a blocked worker is left behind on time",
               elapsed + renewMs * 2 >= stopTimeoutMs && elapsed < stopTimeoutMs + toleranceMs);
        capture.start();
        expect("a second worker does not open the input beside it",
               wait(&capture, connectMs, [&] { return capture.status() == Status::busy; }) && driver.opened == 1);
        driver.isPinBlocked = false;
        SetEvent(driver.unblocked);
        expect("the input connects after the first worker ends", connects(capture));
    }
    expect("both workers close the input", wait(nullptr, connectMs, [&] { return driver.openHandles == 0; }));
}

void leavesEndlessData() {
    FakeDriver driver;
    driver.hasEndlessData = true;
    Capture capture(driver);
    capture.start();
    expect("endless data connects", connects(capture));
    expect("endless data does not hold up stopping", timeToStop(capture) < quickMs);
}

} // namespace

SLATE_TEST(driver_failures_stay_bounded) {
    std::vector<std::thread> tests;
    const auto run = [&](auto test) { tests.emplace_back(test); };
    run(releasesOnRequest);
    run(reportsDevices);
    run(survivesRefusal);
    run(acceptsLateReplies);
    run([] { cancelsHungRequests("pin count", pinCount); });
    run([] { cancelsHungRequests("buffer", mapping); });
    run([] { cancelsHungRequests("start", running); });
    run([] { cancelsHungRequests("packet", reading); });
    run([] { cancelsHungRequests("release", stopping); });
    run(outlivesIgnoredCancel);
    run(abandonsBlockedWorker);
    run(leavesEndlessData);
    for (auto& test : tests)
        test.join();
    SLATE_REQUIRE(failures == 0);
}
