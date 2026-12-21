# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Deterministic linker, C/C++ and host metadata rendering."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
from slate_tools.common.licensing import licensed_artifacts
import re
from typing import Any

from slate_tools.generation.memory_layout_validation import build_model
from slate_tools.images import application_format as image_format
GENERATED_DIRECTORY = Path("firmware") / "generated" / "target"
REQUIRED_LINK_FLAGS = ("--orphan-handling=error",)
NONALLOC_LINKER_ADDRESS = 0

STACK_MEMORY_NAMES = {"sram1": "SRAM1", "ccm": "CCM"}


def _hex(value: int) -> str:
    return f"0x{value:08X}"


def _linker_script(model: dict[str, Any], image_name: str) -> str:
    flash = model["regions"][image_name]
    banks = model["memory_banks"]
    stack = model["stacks"][image_name]
    sram1 = banks["sram1"]
    sram2 = banks["sram2"]
    ccm = banks["ccm"]
    reset = model["reservation"]
    stack_memory = STACK_MEMORY_NAMES[stack["bank_name"]]
    stack_bank = banks[stack["bank_name"]]
    sram1_usable_size = sram1["size_bytes"] - (stack["size_bytes"] if stack_memory == "SRAM1" else 0)
    ccm_usable_size = ccm["size_bytes"] - (stack["size_bytes"] if stack_memory == "CCM" else 0)
    sram2_usable_size = reset["start_address"] - sram2["start_address"]
    lines = [
        "/* Generated from definitions/target/stm32f405.json. Do not edit. */",
        "ENTRY(Reset_Handler)",
        "",
        "MEMORY",
        "{",
        f"    FLASH (rx) : ORIGIN = {_hex(flash['start_address'])}, LENGTH = {flash['size_bytes']}",
        f"    SRAM1 (rwx) : ORIGIN = {_hex(sram1['start_address'])}, LENGTH = {sram1_usable_size}",
        f"    SRAM2 (rwx) : ORIGIN = {_hex(sram2['start_address'])}, LENGTH = {sram2_usable_size}",
        f"    CCM (rwx) : ORIGIN = {_hex(ccm['start_address'])}, LENGTH = {ccm_usable_size}",
        "}",
        "",
        f"__slate_stack_bottom__ = {_hex(stack['start_address'])};",
        f"__slate_stack_top__ = {_hex(stack['end_address_exclusive'])};",
        f"__slate_stack_size_bytes__ = {stack['size_bytes']};",
        f"__slate_reset_request_start__ = {_hex(reset['start_address'])};",
        f"__slate_reset_request_end_exclusive__ = {_hex(reset['end_address_exclusive'])};",
        f"__slate_reset_request_size_bytes__ = {reset['size_bytes']};",
        "",
        "SECTIONS",
        "{",
        "    .isr_vector :",
        "    {",
        "        __slate_vector_start__ = .;",
        "        KEEP(*(.isr_vector))",
        "        KEEP(*(.isr_vector.*))",
        "    } > FLASH",
        "    ASSERT(ADDR(.isr_vector) == ORIGIN(FLASH), \"vector table must begin at image base\")",
        "    ASSERT(SIZEOF(.isr_vector) > 0, \"vector table is missing\")",
        "",
    ]
    if image_name == "application":
        metadata = model["application_metadata_sector"]
        if flash['start_address'] + image_format.EXECUTABLE_MIN_OFFSET_BYTES > metadata['end_address_exclusive']:
            raise ValueError("application manifest exceeds its metadata sector")
        lines.extend([
            f"    ASSERT(SIZEOF(.isr_vector) <= {image_format.MANIFEST_OFFSET_BYTES}, \"vectors overlap application manifest\")",
            f"    .image_metadata ORIGIN(FLASH) + {image_format.MANIFEST_OFFSET_BYTES} (READONLY) :",
            "    {",
            "        __slate_image_metadata_start__ = .;",
            f"        FILL(0x{image_format.ERASED_WORD:08X})",
            f"        BYTE({image_format.ERASED_BYTE})",
            f"        . = __slate_image_metadata_start__ + {image_format.MANIFEST_SIZE_BYTES};",
            "        __slate_image_metadata_end__ = .;",
            "    } > FLASH",
            f"    ASSERT(ADDR(.image_metadata) == ORIGIN(FLASH) + {image_format.MANIFEST_OFFSET_BYTES}, \"application manifest offset differs from format\")",
            f"    ASSERT(SIZEOF(.image_metadata) == {image_format.MANIFEST_SIZE_BYTES}, \"application manifest size differs from format\")",
            "    ASSERT(SIZEOF(.image_metadata) == 0 || "
            f"(ADDR(.image_metadata) >= {_hex(metadata['start_address'])} && "
            f"ADDR(.image_metadata) + SIZEOF(.image_metadata) <= "
            f"{_hex(metadata['end_address_exclusive'])}), "
            "\"image metadata exceeds the first application erase sector\")",
            "",
        ])
    lines.extend([
        "    .text :",
        "    {",
        "        *(.text)",
        "        *(.text.*)",
        "        *(.rodata)",
        "        *(.rodata.*)",
        "        *(.glue_7)",
        "        *(.glue_7t)",
        "        *(.vfp11_veneer)",
        "        *(.v4_bx)",
        "    } > FLASH",
        "",
        "    .forbidden_initialization :",
        "    {",
        "        KEEP(*(.init .init.* .fini .fini.* .ctors .ctors.* .dtors .dtors.* .eh_frame .eh_frame.* .eh_frame_hdr))",
        "    } > FLASH",
        "    ASSERT(SIZEOF(.forbidden_initialization) == 0, \"forbidden initialization or frame runtime\")",
        "",
        "    .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } > FLASH",
        "    .ARM.exidx :",
        "    {",
        "        __exidx_start = .;",
        "        *(.ARM.exidx*)",
        "        __exidx_end = .;",
        "    } > FLASH",
        "",
        "    .preinit_array :",
        "    {",
        "        PROVIDE_HIDDEN(__preinit_array_start = .);",
        "        KEEP(*(.preinit_array*))",
        "        PROVIDE_HIDDEN(__preinit_array_end = .);",
        "    } > FLASH",
        "",
        "    .init_array :",
        "    {",
        "        PROVIDE_HIDDEN(__init_array_start = .);",
        "        KEEP(*(SORT(.init_array.*)))",
        "        KEEP(*(.init_array))",
        "        PROVIDE_HIDDEN(__init_array_end = .);",
        "    } > FLASH",
        "",
        "    .fini_array :",
        "    {",
        "        PROVIDE_HIDDEN(__fini_array_start = .);",
        "        KEEP(*(SORT(.fini_array.*)))",
        "        KEEP(*(.fini_array))",
        "        PROVIDE_HIDDEN(__fini_array_end = .);",
        "    } > FLASH",
        "",
        "    .data :",
        "    {",
        "        __data_start__ = .;",
        "        *(.data)",
        "        *(.data.*)",
        "        __data_end__ = .;",
        "    } > SRAM1 AT > FLASH",
        "    __data_load_start__ = LOADADDR(.data);",
        "",
        "    .sram2_data :",
        "    {",
        "        __sram2_data_start__ = .;",
        "        *(.sram2_data)",
        "        *(.sram2_data.*)",
        "        __sram2_data_end__ = .;",
        "    } > SRAM2 AT > FLASH",
        "    __sram2_data_load_start__ = LOADADDR(.sram2_data);",
        "",
        "    .ccm :",
        "    {",
        "        __ccm_data_start__ = .;",
        "        *(.ccm)",
        "        *(.ccm.*)",
        "        __ccm_data_end__ = .;",
        "    } > CCM AT > FLASH",
        "    __ccm_data_load_start__ = LOADADDR(.ccm);",
        "",
        "    .bss (NOLOAD) :",
        "    {",
        "        __bss_start__ = .;",
        "        *(.bss)",
        "        *(.bss.*)",
        "        *(COMMON)",
        "        __bss_end__ = .;",
        "    } > SRAM1",
        "",
        "    .sram2_bss (NOLOAD) :",
        "    {",
        "        __sram2_bss_start__ = .;",
        "        *(.sram2_bss)",
        "        *(.sram2_bss.*)",
        "        __sram2_bss_end__ = .;",
        "    } > SRAM2",
        "",
        "    .noinit (NOLOAD) : { *(.noinit .noinit.*) } > SRAM1",
        "    .flash_busy :",
        "    {",
        "        __flash_busy_start__ = .;",
        "        *(.ramfunc.flash_busy)",
        "        __flash_busy_end__ = .;",
        "    } > SRAM1 AT > FLASH",
        "    __flash_busy_load_start__ = LOADADDR(.flash_busy);",
        "",
        "    .ccm_bss (NOLOAD) :",
        "    {",
        "        __ccm_bss_start__ = .;",
        "        *(.ccm_bss)",
        "        *(.ccm_bss.*)",
        "        __ccm_bss_end__ = .;",
        "    } > CCM",
        "",
        f"    .iplt {NONALLOC_LINKER_ADDRESS} : {{ *(.iplt .iplt.*) }}",
        f"    .rel.iplt {NONALLOC_LINKER_ADDRESS} : {{ *(.rel.iplt .rel.iplt.*) }}",
        f"    .igot.plt {NONALLOC_LINKER_ADDRESS} : {{ *(.igot.plt .igot.plt.*) }}",
        f"    .plt {NONALLOC_LINKER_ADDRESS} : {{ *(.plt .plt.*) }}",
        f"    .got.plt {NONALLOC_LINKER_ADDRESS} : {{ *(.got.plt .got.plt.*) }}",
        f"    .got {NONALLOC_LINKER_ADDRESS} : {{ *(.got .got.*) }}",
        "    .forbidden_alloc_metadata :",
        "    {",
        "        INPUT_SECTION_FLAGS (SHF_ALLOC) *(.comment .comment.* .ARM.attributes .debug_frame .debug_line_str)",
        "    } > FLASH",
        f"    .debug_frame {NONALLOC_LINKER_ADDRESS} : {{ INPUT_SECTION_FLAGS (!SHF_ALLOC) *(.debug_frame) }}",
        f"    .debug_line_str {NONALLOC_LINKER_ADDRESS} : {{ INPUT_SECTION_FLAGS (!SHF_ALLOC) *(.debug_line_str) }}",
        f"    .comment {NONALLOC_LINKER_ADDRESS} : {{ *(.comment .comment.*) }}",
        f"    .ARM.attributes {NONALLOC_LINKER_ADDRESS} : {{ KEEP(*(.ARM.attributes)) }}",
        "",
        "    /DISCARD/ :",
        "    {",
        "        *(.note.GNU-stack)",
        "    }",
        "}",
        "",
        "ASSERT(__slate_stack_top__ - __slate_stack_bottom__ == __slate_stack_size_bytes__, \"stack bounds disagree with allocation\")",
        "ASSERT(__slate_reset_request_end_exclusive__ - __slate_reset_request_start__ == __slate_reset_request_size_bytes__, \"reset-request bounds disagree with reservation\")",
        f"ASSERT(__slate_stack_bottom__ >= ORIGIN({stack_memory}) + LENGTH({stack_memory}), \"stack overlaps allocatable {stack_memory}\")",
        f"ASSERT(__slate_stack_top__ <= {_hex(stack_bank['end_address_exclusive'])}, \"stack exceeds {stack_memory} physical bounds\")",
        "ASSERT(__slate_reset_request_start__ >= ORIGIN(SRAM2) + LENGTH(SRAM2), \"reset-request reservation overlaps allocatable SRAM2\")",
        f"ASSERT(__slate_reset_request_end_exclusive__ <= {_hex(sram2['end_address_exclusive'])}, \"reset-request reservation exceeds SRAM2 physical bounds\")",
        "ASSERT(SIZEOF(.iplt) == 0, \"indirect procedure linkage is unsupported\")",
        "ASSERT(SIZEOF(.rel.iplt) == 0, \"indirect procedure linkage relocations are unsupported\")",
        "ASSERT(SIZEOF(.igot.plt) == 0, \"indirect global offset table is unsupported\")",
        "ASSERT(SIZEOF(.plt) == 0, \"procedure linkage table is unsupported\")",
        "ASSERT(SIZEOF(.got.plt) == 0, \"dynamic global offset table is unsupported\")",
        "ASSERT(SIZEOF(.got) == 0, \"global offset table is unsupported\")",
        "ASSERT(SIZEOF(.forbidden_alloc_metadata) == 0, \"allocatable metadata sections are unsupported\")",
        "",
    ])
    for section in (".preinit_array", ".init_array", ".fini_array", ".ARM.extab", ".ARM.exidx"):
        lines.append(f'ASSERT(SIZEOF({section}) == 0, "forbidden initialization/unwind section {section}")')
    lines.append(f'ASSERT(__slate_stack_top__ % {model["stack_alignment_bytes"]} == 0, "stack top is misaligned")')
    bounded_sections = (
        (".isr_vector", "FLASH"),
        (".text", "FLASH"),
        (".ARM.extab", "FLASH"),
        (".ARM.exidx", "FLASH"),
        (".preinit_array", "FLASH"),
        (".init_array", "FLASH"),
        (".fini_array", "FLASH"),
        (".data", "SRAM1"),
        (".sram2_data", "SRAM2"),
        (".ccm", "CCM"),
        (".bss", "SRAM1"),
        (".sram2_bss", "SRAM2"),
        (".noinit", "SRAM1"),
        (".ccm_bss", "CCM"),
    )
    bounded_sections += ((".flash_busy", "SRAM1"),)
    initialized_sections = (".data", ".sram2_data", ".ccm", ".flash_busy")
    if image_name == "application":
        bounded_sections += ((".image_metadata", "FLASH"),)
    for section_name, memory_name in bounded_sections:
        lines.append(
            f"ASSERT(SIZEOF({section_name}) == 0 || "
            f"(ADDR({section_name}) >= ORIGIN({memory_name}) && "
            f"ADDR({section_name}) + SIZEOF({section_name}) <= "
            f"ORIGIN({memory_name}) + LENGTH({memory_name})), \"{section_name} escaped {memory_name}\")"
        )
    for section_name in initialized_sections:
        lines.append(
            f"ASSERT(SIZEOF({section_name}) == 0 || "
            f"(LOADADDR({section_name}) >= ORIGIN(FLASH) && "
            f"LOADADDR({section_name}) + SIZEOF({section_name}) <= "
            f"ORIGIN(FLASH) + LENGTH(FLASH)), \"{section_name} load image escaped FLASH\")"
        )
    lines.append("")
    return "\n".join(lines)


