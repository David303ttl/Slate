# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Platform-dispatched STM32 ROM DFU USB control transport."""

import sys

USB_VENDOR_ID = 0x0483
USB_PRODUCT_ID = 0xDF11
TRANSFER_TIMEOUT_MS = 5000
MAX_CONTROL_BYTES = 4096

WINDOWS_DRIVER_HINT = (
    "No WinUSB-bound STM32 ROM DFU device was found. If Windows lists 'STM32 BOOTLOADER' "
    "without WinUSB, bind WinUSB to USB ID 0483:DF11 once with Zadig, then retry."
)
LINUX_DRIVER_HINT = (
    "No accessible STM32 ROM DFU device (0483:DF11) was found. "
    "Ensure the board is in ROM DFU mode and a udev rule grants access to 0483:DF11."
)


def backend():
    if sys.platform == "win32":
        from slate_tools.device import windows_usb
        return windows_usb
    if sys.platform == "linux":
        from slate_tools.device import linux_usb
        return linux_usb
    raise RuntimeError(f"STM32 ROM DFU USB transport is unsupported on {sys.platform}")


def driver_hint():
    return WINDOWS_DRIVER_HINT if sys.platform == "win32" else LINUX_DRIVER_HINT


def device_paths():
    return backend().device_paths()


def driver_identity(serial):
    return backend().driver_identity(serial)


def open_device():
    return backend().open_device()
