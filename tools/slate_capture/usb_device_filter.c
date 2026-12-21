/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "usb_device.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <stdio.h>
#include <wchar.h>

HDEVINFO SlateCaptureInterfaces(const GUID* category) {
    // USB Audio Control function of Slate's private test composite identity.
    wchar_t slateAudioDevice[36];
    const int length = _snwprintf(slateAudioDevice, ARRAYSIZE(slateAudioDevice),
                                  L"USB\\VID_%04X&PID_%04X&MI_%02X\\",
                                  (unsigned)SLATE_USB_TEST_VID,
                                  (unsigned)SLATE_USB_TEST_PID,
                                  (unsigned)SLATE_USB_AUDIO_CONTROL_INTERFACE);
    if (length <= 0 || (size_t)length >= ARRAYSIZE(slateAudioDevice))
        return INVALID_HANDLE_VALUE;
    HDEVINFO usb = SetupDiGetClassDevsW(NULL, L"USB", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (usb == INVALID_HANDLE_VALUE)
        return INVALID_HANDLE_VALUE;

    HDEVINFO capture = SetupDiCreateDeviceInfoList(NULL, NULL);
    if (capture != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA item = {0};
        item.cbSize = sizeof(item);
        for (DWORD index = 0; SetupDiEnumDeviceInfo(usb, index, &item); ++index) {
            wchar_t instance[MAX_DEVICE_ID_LEN];
            if (SetupDiGetDeviceInstanceIdW(usb, &item, instance, ARRAYSIZE(instance), NULL) &&
                _wcsnicmp(instance, slateAudioDevice, (size_t)length) == 0) {
                SetupDiGetClassDevsExW(category, instance, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE,
                                      capture, NULL, NULL);
            }
        }
    }
    SetupDiDestroyDeviceInfoList(usb);
    return capture;
}
