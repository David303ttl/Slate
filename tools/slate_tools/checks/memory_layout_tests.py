# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Focused host and linker checks for the generated F405 memory allocation."""

from __future__ import annotations

from slate_tools.build import toolchain
from copy import deepcopy
import json
from pathlib import Path
import re
import subprocess
import tempfile

from slate_tools.generation import memory_layout
from slate_tools.images import application_format
from slate_tools.generation import memory_layout_validation
from slate_tools.common.paths import ROOT
DEFINITION_PATH = ROOT / "definitions" / "target" / "stm32f405.json"
GENERATED_ROOT = Path("firmware/generated/target")
LINKER_SCRIPTS = {
    "bootloader": GENERATED_ROOT / "bootloader_memory.ld",
    "application": GENERATED_ROOT / "application_memory.ld",
}
HEADER_PATH = GENERATED_ROOT / "memory_layout.h"
HOST_METADATA_PATH = GENERATED_ROOT / "memory_layout.json"
SRAM2_SECTION_FIXTURE_BYTES = 16
CCM_BSS_FIXTURE_BYTES = 8


class MemoryLayoutTestFailure(RuntimeError):
    """Raised when a memory layout check fails."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise MemoryLayoutTestFailure(message)


def _pass(state: dict, _name: str) -> None:
    state["checks"] += 1


def _expect_invalid(canonical_layout: dict, state: dict, name: str, mutation) -> None:
    layout = deepcopy(canonical_layout)
    mutation(layout)
    try:
        memory_layout.validate_layout(layout)
    except memory_layout.LayoutError:
        _pass(state, name)
        return
    raise MemoryLayoutTestFailure(f"invalid layout was accepted: {name}")


def _find_row(rows: list[dict], field: str, value: str) -> dict:
    for row in rows:
        if row[field] == value:
            return row
    raise MemoryLayoutTestFailure(f"canonical memory layout has no {field}={value!r}")


def _validate_negative_fixtures(layout: dict, state: dict) -> None:
    _expect_invalid(layout, state, "closed top-level schema", lambda value: value.update(unowned_field=1))
    _expect_invalid(layout, state, "fixed target identity", lambda value: value.update(target="stm32f405xx"))
    _expect_invalid(layout, state, "boolean schema version", lambda value: value.update(schema_version=True))
    _expect_invalid(layout, state, "Flash geometry mismatch", lambda value: value["flash"].update(
        size_bytes=value["flash"]["size_bytes"] + 1))
    _expect_invalid(layout, state, "non-F405 Flash base address", lambda value: value["flash"].update(
        base_address="0xFFFFFFF0"))
    _expect_invalid(layout, state, "wrong aligned Flash base", lambda value: value["flash"].update(
        base_address="0x08100000"))
    _expect_invalid(layout, state, "sector geometry mismatch", lambda value: value["flash"]["sector_groups"][0].update(
        sector_size_bytes=value["flash"]["sector_groups"][0]["sector_size_bytes"] + 1))
    _expect_invalid(layout, state, "non-F405 sector sequence", lambda value: (
        value["flash"]["sector_groups"][0].update(first_sector_index=0, sector_count=8,
                                                    sector_size_bytes=8192),
        value["flash"]["sector_groups"][1].update(first_sector_index=8, sector_count=1),
        value["flash"]["sector_groups"][2].update(first_sector_index=9, sector_count=7)))
    _expect_invalid(layout, state, "overlapping erase-sector ownership", lambda value: _find_row(
        value["regions"], "name", "application").update(first_sector_index=3))
    _expect_invalid(layout, state, "changed bootloader Flash ownership", lambda value: _find_row(
        value["regions"], "name", "bootloader").update(sector_count=5))
    _expect_invalid(layout, state, "changed application Flash ownership", lambda value: _find_row(
        value["regions"], "name", "application").update(sector_count=7))
    _expect_invalid(layout, state, "unowned Flash region", lambda value: value["regions"].append(
        {"name": "other", "first_sector_index": 12, "sector_count": 1, "kind": "firmware"}))
    _expect_invalid(layout, state, "non-base application vector address", lambda value: value["application"].update(
        vector_table_offset_bytes=4))
    _expect_invalid(layout, state, "application vector outside its region", lambda value: value["application"].update(
        vector_table_offset_bytes=value["flash"]["size_bytes"]))
    _expect_invalid(layout, state, "duplicate SRAM bank name", lambda value: _find_row(
        value["memory_banks"], "name", "ccm").update(name="sram1"))
    _expect_invalid(layout, state, "wrong but non-overlapping SRAM1 base", lambda value: _find_row(
        value["memory_banks"], "name", "sram1").update(base_address="0x1FFFF000"))
    _expect_invalid(layout, state, "wrong SRAM2 physical size", lambda value: _find_row(
        value["memory_banks"], "name", "sram2").update(size_bytes=8192))
    _expect_invalid(layout, state, "wrong CCM bank base", lambda value: _find_row(
        value["memory_banks"], "name", "ccm").update(base_address="0x10001000"))
    _expect_invalid(layout, state, "wrong CCM physical size", lambda value: _find_row(
        value["memory_banks"], "name", "ccm").update(size_bytes=69632))
    _expect_invalid(layout, state, "reset reservation has wrong size", lambda value: value["reservations"][0].update(
        size_bytes=20))
    _expect_invalid(layout, state, "reset reservation beyond SRAM2", lambda value: value["reservations"][0].update(
        size_bytes=_find_row(value["memory_banks"], "name", value["reservations"][0]["bank_name"])["size_bytes"] + 1))
    _expect_invalid(layout, state, "stack overlapping reset reservation", lambda value: _find_row(
        value["stacks"], "image_name", "application").update(bank_name="sram2"))
    _expect_invalid(layout, state, "stack larger than its SRAM bank", lambda value: _find_row(
        value["stacks"], "image_name", "application").update(
            size_bytes=_find_row(value["memory_banks"], "name", "sram1")["size_bytes"] + 1))
    _expect_invalid(layout, state, "unaligned application stack allocation", lambda value: _find_row(
        value["stacks"], "image_name", "application").update(
            size_bytes=_find_row(value["stacks"], "image_name", "application")["size_bytes"] + 1))
    _expect_invalid(layout, state, "changed stack alignment", lambda value: value.update(
        stack_alignment_bytes=4))


def _validate_address_range_boundaries(state: dict) -> None:
    maximum_address = memory_layout_validation.UINT32_MAX
    try:
        exclusive_end = memory_layout_validation._fits_address_range(
            maximum_address - 1, 1, "maximum 32-bit range fixture")
    except memory_layout.LayoutError as error:
        raise MemoryLayoutTestFailure(
            f"maximum representable exclusive end was rejected: {error}") from error
    _require(exclusive_end == maximum_address,
             "maximum representable exclusive end changed")
    _pass(state, "maximum 32-bit exclusive range end accepted")

    try:
        memory_layout_validation._fits_address_range(
            maximum_address - 1, 2, "overflowing 32-bit range fixture")
    except memory_layout.LayoutError:
        _pass(state, "32-bit address range overflow rejected")
    else:
        raise MemoryLayoutTestFailure("32-bit address range overflow was accepted")


def _validate_generated_bytes(layout: dict, state: dict) -> dict[str, bytes]:
    artifacts = memory_layout.render_artifacts(layout)
    _require(artifacts == memory_layout.render_artifacts(layout),
             "rendered memory layout artifacts are nondeterministic")

    with tempfile.TemporaryDirectory(prefix="slate-layout-generation-") as temporary:
        output_root = Path(temporary)
        memory_layout.generate(definition_path=DEFINITION_PATH, output_root=output_root)
        for relative_path, expected in artifacts.items():
            actual_path = output_root / Path(relative_path)
            _require(actual_path.is_file(), f"generator omitted {relative_path}")
            _require(actual_path.read_bytes() == expected,
                     f"generator bytes differ from renderer for {relative_path}")
        fresh_result = memory_layout.generate(check=True, definition_path=DEFINITION_PATH,
                                              output_root=output_root)
        _require(fresh_result is True, "freshness check did not report current generated output")

        generated_paths = list(artifacts)
        _require(bool(generated_paths), "generator produced no owned outputs")
        stale_path = output_root / Path(generated_paths[0])
        stale_bytes = stale_path.read_bytes()
        stale_path.write_bytes(stale_bytes + b"\n")
        try:
            memory_layout.generate(
                check=True, definition_path=DEFINITION_PATH, output_root=output_root)
        except memory_layout.LayoutError:
            _pass(state, "stale generated output rejected")
        else:
            raise MemoryLayoutTestFailure("freshness check accepted modified generated output")

    _pass(state, "deterministic generated artifacts and freshness")
    return artifacts


def _validate_duplicate_json_keys(state: dict) -> None:
    duplicate_document = '{"schema_version":1,"schema_version":1}'
    with tempfile.TemporaryDirectory(prefix="slate-layout-invalid-json-") as temporary:
        definition = Path(temporary) / "duplicate.json"
        definition.write_text(duplicate_document, encoding="utf-8")
        try:
            memory_layout.load_layout(definition)
        except memory_layout.LayoutError:
            _pass(state, "duplicate JSON key rejected")
        else:
            raise MemoryLayoutTestFailure("duplicate JSON key was accepted")


def _validate_authored_stack_change(layout: dict, state: dict) -> None:
    edited_layout = deepcopy(layout)
    stack = _find_row(edited_layout["stacks"], "image_name", "application")
    stack["size_bytes"] += edited_layout["stack_alignment_bytes"]
    memory_layout.validate_layout(edited_layout)
    artifacts = memory_layout.render_artifacts(edited_layout)
    metadata = json.loads(artifacts[HOST_METADATA_PATH.as_posix()])
    generated_stack = _find_row(metadata["stacks"], "image_name", "application")
    _require(generated_stack["size_bytes"] == stack["size_bytes"],
             "host metadata did not consume the authored application stack bound")
    bank = _find_row(metadata["memory_banks"], "name", stack["bank_name"])
    expected_stack_start = bank["end_address_exclusive"] - stack["size_bytes"]
    _require(generated_stack["start_address"] == expected_stack_start,
             "host metadata did not derive the edited stack boundary")
    header = artifacts[HEADER_PATH.as_posix()].decode("utf-8")
    script = artifacts[LINKER_SCRIPTS["application"].as_posix()].decode("utf-8")
    _require(
        f"#define SLATE_LAYOUT_APPLICATION_STACK_LOWER_BOUND_ADDRESS UINT32_C(0x{expected_stack_start:08X})" in header
        and f"#define SLATE_LAYOUT_APPLICATION_STACK_SIZE_BYTES UINT32_C({stack['size_bytes']})" in header,
        "generated C constants did not consume the edited stack allocation",
    )
    _require(f"__slate_stack_bottom__ = 0x{expected_stack_start:08X};" in script
             and f"__slate_stack_size_bytes__ = {stack['size_bytes']};" in script,
             "generated linker symbols did not consume the edited stack allocation")
    _pass(state, "legal authored stack bound flows into linker, header and host metadata")


def _header_numeric_macros(header_bytes: bytes) -> dict[str, int]:
    macros: dict[str, int] = {}
    for name, raw_value in re.findall(
        r"^\s*#\s*define\s+(SLATE_LAYOUT_[A-Z0-9_]+)\s+UINT32_C\((0[xX][0-9A-Fa-f]+|[0-9]+)\)",
        header_bytes.decode("utf-8"),
        re.MULTILINE,
    ):
        macros[name] = int(raw_value, 0)
    _require(bool(macros), "generated C header has no numeric layout constants")
    return macros


def _compile_generated_header(header_path: Path, temporary: Path, macros: dict[str, int], state: dict) -> None:
    arm_profile = toolchain.compiler_profile("arm")
    compiler = toolchain.tool("SLATE_ARM_GCC")
    cxx = toolchain.tool("SLATE_ARM_GXX")
    assertions = "\n".join(
        f"_Static_assert({name} == {value}U, \"generated host/firmware layout agreement\");"
        for name, value in macros.items()
    )
    c_source = temporary / "layout_header_c.c"
    c_source.write_text(
        '#include "memory_layout.h"\n' + assertions + "\nint layout_header_c(void) { return 0; }\n",
        encoding="utf-8",
    )
    c_object = temporary / "layout_header_c.o"
    toolchain.run([compiler, *arm_profile["cFlags"], "-ffreestanding", "-c",
                        str(c_source), "-o", str(c_object)], cwd=ROOT)

    cxx_assertions = "\n".join(
        f"static_assert({name} == {value}U, \"generated host/firmware layout agreement\");"
        for name, value in macros.items()
    )
    cxx_source = temporary / "layout_header_cpp.cpp"
    cxx_source.write_text(
        '#include "memory_layout.h"\n' + cxx_assertions + "\nint layout_header_cpp() { return 0; }\n",
        encoding="utf-8",
    )
    cxx_object = temporary / "layout_header_cpp.o"
    toolchain.run([cxx, *arm_profile["cxxFlags"], "-ffreestanding", "-c",
                        str(cxx_source), "-o", str(cxx_object)], cwd=ROOT)
    _pass(state, "generated C constants are C11 constant expressions")
    _pass(state, "generated C++ constants are C++17 constant expressions")


def _c_fixture(*, section: str | None = None, array_bytes: int = 0,
               sram2_bytes: int = 0, ccm_bytes: int = 0) -> str:
    extra = ""
    if section is not None:
        if section in (".bss", ".noinit", ".sram2_bss", ".ccm_bss"):
            section_attribute = f'__attribute__((section("{section}"))) ' if section != ".bss" else ""
            extra = (f'{section_attribute}volatile unsigned char '
                     f'layout_fixture_payload[{array_bytes}];\n')
        else:
            extra = (f'__attribute__((section("{section}"), used)) '
                     f'const unsigned char layout_fixture_payload[{array_bytes}] = {{1}};\n')
    sram2_section = (
        f'__attribute__((section(".sram2_bss"))) volatile unsigned char '
        f'layout_fixture_sram2[{sram2_bytes}];\n' if sram2_bytes else ""
    )
    ccm_section = (
        f'__attribute__((section(".ccm_bss"))) volatile unsigned char '
        f'layout_fixture_ccm_bss[{ccm_bytes}];\n' if ccm_bytes else ""
    )
    return "\n".join((
        "#include <stdint.h>",
        "extern unsigned char __slate_stack_top__[];",
        "void Reset_Handler(void) {}",
        '__attribute__((section(".isr_vector"), used)) '
        "void (* const layout_fixture_vectors[])(void) = {",
        "    (void (*)(void))__slate_stack_top__, Reset_Handler",
        "};",
        "volatile uint32_t layout_fixture_initialized = 7;",
        "volatile uint32_t layout_fixture_zero_fill[8];",
        '__attribute__((section(".sram2_data"))) volatile uint32_t layout_fixture_sram2_initialized = 9;',
        '__attribute__((section(".ccm"))) volatile uint32_t layout_fixture_ccm_initialized = 11;',
        '__attribute__((section(".noinit"))) volatile uint32_t layout_fixture_noinit[8];',
        sram2_section,
        ccm_section,
        extra,
        "",
    ))


def _compile_fixture(source: Path, output: Path) -> None:
    arm_profile = toolchain.compiler_profile("arm")
    toolchain.run([
        toolchain.tool("SLATE_ARM_GCC"), *arm_profile["cFlags"],
        "-ffreestanding", "-ffunction-sections", "-fdata-sections", "-fno-common",
        "-c", str(source), "-o", str(output),
    ], cwd=ROOT)


def _link_fixture(script: Path, obj: Path, output: Path, map_path: Path,
                  required_link_flags: list[str],
                  *, section_starts: dict[str, int] | None = None) -> subprocess.CompletedProcess:
    arm_profile = toolchain.compiler_profile("arm")
    command = [
        toolchain.tool("SLATE_ARM_GCC"), *arm_profile["cFlags"], "-nostdlib",
        str(obj), f"-T{script}", f"-Wl,-Map={map_path}", "-o", str(output),
    ]
    command[command.index(f"-Wl,-Map={map_path}"):command.index(f"-Wl,-Map={map_path}")] = [
        f"-Wl,{flag}" for flag in required_link_flags
    ]
    for section_name, address in (section_starts or {}).items():
        command.insert(-2, f"-Wl,--section-start={section_name}={address:#x}")
    args = [str(value) for value in command]
    return subprocess.run(args, cwd=ROOT, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, encoding="utf-8", errors="replace", check=False)


def _nm_symbols(elf: Path) -> dict[str, int]:
    output = toolchain.run([toolchain.tool("SLATE_ARM_NM"), "-n", str(elf)], capture=True)
    result: dict[str, int] = {}
    for line in output.splitlines():
        fields = line.split()
        if len(fields) == 3:
            try:
                result[fields[2]] = int(fields[0], 16)
            except ValueError:
                continue
    return result


def _objdump_sections(elf: Path) -> dict[str, dict[str, int]]:
    output = toolchain.run([toolchain.tool("SLATE_ARM_OBJDUMP"), "-h", str(elf)], capture=True)
    sections: dict[str, dict[str, int]] = {}
    lines = output.splitlines()
    for index, line in enumerate(lines):
        match = re.match(r"^\s*\d+\s+(\S+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", line)
        if not match:
            continue
        flags = lines[index + 1] if index + 1 < len(lines) else ""
        sections[match.group(1)] = {
            "size": int(match.group(2), 16),
            "vma": int(match.group(3), 16),
            "lma": int(match.group(4), 16),
            "allocatable": int("ALLOC" in flags),
            "loadable": int("LOAD" in flags and "CONTENTS" in flags),
        }
    return sections


def _expect_link_failure(name: str, script: Path, source_text: str,
                         required_link_flags: list[str],
                         expected_diagnostic: tuple[tuple[str, ...], ...],
                         state: dict, temporary: Path,
                         *, section_starts: dict[str, int] | None = None) -> None:
    source = temporary / f"{name}.c"
    source.write_text(source_text, encoding="utf-8")
    obj = temporary / f"{name}.o"
    _compile_fixture(source, obj)
    result = _link_fixture(script, obj, temporary / f"{name}.elf",
                          temporary / f"{name}.map", required_link_flags,
                          section_starts=section_starts)
    _assert_link_failure(name, result, expected_diagnostic, state)


def _assert_link_failure(name: str, result: subprocess.CompletedProcess,
                         expected_diagnostic: tuple[tuple[str, ...], ...], state: dict) -> None:
    _require(result.returncode != 0, f"linker accepted invalid fixture: {name}")
    output = result.stdout.lower()
    missing = [group for group in expected_diagnostic
               if not any(fragment.lower() in output for fragment in group)]
    _require(not missing,
             f"{name} failed for an unexpected reason; missing diagnostics {missing}:\n{result.stdout}")
    _pass(state, f"{name} link rejection")


def _test_allocatable_metadata_rejection(script: Path, required_link_flags: list[str],
                                         state: dict, temporary: Path) -> None:
    source = temporary / "allocated_metadata_fixture.c"
    source.write_text(_c_fixture(), encoding="utf-8")
    base_object = temporary / "allocated_metadata_fixture.o"
    _compile_fixture(source, base_object)
    objcopy = toolchain.tool("SLATE_ARM_OBJCOPY")
    for section_name in (".comment", ".ARM.attributes"):
        mutated_object = temporary / f"allocated_{section_name.lstrip('.').replace('.', '_')}.o"
        toolchain.run([
            objcopy, "--set-section-flags",
            f"{section_name}=alloc,load,readonly,data", str(base_object), str(mutated_object),
        ], cwd=ROOT)
        result = _link_fixture(
            script, mutated_object,
            temporary / f"allocated_{section_name.lstrip('.').replace('.', '_')}.elf",
            temporary / f"allocated_{section_name.lstrip('.').replace('.', '_')}.map",
            required_link_flags,
        )
        _assert_link_failure(
            f"allocatable_{section_name.lstrip('.').replace('.', '_')}", result,
            (("allocatable metadata sections are unsupported",),), state,
        )


def _metadata_region(metadata: dict, region_name: str) -> dict:
    return _find_row(metadata["regions"], "name", region_name)


def _metadata_bank(metadata: dict, bank_name: str) -> dict:
    return _find_row(metadata["memory_banks"], "name", bank_name)


def _test_linker_scripts(artifacts: dict[str, bytes], metadata: dict,
                         state: dict, temporary: Path) -> None:
    required_link_flags = metadata["required_link_flags"]
    _require("--orphan-handling=error" in required_link_flags,
             "generated host metadata omits the required allocatable orphan gate")
    scripts: dict[str, Path] = {}
    for image_name, relative_path in LINKER_SCRIPTS.items():
        script_path = temporary / relative_path.name
        script_path.write_bytes(artifacts[str(relative_path).replace("\\", "/")])
        scripts[image_name] = script_path

    source = temporary / "layout_link_fixture.c"
    source.write_text(_c_fixture(sram2_bytes=SRAM2_SECTION_FIXTURE_BYTES,
                                 ccm_bytes=CCM_BSS_FIXTURE_BYTES), encoding="utf-8")
    obj = temporary / "layout_link_fixture.o"
    _compile_fixture(source, obj)

    for image_name, script in scripts.items():
        elf = temporary / f"{image_name}_layout_fixture.elf"
        map_path = temporary / f"{image_name}_layout_fixture.map"
        result = _link_fixture(script, obj, elf, map_path, required_link_flags)
        _require(result.returncode == 0,
                 f"generated {image_name} linker script rejected valid fixture:\n{result.stdout}")
        symbols = _nm_symbols(elf)
        required_symbols = (
            "__slate_stack_bottom__", "__slate_stack_top__", "__slate_stack_size_bytes__",
            "__slate_reset_request_start__", "__slate_reset_request_end_exclusive__",
        )
        _require(all(symbol in symbols for symbol in required_symbols),
                 f"generated {image_name} ELF omits stack/reset reservation symbols")
        reset_start = symbols["__slate_reset_request_start__"]
        reset_end = symbols["__slate_reset_request_end_exclusive__"]
        stack_bottom = symbols["__slate_stack_bottom__"]
        stack_top = symbols["__slate_stack_top__"]
        _require(reset_start < reset_end, f"{image_name} reset reservation is empty or reversed")
        _require(stack_bottom < stack_top, f"{image_name} stack bounds are empty or reversed")
        _require(stack_top - stack_bottom == symbols["__slate_stack_size_bytes__"],
                 f"{image_name} stack symbols disagree with declared stack size")
        _require(stack_top <= reset_start or reset_end <= stack_bottom,
                 f"{image_name} stack intersects the reset request reservation")

        sections = _objdump_sections(elf)
        allocated = [section for section in sections.values()
                     if section["allocatable"] and section["size"] > 0]
        _require(bool(allocated), f"{image_name} ELF has no allocatable fixture sections")
        image_flash = _metadata_region(metadata, image_name)
        sram1 = _metadata_bank(metadata, "sram1")
        stack = _find_row(metadata["stacks"], "image_name", image_name)
        sram2 = _metadata_bank(metadata, "sram2")
        reset = metadata["reservations"][0]
        ccm = _metadata_bank(metadata, "ccm")
        def usable_end(bank: dict) -> int:
            inside = bank["start_address"] <= stack["start_address"] < bank["end_address_exclusive"]
            return stack["start_address"] if inside else bank["end_address_exclusive"]

        allowed_vma_ranges = (
            (image_flash["start_address"], image_flash["end_address_exclusive"]),
            (sram1["start_address"], usable_end(sram1)),
            (sram2["start_address"], reset["start_address"]),
            (ccm["start_address"], usable_end(ccm)),
        )
        for section in allocated:
            section_start = section["vma"]
            section_end = section_start + section["size"]
            _require(any(start <= section_start and section_end <= end
                         for start, end in allowed_vma_ranges),
                     f"{image_name} allocatable section escaped its image, usable SRAM or CCM")
            if section["loadable"]:
                _require(image_flash["start_address"] <= section["lma"]
                         and section["lma"] + section["size"] <= image_flash["end_address_exclusive"],
                         f"{image_name} loadable section escaped its image Flash allocation")

        initialized_sections = (".data", ".sram2_data", ".ccm")
        section_symbols = {
            ".data": ("__data_start__", "__data_end__", "__data_load_start__"),
            ".sram2_data": ("__sram2_data_start__", "__sram2_data_end__", "__sram2_data_load_start__"),
            ".ccm": ("__ccm_data_start__", "__ccm_data_end__", "__ccm_data_load_start__"),
            ".bss": ("__bss_start__", "__bss_end__", None),
            ".sram2_bss": ("__sram2_bss_start__", "__sram2_bss_end__", None),
            ".ccm_bss": ("__ccm_bss_start__", "__ccm_bss_end__", None),
        }
        for section_name, (start_symbol, end_symbol, load_symbol) in section_symbols.items():
            section = sections.get(section_name)
            if section is None or section["size"] == 0:
                continue
            _require(symbols.get(start_symbol) == section["vma"]
                     and symbols.get(end_symbol) == section["vma"] + section["size"],
                     f"{image_name} {section_name} boundary symbols disagree with the ELF section")
            if load_symbol is not None:
                _require(symbols.get(load_symbol) == section["lma"],
                         f"{image_name} {section_name} load symbol disagrees with the ELF LMA")
        for section_name in initialized_sections:
            initialized = sections.get(section_name)
            _require(initialized is not None and initialized["size"] > 0,
                     f"{image_name} fixture did not produce {section_name} initialized data")
            _require(image_flash["start_address"] <= initialized["lma"]
                     and initialized["lma"] + initialized["size"] <= image_flash["end_address_exclusive"],
                     f"{image_name} {section_name} load address escaped its image Flash allocation")
        _pass(state, f"{image_name} initialized SRAM/CCM load addresses remain in its image Flash allocation")

        _require(map_path.is_file(), f"{image_name} linker map was not emitted")
        _pass(state, f"{image_name} sections and stack avoid the reset reservation")

    application = scripts["application"]
    _test_allocatable_metadata_rejection(application, required_link_flags, state, temporary)
    _expect_link_failure(
        "authored_application_metadata", application,
        _c_fixture(section=".image_metadata", array_bytes=16), required_link_flags,
        (("orphan",), (".image_metadata",)), state, temporary,
    )
    _expect_link_failure(
        "oversized_application_vectors", application,
        _c_fixture(section=".isr_vector.extra", array_bytes=application_format.MANIFEST_OFFSET_BYTES),
        required_link_flags, (("vectors overlap application manifest",),), state, temporary,
    )

    image_overflow_cases = []
    for image_name, script in scripts.items():
        image_size = _metadata_region(metadata, image_name)["size_bytes"]
        image_overflow_cases.append((image_name, script, image_size))
    for image_name, script, image_size in image_overflow_cases:
        _expect_link_failure(
            f"oversized_{image_name}", script,
            _c_fixture(section=".text.layout_oversized", array_bytes=image_size + 1),
            required_link_flags, (("flash",), ("overflow", "not within")), state, temporary,
        )

    _expect_link_failure(
        "unowned_allocatable_section", application,
        _c_fixture(section=".unowned_allocatable", array_bytes=metadata["stack_alignment_bytes"]),
        required_link_flags, (("orphan",), (".unowned_allocatable",)), state, temporary,
    )

    app_stack = _find_row(metadata["stacks"], "image_name", "application")

    def available_bytes(bank: dict) -> int:
        stacked = bank["start_address"] <= app_stack["start_address"] < bank["end_address_exclusive"]
        return bank["size_bytes"] - (app_stack["size_bytes"] if stacked else 0)

    sram1 = _metadata_bank(metadata, "sram1")
    _expect_link_failure(
        "sram1_overflow", application,
        _c_fixture(section=".bss", array_bytes=available_bytes(sram1) + 1),
        required_link_flags, (("sram1",), ("overflow", "not within")), state, temporary,
    )

    sram2 = _metadata_bank(metadata, "sram2")
    reset = metadata["reservations"][0]
    sram2_available_bytes = reset["start_address"] - sram2["start_address"]
    _expect_link_failure(
        "sram2_reset_overflow", application,
        _c_fixture(section=".sram2_bss", array_bytes=sram2_available_bytes + 1),
        required_link_flags, (("sram2",), ("overflow", "not within")), state, temporary,
    )

    ccm = _metadata_bank(metadata, "ccm")
    _expect_link_failure(
        "ccm_overflow", application,
        _c_fixture(section=".ccm_bss", array_bytes=available_bytes(ccm) + 1),
        required_link_flags, (("ccm",), ("overflow", "not within")), state, temporary,
    )

    _expect_link_failure(
        "reset_reservation_section_start", application, _c_fixture(sram2_bytes=metadata["stack_alignment_bytes"]),
        required_link_flags, (("sram2",), ("reset", "not within", "overflow")), state, temporary,
        section_starts={".sram2_bss": reset["start_address"]},
    )
    _expect_link_failure(
        "stack_reservation_section_start", application, _c_fixture(),
        required_link_flags, (("sram1",), ("stack", "not within", "overflow")), state, temporary,
        section_starts={".bss": app_stack["start_address"]},
    )


def _validate_generated_metadata(layout: dict, artifacts: dict[str, bytes], state: dict) -> dict:
    header = artifacts[str(HEADER_PATH).replace("\\", "/")]
    metadata = json.loads(artifacts[str(HOST_METADATA_PATH).replace("\\", "/")])
    _require(metadata["target"] == layout["target"],
             "generated host metadata target differs from the authored target")
    _require(metadata["flash"]["base_address"] == int(layout["flash"]["base_address"], 0)
             and metadata["flash"]["size_bytes"] == layout["flash"]["size_bytes"],
             "generated host Flash range differs from the authored Flash definition")
    _require(len(metadata["flash"]["sector_groups"]) == len(layout["flash"]["sector_groups"]),
             "generated Flash sector-group count differs from the authored geometry")
    for authored, actual in zip(layout["flash"]["sector_groups"], metadata["flash"]["sector_groups"]):
        for field in ("first_sector_index", "sector_count", "sector_size_bytes"):
            _require(actual[field] == authored[field],
                     f"generated Flash sector metadata disagrees on {field}")
    for region in layout["regions"]:
        actual = _metadata_region(metadata, region["name"])
        for field in ("kind", "first_sector_index", "sector_count"):
            _require(actual[field] == region[field],
                     f"generated {region['name']} metadata disagrees on {field}")
    for bank in layout["memory_banks"]:
        actual = _metadata_bank(metadata, bank["name"])
        _require(actual["start_address"] == int(bank["base_address"], 0)
                 and actual["size_bytes"] == bank["size_bytes"],
                 f"generated {bank['name']} metadata differs from its authored bank")
    for stack in layout["stacks"]:
        actual = _find_row(metadata["stacks"], "image_name", stack["image_name"])
        _require(actual["bank_name"] == stack["bank_name"]
                 and actual["size_bytes"] == stack["size_bytes"],
                 f"generated {stack['image_name']} stack metadata differs from its authored bound")
    reservation = layout["reservations"][0]
    actual_reservation = metadata["reservations"][0]
    _require(actual_reservation["name"] == reservation["name"]
             and actual_reservation["bank_name"] == reservation["bank_name"]
             and actual_reservation["size_bytes"] == reservation["size_bytes"],
             "generated reset reservation differs from its authored definition")
    _require(metadata["required_link_flags"] == ["--orphan-handling=error"],
             "host metadata does not carry the selected orphan rejection flag")
    application_region = _metadata_region(metadata, "application")
    _require(metadata["application"]["vector_table_address"] == application_region["start_address"]
             + layout["application"]["vector_table_offset_bytes"],
             "generated application vector address differs from its authored offset")
    _require(metadata["application"]["metadata_sector"]
             == metadata["flash"]["sectors"][application_region["first_sector_index"]],
             "application metadata sector is not the first application erase sector")
    _require(metadata["application"]["image_format"] == application_format.descriptor(),
             "generated image format differs from its canonical authority")

    macros = _header_numeric_macros(header)
    expected_macros = {
        "SLATE_LAYOUT_SCHEMA_VERSION": metadata["schema_version"],
        "SLATE_LAYOUT_FLASH_BASE_ADDRESS": metadata["flash"]["base_address"],
        "SLATE_LAYOUT_FLASH_SIZE_BYTES": metadata["flash"]["size_bytes"],
        "SLATE_LAYOUT_FLASH_END_ADDRESS_EXCLUSIVE": metadata["flash"]["end_address_exclusive"],
        "SLATE_LAYOUT_FLASH_SECTOR_COUNT": len(metadata["flash"]["sectors"]),
        "SLATE_LAYOUT_STACK_ALIGNMENT_BYTES": metadata["stack_alignment_bytes"],
        "SLATE_LAYOUT_APPLICATION_VECTOR_TABLE_ADDRESS": metadata["application"]["vector_table_address"],
        "SLATE_LAYOUT_APPLICATION_METADATA_SECTOR_START_ADDRESS": metadata["application"]["metadata_sector"]["start_address"],
        "SLATE_LAYOUT_APPLICATION_METADATA_SECTOR_END_ADDRESS_EXCLUSIVE": metadata["application"]["metadata_sector"]["end_address_exclusive"],
        "SLATE_LAYOUT_APPLICATION_METADATA_SECTOR_SIZE_BYTES": metadata["application"]["metadata_sector"]["size_bytes"],
    }
    for index, group in enumerate(metadata["flash"]["sector_groups"]):
        prefix = f"SLATE_LAYOUT_FLASH_SECTOR_GROUP_{index}"
        expected_macros[f"{prefix}_FIRST_SECTOR_INDEX"] = group["first_sector_index"]
        expected_macros[f"{prefix}_SECTOR_COUNT"] = group["sector_count"]
        expected_macros[f"{prefix}_SECTOR_SIZE_BYTES"] = group["sector_size_bytes"]
    for region in metadata["regions"]:
        prefix = f"SLATE_LAYOUT_FLASH_{region['name'].upper()}"
        expected_macros[f"{prefix}_START_ADDRESS"] = region["start_address"]
        expected_macros[f"{prefix}_END_ADDRESS_EXCLUSIVE"] = region["end_address_exclusive"]
        expected_macros[f"{prefix}_SIZE_BYTES"] = region["size_bytes"]
        expected_macros[f"{prefix}_FIRST_SECTOR_INDEX"] = region["first_sector_index"]
        expected_macros[f"{prefix}_SECTOR_COUNT"] = region["sector_count"]
    for bank in metadata["memory_banks"]:
        prefix = f"SLATE_LAYOUT_{bank['name'].upper()}"
        expected_macros[f"{prefix}_BASE_ADDRESS"] = bank["start_address"]
        expected_macros[f"{prefix}_END_ADDRESS_EXCLUSIVE"] = bank["end_address_exclusive"]
        expected_macros[f"{prefix}_SIZE_BYTES"] = bank["size_bytes"]
    for row in metadata["reservations"]:
        prefix = f"SLATE_LAYOUT_{row['name'].upper()}"
        expected_macros[f"{prefix}_START_ADDRESS"] = row["start_address"]
        expected_macros[f"{prefix}_END_ADDRESS_EXCLUSIVE"] = row["end_address_exclusive"]
        expected_macros[f"{prefix}_SIZE_BYTES"] = row["size_bytes"]
    for stack in metadata["stacks"]:
        prefix = f"SLATE_LAYOUT_{stack['image_name'].upper()}_STACK"
        expected_macros[f"{prefix}_LOWER_BOUND_ADDRESS"] = stack["start_address"]
        expected_macros[f"{prefix}_UPPER_BOUND_ADDRESS_EXCLUSIVE"] = stack["end_address_exclusive"]
        expected_macros[f"{prefix}_SIZE_BYTES"] = stack["size_bytes"]
    _require(macros == expected_macros,
             "generated C constants differ from host range metadata")
    identity = metadata["layout_identity_sha256"]
    _require(f'#define SLATE_LAYOUT_IDENTITY_SHA256 "{identity}"' in header.decode("utf-8"),
             "C header and host metadata layout identities disagree")
    with tempfile.TemporaryDirectory(prefix="slate-layout-header-") as temporary_name:
        temporary = Path(temporary_name)
        header_path = temporary / "memory_layout.h"
        header_path.write_bytes(header)
        _compile_generated_header(header_path, temporary, macros, state)
    _pass(state, "host range metadata matches authored layout")
    return metadata


def run() -> None:
    """Run target-layout mutation, generation, ABI and linker placement checks."""
    state = {"checks": 0}
    layout = memory_layout.load_layout(DEFINITION_PATH)
    memory_layout.validate_layout(layout)
    _pass(state, "canonical F405 layout passes closed-schema validation")
    _validate_negative_fixtures(layout, state)
    _validate_address_range_boundaries(state)
    _validate_duplicate_json_keys(state)
    _validate_authored_stack_change(layout, state)
    artifacts = _validate_generated_bytes(layout, state)
    metadata = _validate_generated_metadata(layout, artifacts, state)
    with tempfile.TemporaryDirectory(prefix="slate-layout-link-") as temporary_name:
        _test_linker_scripts(artifacts, metadata, state, Path(temporary_name))
    print(f"PASS memory layout: {state['checks']} allocation, freshness, C ABI and linker checks")
