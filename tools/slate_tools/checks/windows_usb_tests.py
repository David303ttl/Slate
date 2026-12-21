# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""ROM device discovery and selection through recording Registry/SetupAPI adapters."""

from contextlib import ExitStack, contextmanager, nullcontext
import ctypes as c
import sys
from types import SimpleNamespace
from unittest.mock import patch
import uuid

from slate_tools.device import windows_usb as usb

SERIAL_FIRST = "111111111111"
SERIAL_SECOND = "222222222222"
GUID_FIRST = "{ABCDEF12-2222-3333-4444-555555555555}"
GUID_SECOND = "{66666666-7777-8888-9999-AAAAAAAAAAAA}"


def device_path(serial, guid=GUID_FIRST):
    return "\\\\?\\usb#vid_0483&pid_df11#" + serial + "#" + guid


def windows_error(code):
    error = OSError(code, "recorded Windows failure")
    error.winerror = code
    return error


class Function:
    def __init__(self, call):
        self.call = call

    def __call__(self, *arguments):
        return self.call(*arguments)


class Enumeration:
    HKEY_LOCAL_MACHINE = 1
    REG_SZ = 1
    REG_MULTI_SZ = 7

    def __init__(self, entries, present):
        self.entries = entries
        self.present = {str(uuid.UUID(guid)): paths for guid, paths in present.items()}
        self.last_error = 0
        self.failure = None
        self.handles = {}
        self.closed = []
        self.library = SimpleNamespace(**{
            "SetupDiGetClassDevsW": Function(self.get_set),
            "SetupDiEnumDeviceInterfaces": Function(self.enumerate_interface),
            "SetupDiGetDeviceInterfaceDetailW": Function(self.get_detail),
            "SetupDiDestroyDeviceInfoList": Function(self.destroy),
        })

    def OpenKey(self, _root, name):
        if self.entries is None:
            raise FileNotFoundError(name)
        if name == usb.DEVICE_REGISTRY_PREFIX:
            return nullcontext(None)
        serial = name.removeprefix(usb.DEVICE_REGISTRY_PREFIX + "\\").removesuffix("\\Device Parameters")
        if serial not in self.entries or self.entries[serial] is None:
            raise FileNotFoundError(name)
        return nullcontext(serial)

    def EnumKey(self, _root, index):
        if self.failure == "registry":
            raise windows_error(5)
        if index >= len(self.entries):
            raise windows_error(259)
        return list(self.entries)[index]

    def QueryValueEx(self, serial, name):
        if self.failure == "registry-value":
            raise windows_error(5)
        if name not in self.entries[serial]:
            raise FileNotFoundError(name)
        return self.entries[serial][name]

    def get_set(self, guid, _enumerator, _window, flags):
        assert flags == 0x12
        if self.failure == "open":
            self.last_error = 5
            return c.c_void_p(-1).value
        identity = str(uuid.UUID(bytes_le=bytes(guid._obj.data)))
        handle = len(self.handles) + 1
        self.handles[handle] = self.present.get(identity, [])
        return handle

    def enumerate_interface(self, handle, _device, _guid, index, interface):
        if self.failure == "enumerate" or index >= len(self.handles[handle]):
            self.last_error = 5 if self.failure == "enumerate" else 259
            return 0
        interface._obj.reserved = index
        return 1

    def get_detail(self, handle, interface, buffer, _size, required, _device):
        path = self.handles[handle][interface._obj.reserved]
        text = c.create_unicode_buffer(path)
        if buffer is None:
            required._obj.value = 3 if self.failure == "detail-length" else c.sizeof(usb.w.DWORD) + c.sizeof(text)
            self.last_error = 122
            return 0
        if self.failure == "detail-read":
            self.last_error = 5
            return 0
        # Use the host ctypes widths: the fixture tests discovery, not a foreign Windows ABI.
        c.memmove(c.addressof(buffer) + c.sizeof(usb.w.DWORD), text, c.sizeof(text))
        return 1

    def destroy(self, handle):
        assert handle not in self.closed
        self.closed.append(handle)
        return 1

    @contextmanager
    def bound(self):
        with ExitStack() as patches:
            patches.enter_context(patch.object(usb.os, "name", "nt"))
            patches.enter_context(patch.dict(sys.modules, {"winreg": self}))
            patches.enter_context(patch.object(usb.c, "WinDLL", return_value=self.library, create=True))
            patches.enter_context(patch.object(usb.c, "get_last_error", lambda: self.last_error, create=True))
            patches.enter_context(patch.object(usb.c, "WinError", windows_error, create=True))
            patches.enter_context(patch.object(usb.c, "FormatError", lambda _: "recorded Windows failure", create=True))
            yield
        assert set(self.closed) == set(self.handles), "SetupAPI device-info handle leaked"


def rejects(action):
    try:
        action()
    except (ValueError, RuntimeError, OSError) as error:
        return error
    raise AssertionError("invalid or ambiguous ROM discovery was accepted")


