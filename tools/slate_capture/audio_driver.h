/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once

#include <windows.h>
#include <winioctl.h>
#include <mmsystem.h>
#include <ks.h>

#include <memory>
#include <string>

namespace slate_capture {

class AudioDriver {
public:
    enum class Search { none, one, many };

    virtual ~AudioDriver() = default;
    virtual const wchar_t* lockName() const = 0;
    virtual Search find(std::wstring& path) = 0;
    virtual HANDLE open(const std::wstring& path) = 0;
    virtual HANDLE createPin(HANDLE filter, KSPIN_CONNECT& connect) = 0;
    virtual bool submit(HANDLE target, void* in, DWORD inBytes, void* out, DWORD outBytes, OVERLAPPED& overlapped) = 0;
    virtual void cancel(HANDLE target, OVERLAPPED& overlapped) = 0;
    virtual void close(HANDLE handle) = 0;
};

AudioDriver& windowsAudioDriver();

struct HandleCloser {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, HandleCloser>;

struct DeviceCloser {
    AudioDriver* driver;
    void operator()(HANDLE handle) const { driver->close(handle); }
};
using DeviceHandle = std::unique_ptr<void, DeviceCloser>;

} // namespace slate_capture
