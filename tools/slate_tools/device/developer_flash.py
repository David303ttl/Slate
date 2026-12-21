# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Image admission, sector ownership and exact-readback developer programming."""

import re
import struct

from slate_tools.common.arm import thumb_entry_in_range
from slate_tools.images import application_image
from slate_tools.common.files import sha256_bytes as sha256
# STM32F405 option-byte memory representation, RM0090 section 3.5.
OPTION_ADDRESS = 0x1FFFC000
OPTION_SIZE_BYTES = 16
RDP_OFFSET_BYTES = 1
RDP_UNPROTECTED = 0xAA
WRITE_PROTECTION_OFFSET_BYTES = 8
WRITE_PROTECTION_MASK = 0x0FFF
OPTION_ALTERNATE = 1
FLASH_ALTERNATE = 0
MAX_ADDRESS_EXCLUSIVE = 1 << 32
INITIAL_VECTORS = struct.Struct("<II")
RDP_PERMANENT = 0xCC
RDP_LEVEL_UNPROTECTED = 0
RDP_LEVEL_PROTECTED = 1
RDP_LEVEL_PERMANENT = 2
KIBIBYTE_BYTES = 1024
MEBIBYTE_BYTES = KIBIBYTE_BYTES * KIBIBYTE_BYTES
HEX_RADIX = 16


def region(layout, owner):
    return next(row for row in layout["regions"] if row["name"] == owner)


def checked_interval(start, size, allocation):
    if (not isinstance(start, int) or not isinstance(size, int) or size <= 0
            or start < allocation["start_address"] or start >= allocation["end_address_exclusive"]
            or size > allocation["end_address_exclusive"] - start
            or start + size > MAX_ADDRESS_EXCLUSIVE):
        raise ValueError("requested interval is outside its Flash owner")


def plan(layout, owner, image):
    if owner not in ("application", "bootloader"):
        raise ValueError("only application or separate bootloader service images are supported")
    allocation = region(layout, owner)
    start = allocation["start_address"]
    checked_interval(start, len(image), allocation)
    admission = application_image.verify(image, layout) if owner == "application" else {}
    if owner == "bootloader":
        if len(image) < INITIAL_VECTORS.size:
            raise ValueError("truncated bootloader vectors")
        stack, reset = INITIAL_VECTORS.unpack_from(image)
        if (stack % layout["stack_alignment_bytes"] or not any(
                bank["start_address"] < stack <= bank["end_address_exclusive"]
                for bank in layout["memory_banks"])
                or not thumb_entry_in_range(reset, start, start + len(image))):
            raise ValueError("invalid bootloader vectors")
    end = start + len(image)
    sectors = [row for row in layout["flash"]["sectors"]
               if row["start_address"] < end and row["end_address_exclusive"] > start]
    if not sectors:
        raise ValueError("no erasable sectors in image")
    for sector in sectors:
        checked_interval(sector["start_address"], sector["size_bytes"], allocation)
    digest = admission["sha256"] if owner == "application" else sha256(image)
    return dict(owner=owner, start_address=start, end_address_exclusive=end,
                size_bytes=len(image), sha256=digest, sectors=sectors, admission=admission)


def check_flash_descriptor(description, layout):
    """Compare ROM's complete internal-Flash sector geometry with the generated owner."""
    rows = [row for row in description["alternates"] if row["number"] == FLASH_ALTERNATE]
    if len(rows) != 1:
        raise ValueError("ambiguous internal Flash descriptor")
    match = re.fullmatch(r"@Internal Flash\s*/0x(?P<base>[0-9a-fA-F]+)/(?P<groups>.+)", rows[0]["name"])
    if not match or int(match["base"], HEX_RADIX) != layout["flash"]["base_address"]:
        raise ValueError("ROM Flash base does not match target")
    sizes = []
    for group in match["groups"].split(","):
        item = re.fullmatch(r"\s*(?P<count>\d+)\*(?P<size>\d+)(?P<unit>[BKMbkm])(?P<permissions>[a-g])\s*", group)
        if not item or item["permissions"] != "g":
            raise ValueError("unsupported ROM Flash geometry or permissions")
        units = {"B": 1, "K": KIBIBYTE_BYTES, "M": MEBIBYTE_BYTES}
        count, size = int(item["count"]), int(item["size"]) * units[item["unit"].upper()]
        if not 0 < count <= len(layout["flash"]["sectors"]):
            raise ValueError("ROM Flash sector count outside target")
        sizes.extend([size] * count)
    if sizes != [row["size_bytes"] for row in layout["flash"]["sectors"]]:
        raise ValueError("ROM Flash sector geometry does not match STM32F405RG target")


