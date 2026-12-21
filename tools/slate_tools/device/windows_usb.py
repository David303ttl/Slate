# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Windows WinUSB control transfers; no third-party Python or programmer dependency."""

import ctypes as c
import os
import uuid

if os.name == "nt":
    from ctypes import wintypes as w
else:
    class _DummyWintypes:
        DWORD = c.c_uint32
        WORD = c.c_uint16
        ULONG = c.c_ulong
        BOOL = c.c_int
        HANDLE = c.c_void_p
        HWND = c.c_void_p
        LPCWSTR = c.c_wchar_p
    w = _DummyWintypes

from slate_tools.device import usb_descriptors as descriptors

USB_VENDOR_ID = 0x0483
USB_PRODUCT_ID = 0xDF11
TRANSFER_TIMEOUT_MS = 5000
MAX_CONTROL_BYTES = 4096
ERROR_NO_MORE_ITEMS = 259
ERROR_INSUFFICIENT_BUFFER = 122
DIGCF_PRESENT_INTERFACE = 0x12
GENERIC_READ_WRITE = 0xC0000000
SHARE_READ_WRITE = 3
OPEN_EXISTING = 3
FILE_FLAG_OVERLAPPED = 0x40000000
PIPE_TRANSFER_TIMEOUT = 3
GUID_SIZE_BYTES = 16
MAX_PRESENT_INTERFACES = 256
MAX_INTERFACE_DETAIL_BYTES = 8192
DETAIL_HEADER_64_BYTES = 8
DETAIL_HEADER_32_BYTES = 6
DEVICE_REGISTRY_PREFIX = f"SYSTEM\\CurrentControlSet\\Enum\\USB\\VID_{USB_VENDOR_ID:04X}&PID_{USB_PRODUCT_ID:04X}"


def driver_identity(serial):
    import winreg
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, DEVICE_REGISTRY_PREFIX + "\\" + serial) as key:
        service = winreg.QueryValueEx(key, "Service")[0]
        driver = winreg.QueryValueEx(key, "Driver")[0]
    if service.lower() != "winusb":
        raise RuntimeError("selected ROM device is not bound to WinUSB")
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Control\\Class\\" + driver) as key:
        return dict(service=service, provider=winreg.QueryValueEx(key, "ProviderName")[0],
                    version=winreg.QueryValueEx(key, "DriverVersion")[0],
                    inf=winreg.QueryValueEx(key, "InfPath")[0])


class Guid(c.Structure):
    _fields_ = [("data", c.c_ubyte * GUID_SIZE_BYTES)]

    @classmethod
    def parse(cls, value):
        return cls((c.c_ubyte * GUID_SIZE_BYTES).from_buffer_copy(uuid.UUID(value).bytes_le))


class InterfaceData(c.Structure):
    _fields_ = [("size", w.DWORD), ("guid", Guid), ("flags", w.DWORD), ("reserved", c.c_size_t)]


class SetupPacket(c.LittleEndianStructure):
    _pack_ = 1
    _fields_ = [("request_type", c.c_ubyte), ("request", c.c_ubyte),
                ("value", c.c_ushort), ("index", c.c_ushort), ("length", c.c_ushort)]


def _function(library, name, result, arguments):
    function = getattr(library, name)
    function.restype, function.argtypes = result, arguments
    return function


def _checked(result, operation):
    if not result:
        raise OSError(c.get_last_error(), operation + ": " + c.FormatError(c.get_last_error()))
    return result


def _interface_guids(registry, key):
    guids = set()
    for name, expected_type in (("DeviceInterfaceGUID", registry.REG_SZ),
                                ("DeviceInterfaceGUIDs", registry.REG_MULTI_SZ)):
        try:
            value, value_type = registry.QueryValueEx(key, name)
        except FileNotFoundError:
            continue
        values = [value] if expected_type == registry.REG_SZ else value
        if (value_type != expected_type or not isinstance(values, list)
                or any(not isinstance(item, str) for item in values)):
            raise RuntimeError(f"invalid ROM WinUSB {name} registry value")
        guids.update(str(uuid.UUID(item)) for item in values)
    return sorted(guids)