def _c_identifier(value: str) -> str:
    return re.sub(r"[^A-Z0-9]+", "_", value.upper()).strip("_")


def _header(model: dict[str, Any], identity: str) -> str:
    lines = [
        "/* Generated from definitions/target/stm32f405.json. Do not edit. */",
        "#ifndef SLATE_GENERATED_TARGET_MEMORY_LAYOUT_H",
        "#define SLATE_GENERATED_TARGET_MEMORY_LAYOUT_H",
        "",
        "#include <stdint.h>",
        "",
        f"#define SLATE_LAYOUT_SCHEMA_VERSION UINT32_C({model['schema_version']})",
        f"#define SLATE_LAYOUT_TARGET \"{model['target']}\"",
        f"#define SLATE_LAYOUT_IDENTITY_SHA256 \"{identity}\"",
        "",
        f"#define SLATE_LAYOUT_FLASH_BASE_ADDRESS UINT32_C({_hex(model['flash']['base_address'])})",
        f"#define SLATE_LAYOUT_FLASH_SIZE_BYTES UINT32_C({model['flash']['size_bytes']})",
        f"#define SLATE_LAYOUT_FLASH_END_ADDRESS_EXCLUSIVE UINT32_C({_hex(model['flash']['end_address_exclusive'])})",
        f"#define SLATE_LAYOUT_FLASH_SECTOR_COUNT UINT32_C({len(model['flash']['sectors'])})",
    ]
    for group_number, group in enumerate(model["flash"]["sector_groups"]):
        prefix = f"SLATE_LAYOUT_FLASH_SECTOR_GROUP_{group_number}"
        lines.extend([
            f"#define {prefix}_FIRST_SECTOR_INDEX UINT32_C({group['first_sector_index']})",
            f"#define {prefix}_SECTOR_COUNT UINT32_C({group['sector_count']})",
            f"#define {prefix}_SECTOR_SIZE_BYTES UINT32_C({group['sector_size_bytes']})",
        ])
    for name, region in model["regions"].items():
        prefix = f"SLATE_LAYOUT_FLASH_{_c_identifier(name)}"
        lines.extend([
            f"#define {prefix}_START_ADDRESS UINT32_C({_hex(region['start_address'])})",
            f"#define {prefix}_END_ADDRESS_EXCLUSIVE UINT32_C({_hex(region['end_address_exclusive'])})",
            f"#define {prefix}_SIZE_BYTES UINT32_C({region['size_bytes']})",
            f"#define {prefix}_FIRST_SECTOR_INDEX UINT32_C({region['first_sector_index']})",
            f"#define {prefix}_SECTOR_COUNT UINT32_C({region['sector_count']})",
        ])
    lines.extend([
        "",
        f"#define SLATE_LAYOUT_APPLICATION_VECTOR_TABLE_ADDRESS UINT32_C({_hex(model['application_vector_address'])})",
        f"#define SLATE_LAYOUT_APPLICATION_METADATA_SECTOR_START_ADDRESS UINT32_C({_hex(model['application_metadata_sector']['start_address'])})",
        f"#define SLATE_LAYOUT_APPLICATION_METADATA_SECTOR_END_ADDRESS_EXCLUSIVE UINT32_C({_hex(model['application_metadata_sector']['end_address_exclusive'])})",
        f"#define SLATE_LAYOUT_APPLICATION_METADATA_SECTOR_SIZE_BYTES UINT32_C({model['application_metadata_sector']['size_bytes']})",
        f"#define SLATE_LAYOUT_STACK_ALIGNMENT_BYTES UINT32_C({model['stack_alignment_bytes']})",
    ])
    for name, bank in model["memory_banks"].items():
        prefix = f"SLATE_LAYOUT_{_c_identifier(name)}"
        lines.extend([
            f"#define {prefix}_BASE_ADDRESS UINT32_C({_hex(bank['start_address'])})",
            f"#define {prefix}_END_ADDRESS_EXCLUSIVE UINT32_C({_hex(bank['end_address_exclusive'])})",
            f"#define {prefix}_SIZE_BYTES UINT32_C({bank['size_bytes']})",
        ])
    reservation = model["reservation"]
    lines.extend([
        f"#define SLATE_LAYOUT_RESET_REQUEST_START_ADDRESS UINT32_C({_hex(reservation['start_address'])})",
        f"#define SLATE_LAYOUT_RESET_REQUEST_END_ADDRESS_EXCLUSIVE UINT32_C({_hex(reservation['end_address_exclusive'])})",
        f"#define SLATE_LAYOUT_RESET_REQUEST_SIZE_BYTES UINT32_C({reservation['size_bytes']})",
    ])
    for image_name, stack in model["stacks"].items():
        prefix = f"SLATE_LAYOUT_{_c_identifier(image_name)}_STACK"
        lines.extend([
            f"#define {prefix}_LOWER_BOUND_ADDRESS UINT32_C({_hex(stack['start_address'])})",
            f"#define {prefix}_UPPER_BOUND_ADDRESS_EXCLUSIVE UINT32_C({_hex(stack['end_address_exclusive'])})",
            f"#define {prefix}_SIZE_BYTES UINT32_C({stack['size_bytes']})",
        ])
    lines.extend(["", "#endif", ""])
    return "\n".join(lines)