def protection(dfu, description):
    rows = [row for row in description["alternates"] if row["number"] == OPTION_ALTERNATE]
    if len(rows) != 1 or not rows[0]["name"].startswith("@Option Bytes"):
        raise RuntimeError("ROM option-byte alternate not identified; protection state unknown")
    dfu.idle()
    dfu.device.alternate(OPTION_ALTERNATE)
    try:
        raw = dfu.read(OPTION_ADDRESS, OPTION_SIZE_BYTES)
    finally:
        dfu.device.alternate(FLASH_ALTERNATE)
    if len(raw) != OPTION_SIZE_BYTES:
        raise RuntimeError("short option-byte read")
    rdp = raw[RDP_OFFSET_BYTES]
    writable = struct.unpack_from("<H", raw, WRITE_PROTECTION_OFFSET_BYTES)[0] & WRITE_PROTECTION_MASK
    return dict(raw_hex=raw.hex(), rdp=rdp,
                rdp_level=(RDP_LEVEL_UNPROTECTED if rdp == RDP_UNPROTECTED else
                           RDP_LEVEL_PERMANENT if rdp == RDP_PERMANENT else RDP_LEVEL_PROTECTED),
                writable_sector_mask=writable)


def require_writable(state, sectors):
    if state["rdp_level"] != RDP_LEVEL_UNPROTECTED:
        raise RuntimeError("readout protection is active; no unprotect or option-byte change is supported")
    if any(not state["writable_sector_mask"] & (1 << row["index"]) for row in sectors):
        raise RuntimeError("an intended sector is write-protected; protection will not be changed")


def snapshot_before_write(dfu, layout, state, sectors, save, *, expected_bootloader=None):
    require_writable(state, sectors)
    flash = layout["flash"]
    expected_bytes = flash["end_address_exclusive"] - flash["base_address"]
    snapshot = dfu.read(flash["base_address"], expected_bytes)
    if len(snapshot) != expected_bytes:
        raise RuntimeError("short full-Flash snapshot")
    if expected_bootloader is not None:
        boot = region(layout, "bootloader")
        start = boot["start_address"]
        checked_interval(start, len(expected_bootloader), boot)
        offset = start - flash["base_address"]
        if snapshot[offset:offset + len(expected_bootloader)] != expected_bootloader:
            raise RuntimeError("installed bootloader differs from verified image; use hardware ROM bootloader service first")
    save("flash-before.bin", snapshot)
    return snapshot


def verify_untouched_owners(layout, owner, before, read_owner, save):
    """Compare every Flash owner except the selected writer's allocation."""
    flash = layout["flash"]
    untouched = {}
    for allocation in layout["regions"]:
        if allocation["name"] == owner:
            continue
        actual = read_owner(allocation["start_address"], allocation["size_bytes"])
        save(allocation["name"] + "-readback.bin", actual)
        offset = allocation["start_address"] - flash["base_address"]
        expected = before[offset:offset + allocation["size_bytes"]]
        if actual != expected:
            raise RuntimeError(allocation["name"] + " changed outside the programmed owner")
        untouched[allocation["name"]] = sha256(actual)
    return untouched


def execute(dfu, layout, prepared, image, state, save, *, revalidate=None, expected_bootloader=None):
    """Admit again before erase; save baseline before mutation, then verify other owners."""
    current = (plan(layout, prepared["owner"], image) if revalidate is None
               else revalidate(layout, prepared["owner"], image))
    if prepared != current:
        raise ValueError("programming plan changed before execution")
    before = snapshot_before_write(dfu, layout, state, prepared["sectors"], save,
                                   expected_bootloader=expected_bootloader)
    for sector in prepared["sectors"]:
        dfu.erase_sector(sector["start_address"])
    dfu.write(prepared["start_address"], image)
    actual = dfu.read(prepared["start_address"], len(image))
    save("programmed-readback.bin", actual)
    if actual != image:
        raise RuntimeError("programmed-range readback differs from admitted image")
    untouched = verify_untouched_owners(layout, prepared["owner"], before, dfu.read, save)
    return dict(flash_before_sha256=sha256(before), readback_sha256=sha256(image),
                untouched_owner_sha256=untouched)
