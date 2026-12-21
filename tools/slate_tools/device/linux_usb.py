# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Linux usbfs control transfers for STM32 ROM DFU; no third-party dependency."""

import ctypes as c
import errno
import os
from pathlib import Path
import sys

from slate_tools.device import usb_descriptors as descriptors

USB_VENDOR_ID = 0x0483
USB_PRODUCT_ID = 0xDF11
TRANSFER_TIMEOUT_MS = 5000
MAX_CONTROL_BYTES = 4096
MAX_PRESENT_DEVICES = 256
SYSFS_USB_DEVICES = Path("/sys/bus/usb/devices")
DEVFS_USB_ROOT = Path("/dev/bus/usb")
DFU_INTERFACE_NUMBER = 0
DRIVER_HINT = (
    "No accessible STM32 ROM DFU device (0483:DF11) was found. "
    "Ensure the board is in ROM DFU mode and a udev rule grants access to 0483:DF11."
)

# Linux <asm-generic/ioctl.h> and <linux/usbdevice_fs.h> constants (x86_64 and aarch64).
_IOC_NONE = 0
_IOC_WRITE = 1
_IOC_READ = 2
_USBFS_MAGIC = ord("U")


def _ioc(direction, magic, number, size):
    return (direction << 30) | (size << 16) | (magic << 8) | number


class CtrlTransfer(c.Structure):
    _fields_ = [
        ("request_type", c.c_uint8),
        ("request", c.c_uint8),
        ("value", c.c_uint16),
        ("index", c.c_uint16),
        ("length", c.c_uint16),
        ("timeout", c.c_uint32),
        ("data", c.c_void_p),
    ]


class SetInterface(c.Structure):
    _fields_ = [
        ("interface", c.c_uint),
        ("altsetting", c.c_uint),
    ]


class UsbfsIoctl(c.Structure):
    _fields_ = [
        ("ifno", c.c_int),
        ("ioctl_code", c.c_int),
        ("data", c.c_void_p),
    ]


USBDEVFS_CONTROL = _ioc(_IOC_READ | _IOC_WRITE, _USBFS_MAGIC, 0, c.sizeof(CtrlTransfer))
USBDEVFS_SETINTERFACE = _ioc(_IOC_READ, _USBFS_MAGIC, 4, c.sizeof(SetInterface))
USBDEVFS_CLAIMINTERFACE = _ioc(_IOC_READ, _USBFS_MAGIC, 15, c.sizeof(c.c_uint))
USBDEVFS_RELEASEINTERFACE = _ioc(_IOC_READ, _USBFS_MAGIC, 16, c.sizeof(c.c_uint))
USBDEVFS_IOCTL = _ioc(_IOC_READ | _IOC_WRITE, _USBFS_MAGIC, 18, c.sizeof(UsbfsIoctl))
USBDEVFS_DISCONNECT = _ioc(_IOC_NONE, _USBFS_MAGIC, 22, 0)


def _read_sysfs_text(path):
    try:
        return path.read_text(encoding="utf-8", errors="replace").strip()
    except OSError:
        return None


def _read_hex(path):
    text = _read_sysfs_text(path)
    if text is None:
        return None
    try:
        return int(text, 16)
    except ValueError:
        return None


def _read_int(path):
    text = _read_sysfs_text(path)
    if text is None:
        return None
    try:
        return int(text, 10)
    except ValueError:
        return None


def _enumerate_sysfs(sysfs_root=SYSFS_USB_DEVICES, devfs_root=DEVFS_USB_ROOT):
    if not sysfs_root.is_dir():
        return []
    matches = []
    entries = sorted(sysfs_root.iterdir(), key=lambda item: item.name)
    if len(entries) > MAX_PRESENT_DEVICES:
        raise RuntimeError("USB sysfs device enumeration exceeded bound")
    for entry in entries:
        vendor = _read_hex(entry / "idVendor")
        product = _read_hex(entry / "idProduct")
        if (vendor, product) != (USB_VENDOR_ID, USB_PRODUCT_ID):
            continue
        busnum = _read_int(entry / "busnum")
        devnum = _read_int(entry / "devnum")
        if busnum is None or devnum is None or busnum < 0 or devnum < 0:
            continue
        device_node = devfs_root / f"{busnum:03d}" / f"{devnum:03d}"
        if not device_node.exists():
            continue
        serial = _read_sysfs_text(entry / "serial") or ""
        interface_driver = None
        driver_link = entry / f"{entry.name}:1.0" / "driver"
        if driver_link.is_symlink():
            interface_driver = driver_link.resolve().name
        matches.append(dict(
            path=str(device_node),
            bus=busnum,
            device=devnum,
            serial=serial,
            kernel_driver=interface_driver,
        ))
    return matches


