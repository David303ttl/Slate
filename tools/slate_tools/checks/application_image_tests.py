# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Application image framing, integrity, range and vector rejection checks."""

import hashlib
import struct

from slate_tools.images import application_format as fmt
from slate_tools.images import application_image as image
from slate_tools.build import production
from slate_tools.common.arm import thumb_entry_in_range
def run():
    assert thumb_entry_in_range(0x101, 0x100, 0x102)
    assert thumb_entry_in_range(0x103, 0x100, 0x104)
    for vector, start, end in ((0x100, 0x100, 0x104), (0xFF, 0x100, 0x104),
                               (0x103, 0x100, 0x103), (0x105, 0x100, 0x104),
                               (0x101, 0x100, 0x100), (0x101, 0x104, 0x100)):
        assert not thumb_entry_in_range(vector, start, end)
    layout = production._layout()
    region = next(row for row in layout["regions"] if row["name"] == "application")
    path = production.BUILD / "slate_application.developer.bin"
    packaged = path.read_bytes()
    report = image.verify(packaged, layout)
    raw = (production.BUILD / "slate_application.bin").read_bytes()
    source = bytes.fromhex(report["source_identity_sha256"])
    build = bytes.fromhex(report["build_identity_sha256"])
    executable = (report["executable_offset_bytes"], report["executable_size_bytes"])
    if packaged != image.package(raw, layout, source, build, *executable):
        raise RuntimeError("application package differs from deterministic production inputs")
    # Decode the wire bytes independently of the image encoder.
    fields = dict(zip((name for name, _ in fmt.FIELDS), fmt.HEADER.unpack_from(packaged, fmt.MANIFEST_OFFSET_BYTES)))
    digest_end = fmt.DIGEST_OFFSET_BYTES + fmt.SHA256_SIZE_BYTES
    commit_end = fmt.COMMIT_OFFSET_BYTES + fmt.UINT32_SIZE_BYTES
    if (fields["magic"] != fmt.MAGIC or fields["schema_version"] != fmt.SCHEMA_VERSION
            or fields["manifest_size_bytes"] != fmt.MANIFEST_SIZE_BYTES
            or struct.unpack_from("<I", packaged, fmt.COMMIT_OFFSET_BYTES)[0] != fmt.COMMIT_VALUE
            or report["image_digest_sha256"] != hashlib.sha256(
                packaged[:fmt.DIGEST_OFFSET_BYTES] + packaged[digest_end:fmt.COMMIT_OFFSET_BYTES]
                + packaged[commit_end:]).hexdigest()):
        raise RuntimeError("application image disagrees with fixed encoding test vector")
    checks = 0

    def reject(data, reason):
        nonlocal checks
        try:
            image.verify(data, layout)
        except ValueError as error:
            if reason not in str(error):
                raise RuntimeError(f"expected {reason}, got {error}") from error
            checks += 1
            return
        raise RuntimeError("application image accepted mutation: " + reason)

    def mutate(field, value, reason, *, rehash=True):
        data = bytearray(packaged)
        code = dict(fmt.FIELDS)[field]
        struct.pack_into("<" + code, data, fmt.MANIFEST_OFFSET_BYTES + fmt.FIELD_OFFSETS[field], value)
        if rehash:
            data[fmt.DIGEST_OFFSET_BYTES:fmt.DIGEST_OFFSET_BYTES + fmt.SHA256_SIZE_BYTES] = image.digest(data)
        reject(data, reason)

    for data in (b"", packaged[:fmt.MANIFEST_OFFSET_BYTES], packaged[:fmt.EXECUTABLE_MIN_OFFSET_BYTES],
                 packaged[:fmt.HEADER.size], packaged + bytes(region["size_bytes"])):
        reject(data, "image length" if len(data) < fmt.EXECUTABLE_MIN_OFFSET_BYTES or len(data) > region["size_bytes"] else "declared image length")
    reject(packaged[:-1], "declared image length")
    reject(packaged + b"\xff", "declared image length")
    for field, value, reason in (
        ("magic", b"BADMAGIC", "magic"), ("schema_version", 0, "schema"),
        ("manifest_size_bytes", 0xFFFFFFFF, "manifest size"), ("target", b"other", "target"),
        ("layout_identity", bytes(fmt.SHA256_SIZE_BYTES), "layout"), ("boot_abi_version", fmt.BOOT_ABI_VERSION + 1, "boot ABI"),
        ("image_size_bytes", 0xFFFFFFFF, "declared image length"),
        ("content_size_bytes", 0xFFFFFFFF, "content length"), ("content_size_bytes", fmt.EXECUTABLE_MIN_OFFSET_BYTES, "content length"),
        ("executable_offset_bytes", 0xFFFFFFFF, "executable range"),
        ("executable_offset_bytes", fmt.MANIFEST_OFFSET_BYTES, "executable range"),
        ("executable_size_bytes", 0xFFFFFFFF, "executable range"),
        ("executable_size_bytes", 0, "executable range"),
        ("source_identity", bytes(fmt.SHA256_SIZE_BYTES), "source_identity"),
        ("build_identity", bytes([fmt.ERASED_BYTE]) * fmt.SHA256_SIZE_BYTES, "build_identity"),
        ("digest", bytes(fmt.SHA256_SIZE_BYTES), "SHA-256"),
    ):
        mutate(field, value, reason, rehash=field != "digest")
    mutate("target", b"stm32f405rg\0junk", "target")
    for destination in (0, region["start_address"] - 4, 0x08020000,
                        region["end_address_exclusive"], 0xFFFFFFFC):
        mutate("load_address", destination, "destination")
    mutate("content_size_bytes", len(packaged) - 4, "padded length")
    for offset, reason in ((fmt.MANIFEST_OFFSET_BYTES + fmt.HEADER.size, "reserved manifest"),
                           (fmt.COMMIT_OFFSET_BYTES, "commit"), (0, "initial stack"),
                           (executable[0] + executable[1] - 1, "SHA-256"),
                           (fmt.MANIFEST_OFFSET_BYTES + fmt.FIELD_OFFSETS["source_identity"], "SHA-256")):
        data = bytearray(packaged)
        data[offset] ^= 1
        reject(data, reason)
    for commit in (0, fmt.ERASED_WORD, fmt.COMMIT_VALUE ^ 1):
        data = bytearray(packaged)
        struct.pack_into("<I", data, fmt.COMMIT_OFFSET_BYTES, commit)
        reject(data, "commit")
    for bank in layout["memory_banks"]:
        for stack, accepted in ((bank["start_address"], bank["name"] == "sram2"),
                                (bank["start_address"] + layout["stack_alignment_bytes"], True),
                                (bank["end_address_exclusive"], bank["name"] != "sram2")):
            data = bytearray(packaged)
            struct.pack_into("<I", data, 0, stack)
            data[fmt.DIGEST_OFFSET_BYTES:fmt.DIGEST_OFFSET_BYTES + fmt.SHA256_SIZE_BYTES] = image.digest(data)
            if accepted:
                image.verify(data, layout)
            else:
                reject(data, "reservation" if bank["name"] == "sram2" and stack == bank["end_address_exclusive"] else "initial stack")
    reservation = layout["reservations"][0]
    data = bytearray(packaged)
    struct.pack_into("<I", data, 0, reservation["start_address"])
    data[fmt.DIGEST_OFFSET_BYTES:fmt.DIGEST_OFFSET_BYTES + fmt.SHA256_SIZE_BYTES] = image.digest(data)
    image.verify(data, layout)
    for stack in (reservation["start_address"] + layout["stack_alignment_bytes"], 0xFFFFFFFF):
        data = bytearray(packaged)
        struct.pack_into("<I", data, 0, stack)
        reject(data, "reservation" if stack != 0xFFFFFFFF else "initial stack")
    for reset in (region["start_address"], region["start_address"] | 1,
                  (region["start_address"] + fmt.MANIFEST_OFFSET_BYTES) | 1,
                  (region["start_address"] + executable[0] + executable[1]) | 1,
                  region["end_address_exclusive"] | 1, 0xFFFFFFFF):
        data = bytearray(packaged)
        struct.pack_into("<I", data, 4, reset)
        reject(data, "reset vector")
    # A deliberately bounded two-byte executable range pins reset's inclusive/exclusive edges.
    data = bytearray(packaged)
    entry = region["start_address"] + executable[0]
    struct.pack_into("<I", data, 4, entry | 1)
    struct.pack_into("<I", data, fmt.MANIFEST_OFFSET_BYTES + fmt.FIELD_OFFSETS["executable_size_bytes"], 2)
    data[fmt.DIGEST_OFFSET_BYTES:fmt.DIGEST_OFFSET_BYTES + fmt.SHA256_SIZE_BYTES] = image.digest(data)
    image.verify(data, layout)
    struct.pack_into("<I", data, 4, (entry + 2) | 1)
    reject(data, "reset vector")
    maximum = image.package(raw + bytes(region["size_bytes"] - len(raw)), layout, source, build, *executable)
    image.verify(maximum, layout)
    reject(maximum + b"\xff", "image length")
    # Reserved bytes are structurally rejected even if a new digest is supplied.
    data = bytearray(packaged)
    data[fmt.MANIFEST_OFFSET_BYTES + fmt.HEADER.size] = 0
    data[fmt.DIGEST_OFFSET_BYTES:fmt.DIGEST_OFFSET_BYTES + fmt.SHA256_SIZE_BYTES] = image.digest(data)
    reject(data, "reserved manifest")
    # Exercise every alignment remainder using the production image plus explicit data.
    for suffix_size in range(fmt.IMAGE_ALIGNMENT_BYTES):
        content = raw + bytes(suffix_size)
        padded = image.package(content, layout, source, build, *executable)
        if padded != image.package(content, layout, source, build, *executable):
            raise RuntimeError("application alignment packaging is nondeterministic")
        if len(padded) > len(content):
            data = bytearray(padded)
            data[-1] = 0
            reject(data, "image padding")
    try:
        image.package(packaged, layout, source, build, *executable)
    except ValueError as error:
        if "reservation" not in str(error):
            raise
        checks += 1
    else:
        raise RuntimeError("packager overwrote populated metadata")
    # Firmware consumers compile the same generated offsets as both C11 and C++17.
    from slate_tools.checks.host_tests import build_targets
    build_targets("application_format_c", "application_format_cpp")
    print(f"PASS application image: deterministic production package, independent wire/hash vector, C11/C++17 constants; {checks} rejection checks")
