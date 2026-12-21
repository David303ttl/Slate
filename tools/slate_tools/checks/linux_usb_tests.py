# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Linux usbfs ROM device discovery, ioctl transport and descriptor validation tests."""

import ctypes as c
import errno
import os
from pathlib import Path
import struct
import tempfile
from unittest.mock import patch

from slate_tools.device import linux_usb as usb


def _expect_failure(operation, fragment):
    try:
        operation()
    except (OSError, ValueError, RuntimeError) as error:
        if fragment not in str(error):
            raise RuntimeError(f"unexpected error: {error}") from error
        return
    raise RuntimeError(f"expected failure containing {fragment!r}")


def _add_sysfs_device(sysfs, devfs, name, *, vendor, product, bus, dev, serial="", create_node=True):
    entry = sysfs / name
    entry.mkdir(parents=True, exist_ok=True)
    (entry / "idVendor").write_text(f"{vendor:04x}\n", encoding="utf-8")
    (entry / "idProduct").write_text(f"{product:04x}\n", encoding="utf-8")
    (entry / "busnum").write_text(f"{bus}\n", encoding="utf-8")
    (entry / "devnum").write_text(f"{dev}\n", encoding="utf-8")
    if serial:
        (entry / "serial").write_text(f"{serial}\n", encoding="utf-8")
    if create_node:
        node = devfs / f"{bus:03d}" / f"{dev:03d}"
        node.parent.mkdir(parents=True, exist_ok=True)
        node.write_bytes(b"")
        return str(node)
    return None


def _test_sysfs_enumeration():
    with tempfile.TemporaryDirectory(prefix="slate linux usb ") as temporary:
        root = Path(temporary)
        sysfs = root / "sysfs"
        devfs = root / "devfs"
        sysfs.mkdir()
        devfs.mkdir()
        assert usb.device_paths(sysfs, devfs) == []
        _add_sysfs_device(sysfs, devfs, "1-1", vendor=0x1234, product=0x5678, bus=1, dev=2, serial="OTHER")
        _add_sysfs_device(sysfs, devfs, "1-2", vendor=0x0483, product=0xDF11, bus=1, dev=3, serial="MISSINGNODE", create_node=False)
        assert usb.device_paths(sysfs, devfs) == []
        node1 = _add_sysfs_device(sysfs, devfs, "1-3", vendor=0x0483, product=0xDF11, bus=1, dev=4, serial="317735563434")
        assert usb.device_paths(sysfs, devfs) == [node1]
        identity = usb.driver_identity("317735563434", sysfs, devfs)
        assert identity["backend"] == "usbfs" and identity["bus"] == 1 and identity["device"] == 4
        _expect_failure(lambda: usb.driver_identity("UNKNOWN", sysfs, devfs), "not uniquely present")
        node2 = _add_sysfs_device(sysfs, devfs, "1-4", vendor=0x0483, product=0xDF11, bus=1, dev=5, serial="444455556666")
        assert usb.device_paths(sysfs, devfs) == sorted([node1, node2])
    print("PASS Linux usbfs enumeration: filters 0483:DF11, ignores missing nodes and reports driver identity")


def _test_control_device_ioctls():
    calls = []
    closed = []
    busy_once = {"triggered": False}

    def fake_open(path, flags):
        assert flags == os.O_RDWR
        return 42

    def fake_close(fd):
        closed.append(fd)

    def fake_ioctl(fd, request, arg):
        assert fd == 42
        calls.append(request)
        if request == usb.USBDEVFS_CLAIMINTERFACE and not busy_once["triggered"]:
            busy_once["triggered"] = True
            raise OSError(errno.EBUSY, "busy")
        if request == usb.USBDEVFS_CONTROL:
            if arg.request_type & 0x80:
                payload = b"\x00\x01\x02\x03\x04\x05"[:arg.length]
                c.memmove(arg.data, payload, len(payload))
                return len(payload)
            return arg.length
        return 0

    device = usb.ControlDevice("/dev/bus/usb/001/004", opener=fake_open, closer=fake_close, ioctl=fake_ioctl)
    assert calls == [usb.USBDEVFS_CLAIMINTERFACE, usb.USBDEVFS_IOCTL, usb.USBDEVFS_CLAIMINTERFACE]
    assert device.control(0xA1, 3, length=6) == b"\x00\x01\x02\x03\x04\x05"
    assert device.control(0x21, 1, value=2, data=b"\x21\x00\x00\x00\x08") == b"\x21\x00\x00\x00\x08"
    device.alternate(0)
    _expect_failure(lambda: device.control(0x21, 1, data=b"\x00" * (usb.MAX_CONTROL_BYTES + 1)), "exceeds host bound")
    device.close()
    assert usb.USBDEVFS_SETINTERFACE in calls
    assert usb.USBDEVFS_RELEASEINTERFACE in calls
    assert closed == [42]

    def deny_open(_path, _flags):
        raise PermissionError("denied")

    _expect_failure(lambda: usb.ControlDevice("/dev/bus/usb/001/004", opener=deny_open), "udev rule")
    print("PASS Linux usbfs ControlDevice: detaches busy driver, transfers control packets, sets alternate and closes")


def _test_open_device_validation():
    class FakeBackend:
        def __init__(self, serial="317735563434", vendor=0x0483, product=0xDF11):
            self.serial = serial
            self.vendor = vendor
            self.product = product
            self.closed = False

        def descriptor(self, kind, **_):
            assert kind == 1
            return struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0200, 0, 0, 0, 64,
                               self.vendor, self.product, 0x2200, 1, 2, 3, 1)

        def string(self, index):
            assert index == 3
            return self.serial

        def close(self):
            self.closed = True

    with patch.object(usb, "device_paths", return_value=[]):
        _expect_failure(usb.open_device, "expected exactly one present ROM device")
    with patch.object(usb, "device_paths", return_value=["/dev/bus/usb/001/004", "/dev/bus/usb/001/005"]):
        _expect_failure(usb.open_device, "expected exactly one present ROM device")
    good = FakeBackend()
    with patch.object(usb, "device_paths", return_value=["/dev/bus/usb/001/004"]), \
            patch.object(usb, "ControlDevice", return_value=good):
        assert usb.open_device() is good and not good.closed
    bad_serial = FakeBackend(serial="bad-serial!")
    with patch.object(usb, "device_paths", return_value=["/dev/bus/usb/001/004"]), \
            patch.object(usb, "ControlDevice", return_value=bad_serial):
        _expect_failure(usb.open_device, "invalid serial identity")
        assert bad_serial.closed
    print("PASS Linux usbfs open_device: enforces single device, VID/PID and alphanumeric serial")


def run():
    _test_sysfs_enumeration()
    _test_control_device_ioctls()
    _test_open_device_validation()


if __name__ == "__main__":
    run()
