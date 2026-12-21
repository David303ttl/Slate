# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Single binary-format authority for application images and generated firmware constants."""

import struct

SCHEMA_VERSION = 1
BOOT_ABI_VERSION = 1
MANIFEST_OFFSET_BYTES = 512
MANIFEST_SIZE_BYTES = 256
IMAGE_ALIGNMENT_BYTES = 4
ERASED_BYTE = 0xFF
COMMIT_VALUE = 0x534C4154
MAGIC = b"SLATEAPP"
TARGET_SIZE_BYTES = 16
SHA256_SIZE_BYTES = 32
UINT32_SIZE_BYTES = struct.calcsize("<I")
ERASED_WORD = int.from_bytes(bytes([ERASED_BYTE]) * UINT32_SIZE_BYTES, "little")
FIELDS = (
    ("magic", "8s"), ("schema_version", "I"), ("manifest_size_bytes", "I"),
    ("target", f"{TARGET_SIZE_BYTES}s"), ("layout_identity", f"{SHA256_SIZE_BYTES}s"),
    ("boot_abi_version", "I"), ("load_address", "I"), ("image_size_bytes", "I"),
    ("content_size_bytes", "I"), ("executable_offset_bytes", "I"), ("executable_size_bytes", "I"),
    ("source_identity", f"{SHA256_SIZE_BYTES}s"), ("build_identity", f"{SHA256_SIZE_BYTES}s"),
    ("digest", f"{SHA256_SIZE_BYTES}s"),
)
HEADER = struct.Struct("<" + "".join(code for _, code in FIELDS))
FIELD_OFFSETS = {}
_offset = 0
for _name, _code in FIELDS:
    FIELD_OFFSETS[_name] = _offset
    _offset += struct.calcsize("<" + _code)
COMMIT_OFFSET_BYTES = MANIFEST_OFFSET_BYTES + MANIFEST_SIZE_BYTES - UINT32_SIZE_BYTES
EXECUTABLE_MIN_OFFSET_BYTES = MANIFEST_OFFSET_BYTES + MANIFEST_SIZE_BYTES
DIGEST_OFFSET_BYTES = MANIFEST_OFFSET_BYTES + FIELD_OFFSETS["digest"]


def descriptor():
    return dict(schema_version=SCHEMA_VERSION, boot_abi_version=BOOT_ABI_VERSION,
                manifest_offset_bytes=MANIFEST_OFFSET_BYTES, manifest_size_bytes=MANIFEST_SIZE_BYTES,
                image_alignment_bytes=IMAGE_ALIGNMENT_BYTES, erased_byte=ERASED_BYTE,
                commit_offset_bytes=COMMIT_OFFSET_BYTES, commit_value=COMMIT_VALUE,
                header_size_bytes=HEADER.size, field_offsets_bytes=FIELD_OFFSETS,
                digest_offset_bytes=DIGEST_OFFSET_BYTES, digest_size_bytes=SHA256_SIZE_BYTES,
                executable_min_offset_bytes=EXECUTABLE_MIN_OFFSET_BYTES,
                magic_hex=MAGIC.hex(), target_size_bytes=TARGET_SIZE_BYTES)


def render_header():
    constants = {key: value for key, value in descriptor().items() if isinstance(value, int)}
    constants.update({name + "_field_offset_bytes": offset for name, offset in FIELD_OFFSETS.items()})
    lines = ["/* Generated from tools/slate_tools/images/application_format.py. Do not edit. */",
             "#ifndef SLATE_GENERATED_APPLICATION_FORMAT_H", "#define SLATE_GENERATED_APPLICATION_FORMAT_H",
             "", "#include <stdint.h>", ""]
    lines += [f"#define SLATE_APPLICATION_{name.upper()} UINT32_C({value})" for name, value in constants.items()]
    lines += [f'#define SLATE_APPLICATION_MAGIC "{MAGIC.decode("ascii")}"', "", "#endif", ""]
    return "\n".join(lines).encode("utf-8")