def device_paths(sysfs_root=SYSFS_USB_DEVICES, devfs_root=DEVFS_USB_ROOT):
    """Enumerate every present compatible STM32 ROM DFU device node."""
    if sys.platform != "linux" and sysfs_root == SYSFS_USB_DEVICES:
        raise RuntimeError("Linux usbfs transport requires Linux")
    return sorted(row["path"] for row in _enumerate_sysfs(sysfs_root, devfs_root))


def driver_identity(serial, sysfs_root=SYSFS_USB_DEVICES, devfs_root=DEVFS_USB_ROOT):
    """Return bounded Linux usbfs driver metadata for the selected ROM serial."""
    matches = [row for row in _enumerate_sysfs(sysfs_root, devfs_root) if row["serial"] == serial]
    if len(matches) != 1:
        raise RuntimeError(f"selected ROM device serial {serial!r} not uniquely present in sysfs")
    row = matches[0]
    return dict(
        backend="usbfs",
        device_node=row["path"],
        bus=row["bus"],
        device=row["device"],
        kernel_driver=row["kernel_driver"] or "none",
    )


def _ioctl(fd, request, arg):
    import fcntl
    return fcntl.ioctl(fd, request, arg)


class ControlDevice:
    def __init__(self, path, *, opener=os.open, closer=os.close, ioctl=_ioctl):
        self._closer = closer
        self._ioctl = ioctl
        self.fd = None
        self.claimed = False
        try:
            self.fd = opener(path, os.O_RDWR)
        except PermissionError as error:
            raise PermissionError(
                f"permission denied opening {path}; install a udev rule granting access to "
                f"USB ID {USB_VENDOR_ID:04X}:{USB_PRODUCT_ID:04X}"
            ) from error
        try:
            self._claim_interface()
        except BaseException:
            self.close()
            raise

    def _claim_interface(self):
        interface = c.c_uint(DFU_INTERFACE_NUMBER)
        try:
            self._ioctl(self.fd, USBDEVFS_CLAIMINTERFACE, interface)
        except OSError as error:
            if error.errno != errno.EBUSY:
                raise
            detach = UsbfsIoctl(ifno=DFU_INTERFACE_NUMBER, ioctl_code=USBDEVFS_DISCONNECT, data=0)
            self._ioctl(self.fd, USBDEVFS_IOCTL, detach)
            self._ioctl(self.fd, USBDEVFS_CLAIMINTERFACE, interface)
        self.claimed = True

    def close(self):
        if self.fd is not None:
            if self.claimed:
                try:
                    interface = c.c_uint(DFU_INTERFACE_NUMBER)
                    self._ioctl(self.fd, USBDEVFS_RELEASEINTERFACE, interface)
                except OSError:
                    pass
                self.claimed = False
            try:
                self._closer(self.fd)
            finally:
                self.fd = None

    def control(self, request_type, request, value=0, index=0, data=b"", length=0):
        incoming = bool(request_type & descriptors.REQUEST_IN)
        size = length if incoming else len(data)
        if not 0 <= size <= MAX_CONTROL_BYTES:
            raise ValueError("control transfer exceeds host bound")
        buffer = (c.c_ubyte * size)()
        if not incoming and size:
            buffer[:] = data
        transfer = CtrlTransfer(
            request_type=request_type,
            request=request,
            value=value,
            index=index,
            length=size,
            timeout=TRANSFER_TIMEOUT_MS,
            data=c.addressof(buffer) if size else 0,
        )
        actual = self._ioctl(self.fd, USBDEVFS_CONTROL, transfer)
        if actual < 0 or actual > size or (not incoming and actual != size):
            raise RuntimeError("short or invalid USB control transfer")
        return bytes(buffer[:actual])

    def alternate(self, number):
        setting = SetInterface(interface=DFU_INTERFACE_NUMBER, altsetting=number)
        self._ioctl(self.fd, USBDEVFS_SETINTERFACE, setting)

    def descriptor(self, kind, index=0, language=0, length=descriptors.MAX_STRING_BYTES):
        return self.control(
            descriptors.REQUEST_IN,
            descriptors.GET_DESCRIPTOR,
            (kind << descriptors.DESCRIPTOR_TYPE_SHIFT) | index,
            language,
            length=length,
        )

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
