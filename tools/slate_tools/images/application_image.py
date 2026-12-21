# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Deterministic application developer-image packaging and fail-closed host admission."""

import hashlib
import struct

from slate_tools.common.arm import thumb_entry_in_range
from slate_tools.images import application_format as fmt
def _require(condition, reason):
    if not condition:
        raise ValueError("application image: " + reason)


def _region(layout):
    return next(row for row in layout["regions"] if row["name"] == "application")


def digest(image):
    """Hash in address order, omitting only the fixed digest and commit bytes."""
    return hashlib.sha256(image[:fmt.DIGEST_OFFSET_BYTES]
                          + image[fmt.DIGEST_OFFSET_BYTES + fmt.SHA256_SIZE_BYTES:fmt.COMMIT_OFFSET_BYTES]
                          + image[fmt.COMMIT_OFFSET_BYTES + fmt.UINT32_SIZE_BYTES:]).digest()


def _target(layout):
    target = layout["target"].encode("ascii")
    _require(len(target) < fmt.TARGET_SIZE_BYTES, "target encoding too long")
    return target.ljust(fmt.TARGET_SIZE_BYTES, b"\0")


def verify(image, layout):
    region = _region(layout)
    _require(fmt.EXECUTABLE_MIN_OFFSET_BYTES <= len(image) <= region["size_bytes"], "image length outside application allocation")
    values = dict(zip((name for name, _ in fmt.FIELDS), fmt.HEADER.unpack_from(image, fmt.MANIFEST_OFFSET_BYTES)))
    _require(values["magic"] == fmt.MAGIC, "invalid magic")
    _require(values["schema_version"] == fmt.SCHEMA_VERSION, "unsupported schema")
    _require(values["manifest_size_bytes"] == fmt.MANIFEST_SIZE_BYTES, "invalid manifest size")
    _require(values["target"] == _target(layout), "wrong target")
    _require(values["layout_identity"] == bytes.fromhex(layout["layout_identity_sha256"]), "wrong layout")
    _require(values["boot_abi_version"] == fmt.BOOT_ABI_VERSION, "unsupported boot ABI")
    _require(values["load_address"] == region["start_address"], "destination outside application allocation")
    _require(values["image_size_bytes"] == len(image), "declared image length mismatch")
    content_size = values["content_size_bytes"]
    _require(fmt.EXECUTABLE_MIN_OFFSET_BYTES < content_size <= len(image), "invalid content length")
    padded_size = (content_size + fmt.IMAGE_ALIGNMENT_BYTES - 1) // fmt.IMAGE_ALIGNMENT_BYTES * fmt.IMAGE_ALIGNMENT_BYTES
    _require(padded_size == len(image), "invalid padded length")
    _require(all(byte == fmt.ERASED_BYTE for byte in image[content_size:]), "invalid image padding")
    reserved_start = fmt.MANIFEST_OFFSET_BYTES + fmt.HEADER.size
    _require(all(byte == fmt.ERASED_BYTE for byte in image[reserved_start:fmt.COMMIT_OFFSET_BYTES]), "invalid reserved manifest bytes")
    commit, = struct.unpack_from("<I", image, fmt.COMMIT_OFFSET_BYTES)
    _require(commit == fmt.COMMIT_VALUE, "invalid commit")
    for field in ("source_identity", "build_identity"):
        _require(values[field] not in (bytes(fmt.SHA256_SIZE_BYTES), bytes([fmt.ERASED_BYTE]) * fmt.SHA256_SIZE_BYTES), "invalid " + field)
    executable_start = values["executable_offset_bytes"]
    executable_size = values["executable_size_bytes"]
    _require(fmt.EXECUTABLE_MIN_OFFSET_BYTES <= executable_start < content_size
             and 0 < executable_size <= content_size - executable_start, "invalid executable range")
    initial_sp, reset = struct.unpack_from("<II", image)
    alignment = layout["stack_alignment_bytes"]
    _require(initial_sp % alignment == 0 and any(
        bank["start_address"] < initial_sp <= bank["end_address_exclusive"]
        for bank in layout["memory_banks"]), "invalid initial stack")
    for reservation in layout["reservations"]:
        _require(initial_sp <= reservation["start_address"]
                 or initial_sp - alignment >= reservation["end_address_exclusive"], "stack overlaps reset reservation")
    executable_address = region["start_address"] + executable_start
    _require(thumb_entry_in_range(reset, executable_address, executable_address + executable_size), "invalid reset vector")
    _require(values["digest"] == digest(image), "SHA-256 mismatch")
    return dict(load_address=region["start_address"], end_address_exclusive=region["start_address"] + len(image),
                image_size_bytes=len(image), content_size_bytes=content_size,
                executable_offset_bytes=executable_start, executable_size_bytes=executable_size,
                source_identity_sha256=values["source_identity"].hex(),
                build_identity_sha256=values["build_identity"].hex(),
                image_digest_sha256=values["digest"].hex(), sha256=hashlib.sha256(image).hexdigest())


def package(raw, layout, source_identity, build_identity, executable_offset_bytes, executable_size_bytes):
    _require(fmt.EXECUTABLE_MIN_OFFSET_BYTES < len(raw) <= _region(layout)["size_bytes"], "raw image length outside application allocation")
    _require(all(byte == fmt.ERASED_BYTE for byte in raw[fmt.MANIFEST_OFFSET_BYTES:fmt.EXECUTABLE_MIN_OFFSET_BYTES]), "raw manifest reservation is not erased")
    for identity in (source_identity, build_identity):
        _require(isinstance(identity, bytes) and len(identity) == fmt.SHA256_SIZE_BYTES, "identity must be SHA-256 bytes")
    image = bytearray(raw)
    image.extend(bytes([fmt.ERASED_BYTE]) * (-len(image) % fmt.IMAGE_ALIGNMENT_BYTES))
    fmt.HEADER.pack_into(image, fmt.MANIFEST_OFFSET_BYTES, fmt.MAGIC, fmt.SCHEMA_VERSION,
                         fmt.MANIFEST_SIZE_BYTES, _target(layout), bytes.fromhex(layout["layout_identity_sha256"]),
                         fmt.BOOT_ABI_VERSION, _region(layout)["start_address"], len(image), len(raw),
                         executable_offset_bytes, executable_size_bytes, source_identity, build_identity,
                         bytes(fmt.SHA256_SIZE_BYTES))
    image[fmt.DIGEST_OFFSET_BYTES:fmt.DIGEST_OFFSET_BYTES + fmt.SHA256_SIZE_BYTES] = digest(image)
    struct.pack_into("<I", image, fmt.COMMIT_OFFSET_BYTES, fmt.COMMIT_VALUE)
    result = bytes(image)
    verify(result, layout)
    return result
