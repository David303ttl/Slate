# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""USB descriptor wire formats shared by device identity and DFU admission."""

import struct

REQUEST_IN = 0x80
GET_DESCRIPTOR = 6
DESCRIPTOR_TYPE_SHIFT = 8
DEVICE_TYPE = 1
CONFIGURATION_TYPE = 2
STRING_TYPE = 3
INTERFACE_TYPE = 4
DFU_FUNCTIONAL_TYPE = 0x21
ENGLISH_US_LANGUAGE = 0x0409
MAX_STRING_BYTES = 255
MAX_CONFIGURATION_BYTES = 4096
HEADER = struct.Struct("<BB")
DEVICE = struct.Struct("<BBHBBBBHHHBBBB")
CONFIGURATION = struct.Struct("<BBHBBBBB")
INTERFACE = struct.Struct("<BBBBBBBBB")
DFU_FUNCTIONAL = struct.Struct("<BBBHHH")


def device_identity(device):
    raw = device.descriptor(DEVICE_TYPE, length=DEVICE.size)
    if len(raw) != DEVICE.size:
        raise RuntimeError("short USB device descriptor")
    (length, kind, _, _, _, _, _, vendor, product, version, _, _, serial_index, _) = DEVICE.unpack(raw)
    if length != DEVICE.size or kind != DEVICE_TYPE:
        raise RuntimeError("invalid USB device descriptor")
    return dict(vendor=vendor, product=product, usb_bcd_device=version, serial=device.string(serial_index))


def configuration_rows(device):
    raw = device.descriptor(CONFIGURATION_TYPE, length=MAX_CONFIGURATION_BYTES)
    if len(raw) < CONFIGURATION.size:
        raise RuntimeError("short USB configuration descriptor")
    length, kind, total, *_ = CONFIGURATION.unpack_from(raw)
    if length != CONFIGURATION.size or kind != CONFIGURATION_TYPE or total != len(raw):
        raise RuntimeError("invalid USB configuration descriptor")
    offset = 0
    while offset < len(raw):
        if len(raw) - offset < HEADER.size:
            raise RuntimeError("truncated USB descriptor header")
        length, kind = HEADER.unpack_from(raw, offset)
        if length < HEADER.size or length > len(raw) - offset:
            raise RuntimeError("invalid USB descriptor length")
        yield kind, raw[offset:offset + length]
        offset += length