def device_paths():
    """Enumerate every present compatible ROM interface without selecting one by identity."""
    if os.name != "nt":
        raise RuntimeError("WinUSB transport requires Windows")
    import winreg
    serials = []
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, DEVICE_REGISTRY_PREFIX) as root:
            for index in range(MAX_PRESENT_INTERFACES):
                try:
                    serials.append(winreg.EnumKey(root, index))
                except OSError as error:
                    if getattr(error, "winerror", None) == ERROR_NO_MORE_ITEMS:
                        break
                    raise
            else:
                raise RuntimeError("ROM device registry enumeration exceeded bound")
    except FileNotFoundError:
        return []
    api = c.WinDLL("setupapi", use_last_error=True)
    get_set = _function(api, "SetupDiGetClassDevsW", w.HANDLE,
                        [c.POINTER(Guid), w.LPCWSTR, w.HWND, w.DWORD])
    enumerate_interface = _function(api, "SetupDiEnumDeviceInterfaces", w.BOOL,
                        [w.HANDLE, c.c_void_p, c.POINTER(Guid), w.DWORD, c.POINTER(InterfaceData)])
    get_detail = _function(api, "SetupDiGetDeviceInterfaceDetailW", w.BOOL,
                        [w.HANDLE, c.POINTER(InterfaceData), c.c_void_p, w.DWORD,
                         c.POINTER(w.DWORD), c.c_void_p])
    destroy = _function(api, "SetupDiDestroyDeviceInfoList", w.BOOL, [w.HANDLE])
    paths = set()
    for serial in serials:
        key_name = DEVICE_REGISTRY_PREFIX + "\\" + serial + "\\Device Parameters"
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key_name) as key:
                guids = _interface_guids(winreg, key)
        except FileNotFoundError:
            continue
        for value in guids:
            guid = Guid.parse(value)
            handle = get_set(c.byref(guid), None, None, DIGCF_PRESENT_INTERFACE)
            if handle == c.c_void_p(-1).value:
                raise c.WinError(c.get_last_error())
            try:
                for index in range(MAX_PRESENT_INTERFACES):
                    interface = InterfaceData()
                    interface.size = c.sizeof(interface)
                    if not enumerate_interface(handle, None, c.byref(guid), index, c.byref(interface)):
                        if c.get_last_error() == ERROR_NO_MORE_ITEMS:
                            break
                        raise c.WinError(c.get_last_error())
                    size = w.DWORD()
                    get_detail(handle, c.byref(interface), None, 0, c.byref(size), None)
                    if (c.get_last_error() != ERROR_INSUFFICIENT_BUFFER
                            or not DETAIL_HEADER_32_BYTES <= size.value <= MAX_INTERFACE_DETAIL_BYTES):
                        raise RuntimeError("invalid USB interface detail length")
                    buffer = c.create_string_buffer(size.value)
                    c.cast(buffer, c.POINTER(w.DWORD))[0] = (
                        DETAIL_HEADER_64_BYTES if c.sizeof(c.c_void_p) == c.sizeof(c.c_uint64)
                        else DETAIL_HEADER_32_BYTES)
                    _checked(get_detail(handle, c.byref(interface), buffer, size.value, None, None),
                             "read USB interface detail")
                    path = c.wstring_at(c.addressof(buffer) + c.sizeof(w.DWORD))
                    if (f"#vid_{USB_VENDOR_ID:04x}&pid_{USB_PRODUCT_ID:04x}#" in path.lower()
                            and f"#{serial.lower()}#" in path.lower()):
                        paths.add(path)
                else:
                    raise RuntimeError("USB interface enumeration exceeded bound")
            finally:
                destroy(handle)
    return sorted(paths)