def run():
    path_first = device_path(SERIAL_FIRST)
    path_second = device_path(SERIAL_SECOND, GUID_SECOND)
    singular = {"DeviceInterfaceGUID": (GUID_FIRST, 1)}
    plural = {"DeviceInterfaceGUIDs": ([GUID_FIRST], 7)}
    checks = 0

    for values in (singular, plural, {**singular, "DeviceInterfaceGUIDs": ([GUID_FIRST.lower(), GUID_FIRST], 7)}):
        fixture = Enumeration({SERIAL_FIRST: values}, {GUID_FIRST: [path_first]})
        with fixture.bound():
            assert usb.device_paths() == [path_first]
        assert len(fixture.handles) == 1, "duplicate interface GUIDs were enumerated twice"
        checks += 1

    # Both registry forms contribute; do not treat the singular value as a fallback only.
    fixture = Enumeration({SERIAL_FIRST: {**singular, "DeviceInterfaceGUIDs": ([GUID_SECOND], 7)}},
                          {GUID_SECOND: [device_path(SERIAL_FIRST, GUID_SECOND)]})
    with fixture.bound():
        assert usb.device_paths() == [device_path(SERIAL_FIRST, GUID_SECOND)]
    assert len(fixture.handles) == 2
    checks += 1

    fixture = Enumeration({SERIAL_FIRST: singular}, {GUID_FIRST: [path_first]})
    with fixture.bound(), patch.object(usb, "ControlDevice") as opened, \
            patch.object(usb.descriptors, "device_identity", return_value=dict(
                vendor=0x0483, product=0xDF11, serial=SERIAL_FIRST)):
        assert usb.open_device() is opened.return_value
        opened.assert_called_once_with(path_first)
    checks += 1

    fixture = Enumeration({SERIAL_FIRST: singular,
                           SERIAL_SECOND: {"DeviceInterfaceGUIDs": ([GUID_SECOND], 7)}},
                          {GUID_FIRST: [path_first], GUID_SECOND: [path_second]})
    with fixture.bound(), patch.object(usb, "ControlDevice") as opened:
        assert usb.device_paths() == sorted([path_first, path_second])
        error = rejects(usb.open_device)
        assert isinstance(error, RuntimeError) and "found 2" in str(error)
        opened.assert_not_called()
    checks += 1

    for entries in (None, {}, {SERIAL_FIRST: None}, {SERIAL_FIRST: {}},
                    {SERIAL_FIRST: plural}, {SERIAL_FIRST: {"DeviceInterfaceGUIDs": ([], 7)}}):
        fixture = Enumeration(entries, {})
        with fixture.bound(), patch.object(usb, "ControlDevice") as opened:
            rejects(usb.open_device)
            opened.assert_not_called()
        checks += 1

    fixture = Enumeration({SERIAL_FIRST: plural}, {GUID_FIRST: [path_first,
        device_path(SERIAL_SECOND), path_first.replace("vid_0483", "vid_1234")]})
    with fixture.bound():
        assert usb.device_paths() == [path_first]
    checks += 1

    malformed = (
        {"DeviceInterfaceGUID": (GUID_FIRST, 7)},
        {"DeviceInterfaceGUID": ([GUID_FIRST], 1)},
        {"DeviceInterfaceGUID": ("", 1)},
        {"DeviceInterfaceGUID": ("invalid-guid", 1)},
        {"DeviceInterfaceGUIDs": ([GUID_FIRST], 1)},
        {"DeviceInterfaceGUIDs": (GUID_FIRST, 7)},
        {"DeviceInterfaceGUIDs": ([GUID_FIRST, 3], 7)},
        {**singular, "DeviceInterfaceGUIDs": (["invalid-guid"], 7)},
    )
    for values in malformed:
        fixture = Enumeration({SERIAL_FIRST: values}, {GUID_FIRST: [path_first]})
        with fixture.bound(), patch.object(usb, "ControlDevice") as opened:
            rejects(usb.open_device)
            opened.assert_not_called()
        checks += 1

    for failure in ("registry", "registry-value", "open", "enumerate", "detail-length", "detail-read"):
        fixture = Enumeration({SERIAL_FIRST: plural}, {GUID_FIRST: [path_first]})
        fixture.failure = failure
        with fixture.bound(), patch.object(usb, "ControlDevice") as opened:
            rejects(usb.open_device)
            opened.assert_not_called()
        checks += 1

    for entries, present in (({SERIAL_FIRST: plural, SERIAL_SECOND: plural}, {}),
                             ({SERIAL_FIRST: plural}, {GUID_FIRST: [path_first, path_first]})):
        fixture = Enumeration(entries, present)
        with fixture.bound(), patch.object(usb, "MAX_PRESENT_INTERFACES", 2):
            rejects(usb.device_paths)
        checks += 1

    print(f"PASS WinUSB discovery: {checks} registry, presence, selection and bounded cleanup checks; hardware NOT RUN")