def _metadata(model: dict[str, Any], identity: str) -> dict[str, Any]:
    return {
        "schema_version": model["schema_version"],
        "target": model["target"],
        "layout_identity_sha256": identity,
        "required_link_flags": list(REQUIRED_LINK_FLAGS),
        "flash": {
            "base_address": model["flash"]["base_address"],
            "end_address_exclusive": model["flash"]["end_address_exclusive"],
            "size_bytes": model["flash"]["size_bytes"],
            "sector_groups": model["flash"]["sector_groups"],
            "sectors": model["flash"]["sectors"],
        },
        "regions": list(model["regions"].values()),
        "application": {
            "vector_table_address": model["application_vector_address"],
            "metadata_sector": model["application_metadata_sector"],
            "image_format": image_format.descriptor(),
        },
        "memory_banks": list(model["memory_banks"].values()),
        "reservations": [model["reservation"]],
        "stack_alignment_bytes": model["stack_alignment_bytes"],
        "stacks": list(model["stacks"].values()),
    }


def _boot_contract(layout: dict[str, Any]) -> dict[str, Any]:
    """Fields shared by bootloader and application images; the application stack is application-private."""
    shared = dict(layout)
    shared["stacks"] = [stack for stack in layout["stacks"] if stack["image_name"] != "application"]
    return shared


def render_artifacts(layout: dict[str, Any], model: dict[str, Any] | None = None) -> dict[str, bytes]:
    """Render all generated consumers from one validated authored definition."""
    if model is None:
        model = build_model(layout)
    canonical_input = json.dumps(_boot_contract(layout), sort_keys=True, separators=(",", ":"),
                                 ensure_ascii=True).encode("utf-8")
    identity = hashlib.sha256(canonical_input).hexdigest()
    metadata = _metadata(model, identity)
    return licensed_artifacts({
        (GENERATED_DIRECTORY / "application_format.h").as_posix(): image_format.render_header(),
        (GENERATED_DIRECTORY / "bootloader_memory.ld").as_posix(): _linker_script(
            model, "bootloader").encode("utf-8"),
        (GENERATED_DIRECTORY / "application_memory.ld").as_posix(): _linker_script(
            model, "application").encode("utf-8"),
        (GENERATED_DIRECTORY / "memory_layout.h").as_posix(): _header(model, identity).encode("utf-8"),
        (GENERATED_DIRECTORY / "memory_layout.json").as_posix(): (
            json.dumps(metadata, indent=2, sort_keys=True, ensure_ascii=True) + "\n"
        ).encode("utf-8"),
    })