class ControlDevice:
    def __init__(self, path):
        kernel = c.WinDLL("kernel32", use_last_error=True)
        usb = c.WinDLL("winusb", use_last_error=True)
        create = _function(kernel, "CreateFileW", w.HANDLE,
                           [w.LPCWSTR, w.DWORD, w.DWORD, c.c_void_p, w.DWORD, w.DWORD, w.HANDLE])
        self._close = _function(kernel, "CloseHandle", w.BOOL, [w.HANDLE])
        initialize = _function(usb, "WinUsb_Initialize", w.BOOL, [w.HANDLE, c.POINTER(w.HANDLE)])
        self._free = _function(usb, "WinUsb_Free", w.BOOL, [w.HANDLE])
        self._control = _function(usb, "WinUsb_ControlTransfer", w.BOOL,
                                 [w.HANDLE, SetupPacket, c.c_void_p, w.ULONG,
                                  c.POINTER(w.ULONG), c.c_void_p])
        self._alternate = _function(usb, "WinUsb_SetCurrentAlternateSetting", w.BOOL,
                                    [w.HANDLE, c.c_ubyte])
        policy = _function(usb, "WinUsb_SetPipePolicy", w.BOOL,
                           [w.HANDLE, c.c_ubyte, w.ULONG, w.ULONG, c.c_void_p])
        self.file = create(path, GENERIC_READ_WRITE, SHARE_READ_WRITE, None, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, None)
        self.handle = w.HANDLE()
        if self.file == c.c_void_p(-1).value:
            raise c.WinError(c.get_last_error())
        try:
            _checked(initialize(self.file, c.byref(self.handle)), "initialize WinUSB")
            timeout = w.ULONG(TRANSFER_TIMEOUT_MS)
            _checked(policy(self.handle, 0, PIPE_TRANSFER_TIMEOUT, c.sizeof(timeout), c.byref(timeout)),
                     "set control transfer timeout")
        except BaseException:
            self.close()
            raise

    def close(self):
        if self.handle:
            self._free(self.handle)
            self.handle = w.HANDLE()
        if self.file is not None:
            self._close(self.file)
            self.file = None

    def control(self, request_type, request, value=0, index=0, data=b"", length=0):
        incoming = bool(request_type & descriptors.REQUEST_IN)
        size = length if incoming else len(data)
        if not 0 <= size <= MAX_CONTROL_BYTES:
            raise ValueError("control transfer exceeds host bound")
        buffer = (c.c_ubyte * size)()
        if not incoming and size:
            buffer[:] = data
        actual = w.ULONG()
        packet = SetupPacket(request_type, request, value, index, size)
        _checked(self._control(self.handle, packet, buffer, size, c.byref(actual), None),
                 f"USB control request {request:#x}")
        if actual.value > size or (not incoming and actual.value != size):
            raise RuntimeError("short or invalid USB control write")
        return bytes(buffer[:actual.value])

    def alternate(self, number):
        _checked(self._alternate(self.handle, number), "select DFU alternate")

    def descriptor(self, kind, index=0, language=0, length=descriptors.MAX_STRING_BYTES):
        return self.control(descriptors.REQUEST_IN, descriptors.GET_DESCRIPTOR,
                            (kind << descriptors.DESCRIPTOR_TYPE_SHIFT) | index, language, length=length)

    def string(self, index):
        data = self.descriptor(descriptors.STRING_TYPE, index, descriptors.ENGLISH_US_LANGUAGE)
        if (len(data) < descriptors.HEADER.size
                or descriptors.HEADER.unpack_from(data) != (len(data), descriptors.STRING_TYPE)):
            raise RuntimeError("invalid USB string descriptor")
        return data[descriptors.HEADER.size:].decode("utf-16-le")


def open_device():
    paths = device_paths()
    if len(paths) != 1:
        raise RuntimeError(f"expected exactly one present ROM device, found {len(paths)}")
    device = ControlDevice(paths[0])
    try:
        identity = descriptors.device_identity(device)
        if (identity["vendor"], identity["product"]) != (USB_VENDOR_ID, USB_PRODUCT_ID):
            raise RuntimeError("wrong USB ROM device descriptor")
        if not identity["serial"] or not identity["serial"].isalnum():
            raise RuntimeError("ROM USB descriptor has an invalid serial identity")
        return device
    except BaseException:
        device.close()
        raise
