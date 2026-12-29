/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "audio_driver.h"

#include "usb_device.h"
#include "usb_names.h"

#include <ksmedia.h>
#include <initguid.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <setupapi.h>

#include <cwchar>
#include <iterator>
#include <vector>

namespace slate_capture {
namespace {

HANDLE validHandle(HANDLE handle) { return handle == INVALID_HANDLE_VALUE ? nullptr : handle; }

struct DeviceListCloser {
    void operator()(HDEVINFO list) const noexcept { SetupDiDestroyDeviceInfoList(list); }
};
using DeviceList = std::unique_ptr<void, DeviceListCloser>;

// Other devices may use the same test VID/PID, so the product name has to match as well.
bool reportsSlateName(HDEVINFO devices, SP_DEVINFO_DATA& device) {
    constexpr wchar_t productName[] = L"" SLATE_USB_PRODUCT_NAME;
    wchar_t name[std::size(productName)];
    DEVPROPTYPE type = 0;
    return SetupDiGetDevicePropertyW(devices, &device, &DEVPKEY_Device_BusReportedDeviceDesc, &type,
                                     reinterpret_cast<BYTE*>(name), sizeof(name), nullptr, 0) &&
           type == DEVPROP_TYPE_STRING && std::wcscmp(name, productName) == 0;
}

DeviceList captureInterfaces() {
    wchar_t prefix[MAX_DEVICE_ID_LEN];
    const auto length = std::swprintf(prefix, std::size(prefix), L"USB\\VID_%04X&PID_%04X&MI_%02X\\",
                                      static_cast<unsigned>(SLATE_USB_TEST_VID), static_cast<unsigned>(SLATE_USB_TEST_PID),
                                      static_cast<unsigned>(SLATE_USB_AUDIO_CONTROL_INTERFACE));
    if (length <= 0)
        return nullptr;
    const DeviceList usb(validHandle(SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES)));
    DeviceList capture(validHandle(SetupDiCreateDeviceInfoList(nullptr, nullptr)));
    if (!usb || !capture)
        return nullptr;
    SP_DEVINFO_DATA item{};
    item.cbSize = sizeof(item);
    for (DWORD index = 0; SetupDiEnumDeviceInfo(usb.get(), index, &item); ++index) {
        wchar_t instance[MAX_DEVICE_ID_LEN];
        if (SetupDiGetDeviceInstanceIdW(usb.get(), &item, instance, MAX_DEVICE_ID_LEN, nullptr) &&
            _wcsnicmp(instance, prefix, static_cast<std::size_t>(length)) == 0 &&
            reportsSlateName(usb.get(), item))
            SetupDiGetClassDevsExW(&KSCATEGORY_CAPTURE, instance, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE,
                                   capture.get(), nullptr, nullptr);
    }
    return capture;
}

class WindowsAudioDriver final : public AudioDriver {
public:
    const wchar_t* lockName() const override { return L"Local\\Slate Capture USB Audio"; }

    Search find(std::wstring& path) override {
        const auto list = captureInterfaces();
        const HDEVINFO set = list.get();
        if (!set)
            return Search::none;
        SP_DEVICE_INTERFACE_DATA item{};
        item.cbSize = sizeof(item);
        unsigned found = 0;
        for (DWORD index = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &KSCATEGORY_CAPTURE, index, &item); ++index) {
            DWORD bytes = 0;
            SetupDiGetDeviceInterfaceDetailW(set, &item, nullptr, 0, &bytes, nullptr);
            if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W))
                continue;
            std::vector<BYTE> storage(bytes);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
            detail->cbSize = sizeof(*detail);
            if (SetupDiGetDeviceInterfaceDetailW(set, &item, detail, bytes, nullptr, nullptr)) {
                path = detail->DevicePath;
                ++found;
            }
        }
        return found == 0 ? Search::none : found == 1 ? Search::one : Search::many;
    }

    HANDLE open(const std::wstring& path) override {
        return validHandle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_OVERLAPPED, nullptr));
    }

    HANDLE createPin(HANDLE filter, KSPIN_CONNECT& connect) override {
        HANDLE pin = nullptr;
        return KsCreatePin(filter, &connect, GENERIC_READ | GENERIC_WRITE, &pin) == ERROR_SUCCESS
            ? validHandle(pin) : nullptr;
    }

    bool submit(HANDLE target, void* in, DWORD inBytes, void* out, DWORD outBytes, OVERLAPPED& overlapped) override {
        return DeviceIoControl(target, IOCTL_KS_PROPERTY, in, inBytes, out, outBytes, nullptr, &overlapped) != FALSE;
    }

    void cancel(HANDLE target, OVERLAPPED& overlapped) override { CancelIoEx(target, &overlapped); }
    void close(HANDLE handle) override { CloseHandle(handle); }
};

} // namespace

AudioDriver& windowsAudioDriver() {
    static WindowsAudioDriver driver;
    return driver;
}

} // namespace slate_capture
