# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Build and inspect the separately bounded production image foundations."""

from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import struct

from slate_tools import environment
from slate_tools.build import command_line
from slate_tools.build import compile_commands
from slate_tools.build import elf_attributes
from slate_tools.build import toolchain
from slate_tools.common.paths import MEMORY_LAYOUT, ROOT

from slate_tools.common.arm import THUMB_ENTRY_BIT, thumb_entry_in_range
from slate_tools.common import licensing
from slate_tools.common.files import read_json, canonical_json_bytes
from slate_tools.build import production_policy
from slate_tools.build import runtime_policy
from slate_tools.images import application_format
from slate_tools.images import application_image
from slate_tools.images import artifacts as image_artifacts
BUILD = ROOT / "build" / "firmware"
IMAGES = ("bootloader", "application")
LANGUAGES = ("c", "cxx")
FIRMWARE_SOURCE_SUFFIXES = frozenset((".c", ".cpp", ".h", ".def", ".ld"))
SOURCE_INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])([^">]+)[">]')
PRODUCTION_CMAKE_INPUTS = (
    "cmake/SlateCompileProfiles.cmake",
    "cmake/SlateImages.cmake",
    "cmake/SlatePreProject.cmake",
    "cmake/SlateProjectSetup.cmake",
    "cmake/arm-none-eabi-toolchain.cmake",
)
IMAGE_CMAKE_INPUTS = {
    "application": ("cmake/SlateApplicationImage.cmake",),
    "bootloader": ("cmake/SlateBootloaderImage.cmake",),
}
OPTIMIZATION_LEVELS = frozenset(("-O0", "-O1", "-O2", "-O3", "-Os", "-Oz"))
ELF_FORBIDDEN_SYMBOLS = re.compile(
    r"malloc|calloc|realloc|aligned_alloc|(?:^|_)free(?:_r)?$|strdup|strndup|asprintf|vasprintf|_Zn[aw]|_Zd[al]|__cxa|__gxx|_ZTI|_ZTV|__atomic_|__sync_|"
    r"_GLOBAL__sub_I|__static_initialization|__libc_init|__libc_fini|pthread|(?:^|_)sbrk|__aeabi_atexit|"
    r"_Unwind|__gnu_unwind|__aeabi_unwind|basic_ostream|basic_istream|ios_base|__gthread|basic_string|_ZNSt6thread|_ZNSt6locale|_ZSt[34](?:cin|cout|cerr|clog)|__Heap|__heap|"
    r"__aeabi_(?:d|cd|[a-z0-9]+2d)|__(?:add|sub|mul|div|neg|cmp|eq|ne|ge|gt|le|lt|unord|extend|trunc|fix|float)\w*(?:df|tf|xf)\w*|"
    r"^(?:acos|acosh|asin|asinh|atan|atan2|atanh|cbrt|ceil|copysign|cos|cosh|erf|erfc|exp|exp2|expm1|fabs|fdim|floor|fma|fmax|fmin|fmod|frexp|hypot|ilogb|ldexp|lgamma|llrint|llround|log|log10|log1p|log2|logb|lrint|lround|modf|nan|nearbyint|nextafter|nexttoward|pow|remainder|remquo|rint|round|scalbln|scalbn|sin|sinh|sqrt|tan|tanh|tgamma|trunc)(?:l)?$")
EMPTY_SECTIONS = {".preinit_array", ".init_array", ".fini_array", ".ctors", ".dtors", ".ARM.extab", ".ARM.exidx", ".eh_frame", ".eh_frame_hdr", ".gcc_except_table", ".heap", ".stack_heap", ".init", ".fini", ".forbidden_initialization"}


_PREPARATION_MARKER = object()


@dataclass(frozen=True)
class _BuildPreparation:
    owners: tuple[str, ...]
    timing: bool
    source_identities: tuple[bytes, ...]
    marker: object


def configuration():
    lock = toolchain.load_lock()
    config = lock["production"]
    validate_configuration(config, lock["commonCompileFlags"])
    return config


def validate_configuration(config, common_compile_flags=()):
    flags = config["compileFlags"]
    image_optimization = config.get("imageOptimization")
    if (not isinstance(image_optimization, dict) or set(image_optimization) != set(IMAGES) or
            any(not isinstance(image_optimization[image], dict) or
                set(image_optimization[image]) != set(LANGUAGES) or
                any(not isinstance(image_optimization[image][language], str) or
                    image_optimization[image][language] not in OPTIMIZATION_LEVELS
                    for language in LANGUAGES) for image in IMAGES)):
        raise RuntimeError("production images must define one locked optimization level per language")
    profile_flags = list(common_compile_flags) + list(flags)
    if (len(profile_flags) != len(set(profile_flags)) or
            any(flag.startswith("-O") for flag in profile_flags) or
            any(flag.startswith(("-std=", "-m", "-ffp-contract=")) or
                flag in {"-fexceptions", "-frtti", "-ffast-math",
                         "-funsafe-math-optimizations", "-ffinite-math-only",
                         "-fno-signed-zeros", "-fassociative-math",
                         "-freciprocal-math"} for flag in flags)):
        raise RuntimeError("production options override the locked language/runtime/target profile")


def sources(image):
    config = configuration()
    return config["sharedSources"] + config["imageSources"][image]


def _images_for(*, timing=False, owners=None):
    if owners is None:
        return ("application",) if timing else IMAGES
    selected = tuple(owners)
    if (not selected or len(selected) != len(set(selected))
            or any(image not in IMAGES for image in selected)):
        raise ValueError(f"invalid production image owners: {selected!r}")
    if timing and "bootloader" in selected:
        raise ValueError("timing builds can select only the application image")
    return tuple(image for image in IMAGES if image in selected)


def image_compile_flags(image, language):
    config = configuration()
    if image not in IMAGES or language not in LANGUAGES:
        raise ValueError(f"unknown production image or language: {image} {language}")
    return config["compileFlags"] + [config["imageOptimization"][image][language]]


def path_prefix_flags():
    roots = dict.fromkeys((ROOT.as_posix(), str(ROOT)))
    return [prefix + root + "=." for prefix in configuration()["pathPrefixOptions"] for root in roots]


def _configure(preset="firmware"):
    command = [toolchain.tool("SLATE_CMAKE"), "--preset", preset]
    toolchain.run(command)


def _audit_commands(directory=BUILD, *, timing=False, owners=None):
    entries = read_json(directory / "compile_commands.json")
    selected_images = _images_for(timing=timing, owners=owners)
    if set(selected_images) != set(_images_for(timing=timing)):
        selected_targets = {f"slate_{image}.dir" for image in selected_images}
        entries = [entry for entry in entries
                   if selected_targets.intersection(compile_commands.object_path(entry).parts)]
    expected_sources = Counter()
    for image in selected_images:
        for source in sources(image):
            expected_sources[str((ROOT / source).resolve())] += 1
    if Counter(str(Path(e["file"]).resolve()) for e in entries) != expected_sources:
        raise RuntimeError("production compile source set differs from selected image owners")
    if set(selected_images) == set(IMAGES):
        firmware = (ROOT / "firmware").resolve()
        registered = {Path(path) for path in expected_sources}
        owned = {path for path in registered if path.is_relative_to(firmware)}
        if {path.resolve() for path in firmware.rglob("*") if path.suffix in {".c", ".cpp"}} != owned:
            raise RuntimeError("production source omitted from image targets")
    lock = toolchain.load_lock()
    audited_commands = []
    for entry in entries:
        source = Path(entry["file"])
        args = compile_commands.compile_arguments(entry)
        if args.count("-c") != 1 or args.count("-o") != 1:
            raise RuntimeError(f"{source}: unexpected source/output operands")
        if not command_line.same_path(args[args.index("-c") + 1], source, directory):
            raise RuntimeError(f"{source}: unexpected source operand")
        output = compile_commands.object_path(entry)
        image = next((i for i in selected_images if f"slate_{i}.dir" in output.parts), None)
        if image is None or output.resolve() != (directory / f"CMakeFiles/slate_{image}.dir" / source.relative_to(ROOT)).with_suffix(source.suffix + toolchain.object_suffix("arm")).resolve():
            raise RuntimeError(f"{source}: unexpected object output")
        language = "cFlags" if source.suffix == ".c" else "cxxFlags"
        compiler, flags = compile_commands.entry_compiler_and_flags(entry)
        language_name = "c" if source.suffix == ".c" else "cxx"
        expected_optimization = configuration()["imageOptimization"][image][language_name]
        if [flag for flag in flags if flag.startswith("-O")] != [expected_optimization]:
            raise RuntimeError(f"{source}: expected exactly one locked optimization level")
        tool = toolchain.tool("SLATE_ARM_GCC" if source.suffix == ".c" else "SLATE_ARM_GXX")
        expected = toolchain.compiler_profile("arm")[language] + lock["commonCompileFlags"]
        expected += image_compile_flags(image, language_name)
        expected += path_prefix_flags() + ["-DSLATE_EXPECT_ARM_PROFILE=1"]
        if image == "bootloader":
            expected += ["-DSLATE_USB_STORAGE_DEVICE=1"]
        elif timing:
            expected += ["-DSLATE_TIMING=1"]
        expected += ["-I" + (ROOT / p).as_posix() for p in configuration()["includeDirectories"]]
        actual_includes = [flag for flag in flags if flag.startswith("-I")]
        expected_includes = [flag for flag in expected if flag.startswith("-I")]
        if (Path(compiler).resolve() != Path(tool).resolve() or Counter(flags) != Counter(expected)
                or actual_includes != expected_includes):
            raise RuntimeError(f"{source}: production compiler/profile mismatch: {flags}")
        audited_commands.append(dict(image=image, kind="compile",
                                    arguments=_normalize_build_arguments(args)))
    with ThreadPoolExecutor(os.cpu_count()) as auditors:
        for _ in auditors.map(audit_object, map(compile_commands.object_path, entries)):
            pass
    commands = toolchain.run([toolchain.tool("SLATE_NINJA"), "-C", directory, "-t", "commands"], capture=True)
    for image in selected_images:
        name = f"slate_{image}"
        lines = [line for line in commands.splitlines() if f" -o {name}.elf" in line]
        if len(lines) != 1:
            raise RuntimeError(f"{name}: expected one production link command")
        response_file = os.name == "nt" and " @" in lines[0]
        if os.name == "nt":
            line = _expanded_link_edge(directory, name) if response_file else lines[0]
            args, tail = command_line.split_windows_production_edge(line)
            conversions = _audit_conversion_commands(name, tail.strip(), directory=directory)
        else:
            edge = _parse_posix_production_edge(name, lines[0], build_directory=directory)
            args = edge[0]
            conversions = _audit_conversion_commands(name, edge[1:], directory=directory)
        expected_linker = Path(os.path.relpath(ROOT / f"firmware/generated/target/{image}_memory.ld", directory)).as_posix()
        expected = [toolchain.tool("SLATE_ARM_GXX"), *toolchain.arm_arch_flags(),
                    *configuration()["linkFlags"], *configuration()["imageLinkFlags"][image],
                    "-T" + expected_linker,
                    f"-Wl,-Map={name}.map"]
        expected += ["-Wl," + flag for flag in _layout()["required_link_flags"]]
        expected += [f"CMakeFiles/{name}.dir/{source}{toolchain.object_suffix('arm')}"
                     for source in sources(image)]
        output_arguments = ["-o", f"{name}.elf"]
        libraries = ["-l" + library for library in configuration()["imageLibraries"][image]]
        # A CMake response file carries the libraries with the objects, ahead of the output.
        expected += libraries + output_arguments if response_file else output_arguments + libraries
        if os.name == "nt":
            matches = command_line.same_path(args[0], Path(expected[0]), directory) and args[1:] == expected[1:]
        else:
            _audit_posix_link_arguments(name, args, expected)
            matches = True
        if not matches:
            raise RuntimeError(f"{name}: unexpected production link arguments: {args}")
        audited_commands.append(dict(image=image, kind="link-and-convert",
                                    arguments=[_normalize_build_arguments(command)
                                               for command in [args, *conversions]]))
    return audited_commands


def _expanded_link_edge(directory, name):
    """Return the link edge with CMake's object response file expanded in place."""
    output = toolchain.run([toolchain.tool("SLATE_NINJA"), "-C", directory, "-t", "compdb", "-x"], capture=True)
    edges = [entry["command"] for entry in json.loads(output) if f" -o {name}.elf" in entry["command"]]
    if len(edges) != 1:
        raise RuntimeError(f"{name}: expected one expanded production link command")
    return " ".join(edges[0].splitlines())


def _normalize_build_arguments(arguments):
    """Remove checkout and installation paths from already audited commands."""
    roles = {
        "SLATE_ARM_GCC": "@armGcc@",
        "SLATE_ARM_GXX": "@armGxx@",
        "SLATE_ARM_OBJCOPY": "@armObjcopy@",
        "SLATE_ARM_NM": "@armNm@",
    }
    normalized = []
    for argument in arguments:
        value = str(argument)
        for environment_name, role in roles.items():
            executable = os.environ.get(environment_name)
            if executable:
                value = value.replace(executable, role)
                value = value.replace(executable.replace("\\", "/"), role)
        value = value.replace(str(ROOT), "$ROOT").replace(ROOT.as_posix(), "$ROOT")
        normalized.append(value)
    return normalized


def _build_identity(audited_commands, *, image=None):
    lock = toolchain.load_lock()
    roles = ("armGcc", "armGxx", "armAr", "armRanlib", "armObjcopy")
    tools = {role: {"version": lock["tools"][role]["version"]} for role in roles}
    arm_packages = [package["sha256"] for package in environment.platform_packages(lock)
                    if package["destination"] == "arm"]
    if len(arm_packages) != 1:
        raise RuntimeError("toolchain lock must pin exactly one ARM toolchain package")
    selected_commands = audited_commands
    if image is not None:
        if image not in IMAGES:
            raise ValueError(f"unknown production image {image!r}")
        selected_commands = [row for row in audited_commands if row.get("image") == image]
        if not selected_commands:
            raise RuntimeError(f"{image} build has no audited ARM commands")
    descriptor = {
        "arm_profile": toolchain.compiler_profile("arm"),
        "common_compile_flags": lock["commonCompileFlags"],
        "arm_tools": tools,
        "arm_package_sha256": arm_packages[0],
        "audited_commands": selected_commands,
    }
    return hashlib.sha256(canonical_json_bytes(descriptor)).digest()


def _audit_conversion_commands(name, tail, *, directory=BUILD):
    commands = (command_line.split_windows_conversion_edge(tail, working_directory=directory)
                if os.name == "nt" else tail)
    expected_formats = (("binary", "bin"), ("ihex", "hex"))
    if not isinstance(commands, list) or len(commands) != len(expected_formats):
        raise RuntimeError(f"{name}: expected exactly two ordered conversion commands")
    for args, (format_name, suffix) in zip(commands, expected_formats):
        if (len(args) != len(("tool", "-O", "format", "input", "output"))
                or not command_line.same_path(args[0], Path(toolchain.tool("SLATE_ARM_OBJCOPY")), directory)
                or args[1:3] != ["-O", format_name]
                or not command_line.same_path(args[3], directory / f"{name}.elf", directory)
                or not command_line.same_path(args[4], directory / f"{name}.{suffix}", directory)):
            raise RuntimeError(f"{name}: unexpected conversion command for {format_name}")
    return commands


def _parse_posix_production_edge(name, line, *, build_directory=BUILD):
    commands = command_line.split_posix_production_edge(line, working_directory=build_directory)
    link, binary, ihex = commands
    if link.count("-o") != 1 or link[link.index("-o") + 1:link.index("-o") + 2] != [f"{name}.elf"]:
        raise RuntimeError(f"{name}: POSIX link edge has an unexpected ELF output")
    expected_conversions = ((binary, "binary", f"{name}.bin"), (ihex, "ihex", f"{name}.hex"))
    for arguments, format_name, output in expected_conversions:
        if (len(arguments) != 5 or not re.search(r"(?:^|[/\\])arm-none-eabi-objcopy(?:\.exe)?$", arguments[0])
                or arguments[1:3] != ["-O", format_name]
                or not command_line.same_path(arguments[3], build_directory / f"{name}.elf", build_directory)
                or arguments[4] != output):
            raise RuntimeError(f"{name}: POSIX link edge contains an invalid {format_name} conversion")
    return commands


def _audit_posix_link_arguments(name, actual, expected):
    if actual != expected:
        raise RuntimeError(f"{name}: unexpected POSIX link arguments: {actual}")


def _layout():
    return read_json(MEMORY_LAYOUT)


def _inside(start, size, region):
    return region["start_address"] <= start and start + size <= region["end_address_exclusive"]


def _section_records(path):
    lines = toolchain.run([toolchain.tool("SLATE_ARM_OBJDUMP"), "-h", path], capture=True).splitlines()
    records = []
    for index, line in enumerate(lines):
        match = re.match(r"\s*\d+\s+(\S+)\s+([\da-f]+)\s+([\da-f]+)\s+([\da-f]+)\s+([\da-f]+)\s+2\*\*(\d+)", line)
        if match:
            section, size, vma, lma, offset, alignment = match.groups()
            records.append(dict(name=section, size_bytes=int(size, 16), address=int(vma, 16),
                                load_address=int(lma, 16), flags=lines[index + 1], alignment_bytes=1 << int(alignment)))
    if not records:
        raise RuntimeError(f"{path}: no ELF sections")
    return records


def _reject_initialization(path, section):
    if section["size_bytes"] and any(section["name"] == name or section["name"].startswith(name + ".") for name in EMPTY_SECTIONS):
        raise RuntimeError(f"{path}: forbidden initialization/unwind section {section['name']}")


def audit_object(path):
    elf_attributes.verify_elf_attributes(toolchain.tool("SLATE_ARM_READELF"), path, description=str(path))
    sections = _section_records(path)
    for section in sections:
        _reject_initialization(path, section)
    for line in toolchain.run([toolchain.tool("SLATE_ARM_NM"), path], capture=True).splitlines():
        symbol = line.split()[-1]
        if ELF_FORBIDDEN_SYMBOLS.search(symbol):
            raise RuntimeError(f"{path}: forbidden runtime symbol {symbol}")
    return sections


def vector_bindings(definition=None):
    entries = []
    definition = definition if definition is not None else ROOT / "firmware/platform/vectors.def"
    for line in production_policy.without_comments(definition.read_text()).splitlines():
        line = line.strip()
        if not line:
            continue
        match = re.fullmatch(r"SLATE_VECTOR\((\w+)\)|SLATE_RESERVED_VECTOR\(\)", line)
        if not match:
            raise RuntimeError("vectors.def: unsupported vector binding")
        entries.append(match[1])
    return entries


def audit_image(image, directory=BUILD):
    layout = _layout()
    flash = next(r for r in layout["regions"] if r["name"] == image)
    stack = next(s for s in layout["stacks"] if s["image_name"] == image)
    reservation = layout["reservations"][0]
    banks = {b["name"]: b for b in layout["memory_banks"]}
    name = f"slate_{image}"
    elf = directory / (name + ".elf")
    elf_attributes.verify_elf_attributes(toolchain.tool("SLATE_ARM_READELF"), elf, description=name)
    symbols = toolchain.run([toolchain.tool("SLATE_ARM_NM"), "-n", elf], capture=True)
    values = {}
    for line in symbols.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == "U":
            raise RuntimeError(f"{name}: unresolved symbol {parts[1]}")
        if len(parts) == 3:
            value, _, symbol = parts
            if ELF_FORBIDDEN_SYMBOLS.search(symbol):
                raise RuntimeError(f"{name}: forbidden runtime symbol {symbol}")
            values[symbol] = int(value, 16)
    sections = []
    for record in _section_records(elf):
        _reject_initialization(elf, record)
        section, size, vma, lma, flags = (record[key] for key in ("name", "size_bytes", "address", "load_address", "flags"))
        if "ALLOC" not in flags or not size:
            continue
        owner = "flash" if section in {".isr_vector", ".text", ".image_metadata"} else {
            ".data": "sram1", ".bss": "sram1", ".noinit": "sram1",
            ".flash_busy": "sram1",
            ".sram2_data": "sram2", ".sram2_bss": "sram2", ".ccm": "ccm", ".ccm_bss": "ccm"}.get(section)
        if owner is None or not _inside(vma, size, flash if owner == "flash" else banks[owner]):
            raise RuntimeError(f"{name}: section {section} outside its memory owner")
        for excluded in (stack, reservation):
            if vma < excluded["end_address_exclusive"] and vma + size > excluded["start_address"]:
                raise RuntimeError(f"{name}: {section} overlaps stack/reset reservation")
        if "LOAD" in flags and not _inside(lma, size, flash):
            raise RuntimeError(f"{name}: {section} load image outside Flash owner")
        sections.append(dict(name=section, size_bytes=size, address=vma, load_address=lma, owner=owner,
                             load="LOAD" in flags, alignment_bytes=record["alignment_bytes"]))
    section_by_name = {s["name"]: s for s in sections}
    startup_sections = (
        (".data", "data", True), (".sram2_data", "sram2_data", True), (".ccm", "ccm_data", True),
        (".bss", "bss", False), (".sram2_bss", "sram2_bss", False), (".ccm_bss", "ccm_bss", False),
        (".flash_busy", "flash_busy", True),
    )
    for section, prefix, initialized in startup_sections:
        start, end = values[f"__{prefix}_start__"], values[f"__{prefix}_end__"]
        placed = section_by_name.get(section)
        if end < start or (placed and (start != placed["address"] or end - start != placed["size_bytes"])) or (not placed and start != end):
            raise RuntimeError(f"{name}: startup bounds differ from section {section}")
        if initialized and placed and values[f"__{prefix}_load_start__"] != placed["load_address"]:
            raise RuntimeError(f"{name}: startup load differs from section {section}")
    for address_key, selected in (("address", sections), ("load_address", [s for s in sections if s["load"]])):
        ordered = sorted(selected, key=lambda s: s[address_key])
        for left, right in zip(ordered, ordered[1:]):
            if left[address_key] + left["size_bytes"] > right[address_key]:
                raise RuntimeError(f"{name}: overlapping image sections")
    binary = (directory / (name + ".bin")).read_bytes()
    vector = next(s for s in sections if s["name"] == ".isr_vector")
    initial_sp, reset = struct.unpack_from("<II", binary)
    for symbol, expected in {
        "__slate_stack_bottom__": stack["start_address"], "__slate_stack_top__": stack["end_address_exclusive"],
        "__slate_stack_size_bytes__": stack["size_bytes"],
        "__slate_reset_request_start__": reservation["start_address"],
        "__slate_reset_request_end_exclusive__": reservation["end_address_exclusive"],
        "__slate_reset_request_size_bytes__": reservation["size_bytes"],
        "__slate_vector_start__": flash["start_address"],
    }.items():
        if values.get(symbol) != expected:
            raise RuntimeError(f"{name}: generated ownership symbol differs: {symbol}")
    header = toolchain.run([toolchain.tool("SLATE_ARM_READELF"), "-h", elf], capture=True)
    entry = re.search(r"Entry point address:\s+(0x[\da-f]+)", header)
    for field, pattern in {
        "class": r"Class:\s+ELF32\b", "endianness": r"Data:\s+2's complement, little endian",
        "machine": r"Machine:\s+ARM\b", "type": r"Type:\s+EXEC\b",
        "float ABI": r"Flags:.*Version5 EABI, hard-float ABI",
    }.items():
        if not re.search(pattern, header):
            raise RuntimeError(f"{name}: wrong ELF header {field}")
    if (vector["address"] != flash["start_address"] or vector["address"] % vector["alignment_bytes"]
            or initial_sp != stack["end_address_exclusive"] or initial_sp % stack["alignment_bytes"]
            or reset != (values["Reset_Handler"] | THUMB_ENTRY_BIT)
            or not thumb_entry_in_range(reset, flash["start_address"], flash["end_address_exclusive"])
            or not entry or int(entry[1], 16) != reset):
        raise RuntimeError(f"{name}: invalid vector/start/stack ownership")
    text = next(s for s in sections if s["name"] == ".text")
    for flag in configuration()["imageLinkFlags"][image]:
        symbol = flag.removeprefix("-Wl,--undefined=")
        if symbol not in values or not _inside(values[symbol], 1, flash):
            raise RuntimeError(f"{name}: missing generated metadata root {symbol}")
    bindings = ["Reset_Handler", *vector_bindings()]
    expected_vector_size = struct.calcsize("I") + len(bindings) * struct.calcsize("I")
    if vector["size_bytes"] != expected_vector_size:
        raise RuntimeError(f"{name}: wrong vector table size")
    words = struct.unpack("<" + "I" * (vector["size_bytes"] // struct.calcsize("I")), binary[:vector["size_bytes"]])
    for binding, handler in zip(bindings, words[1:]):
        if handler != ((values[binding] | THUMB_ENTRY_BIT) if binding else 0):
            raise RuntimeError(f"{name}: incorrect vector binding {binding or 'reserved'}")
    for handler in words[1:]:
        if handler and not thumb_entry_in_range(handler, text["address"], text["address"] + text["size_bytes"]):
            raise RuntimeError(f"{name}: vector handler outside executable text")
    flash_end = max(s["load_address"] + s["size_bytes"] for s in sections if s["load"])
    if len(binary) != flash_end - flash["start_address"]:
        raise RuntimeError(f"{name}: binary length differs from loaded image")
    for format_name, suffix in (("binary", "bin"), ("ihex", "hex")):
        expected = directory / f"{name}.checked.{suffix}"
        toolchain.run([toolchain.tool("SLATE_ARM_OBJCOPY"), "-O", format_name, elf, expected])
        if expected.read_bytes() != (directory / f"{name}.{suffix}").read_bytes():
            raise RuntimeError(f"{name}: {suffix} differs from ELF")
    map_text = (directory / (name + ".map")).read_text(encoding="utf-8")
    runtime_members = runtime_policy.audit(image, map_text, directory, audit_object)
    artifacts = {}
    for suffix in ("elf", "bin", "hex", "map"):
        data = (directory / f"{name}.{suffix}").read_bytes()
        if not data:
            raise RuntimeError(f"{name}: empty {suffix} artifact")
        artifacts[suffix] = hashlib.sha256(data).hexdigest()
    usage = {bank: sum(s["size_bytes"] for s in sections if s["owner"] == bank) for bank in banks}
    slack = {bank: banks[bank]["size_bytes"] - usage[bank] -
             (stack["size_bytes"] if bank == stack["bank_name"] else 0) -
             (reservation["size_bytes"] if bank == reservation["bank_name"] else 0) for bank in banks}
    report = dict(image=image, vector_address=vector["address"], reset_address=reset,
                  flash_used_bytes=len(binary), flash_slack_bytes=flash["size_bytes"] - len(binary),
                  ram_used_bytes=usage, ram_slack_bytes=slack, stack=stack, sections=sections, runtime_members=runtime_members, sha256=artifacts)
    print(f"PASS {image}: vector={vector['address']:#010x}, reset={reset:#010x}, "
          f"Flash {len(binary)}/{flash['size_bytes']} bytes, slack {report['flash_slack_bytes']}; "
          f"RAM sections {usage}, slack {slack}; stack reservation {stack['size_bytes']} bytes")
    return report


def check_build_inputs() -> None:
    """Validate generated inputs and local source policy once per task invocation."""
    from slate_tools.generation import memory_layout, parameters, maintenance, diagnostics, wavetable_format
    from slate_tools.generation import dsp, shared_contracts
    from slate_tools.common import documentation_policy
    configuration()
    memory_layout.generate(check=True)
    dsp.generate(check=True)
    parameters.generate(check=True)
    shared_contracts.generate(check=True)
    maintenance.generate(check=True)
    diagnostics.generate(check=True)
    wavetable_format.generate(check=True)
    licensing.check()
    documentation_policy.check()
    production_policy.check()


def prepare_build(*, timing=False, owners=None) -> _BuildPreparation:
    selected = _images_for(timing=timing, owners=owners)
    check_build_inputs()
    identities = tuple(image_source_identity(
        image, timing=timing) for image in selected)
    return _BuildPreparation(selected, timing, identities, _PREPARATION_MARKER)


def validate_preparation(preparation: _BuildPreparation, *, timing=False, owners=None) -> tuple[bytes, ...]:
    selected = _images_for(timing=timing, owners=owners)
    if (not isinstance(preparation, _BuildPreparation) or
            preparation.marker is not _PREPARATION_MARKER):
        raise TypeError("production build requires current validated inputs")
    if preparation.timing != timing or preparation.owners != selected:
        raise TypeError("production build preparation does not match selected image owners/profile")
    current = tuple(image_source_identity(
        image, timing=timing) for image in selected)
    if preparation.source_identities != current:
        raise RuntimeError("production image inputs changed after validation")
    return current


def build(*, timing=False, owners=None, preparation=None):
    selected = _images_for(timing=timing, owners=owners)
    validate_before = preparation is not None
    if preparation is None:
        preparation = prepare_build(timing=timing, owners=selected)
    return _build_prepared(timing=timing, owners=selected, preparation=preparation,
                           validate_before=validate_before)


def _build_prepared(*, timing=False, owners=None, preparation: _BuildPreparation,
                    validate_before=True):
    selected_images = _images_for(timing=timing, owners=owners)
    preset = "firmware-timing" if timing else "firmware"
    directory = ROOT / "build" / preset
    if validate_before:
        validate_preparation(preparation, timing=timing, owners=selected_images)
    _configure(preset)
    command = [toolchain.tool("SLATE_CMAKE"), "--build", "--preset", preset, "--verbose"]
    if set(selected_images) != set(_images_for(timing=timing)):
        command.extend(("--target", *(f"slate_{image}" for image in selected_images)))
    log = toolchain.run(command, capture=True)
    (directory / "build.log").write_text(log, encoding="utf-8")
    if re.search(r"\bwarning:", log, re.I):
        raise RuntimeError(f"production build emitted a warning; see build/{preset}/build.log")
    audited_commands = _audit_commands(directory, timing=timing,
                                       owners=selected_images)
    reports = [audit_image(image, directory) for image in selected_images]
    audit_timing(directory, timing=timing, owners=selected_images)
    source_identities = validate_preparation(preparation, timing=timing,
                                             owners=selected_images)
    for report, source_identity in zip(reports, source_identities, strict=True):
        image = report["image"]
        report["source_identity_sha256"] = source_identity.hex()
        report["build_identity_sha256"] = _build_identity(
            audited_commands, image=image).hex()
        report["profile"] = "timing" if timing else "normal"
        report["version"] = image_artifacts.version(report["image"])
    application = next((report for report in reports if report["image"] == "application"), None)
    if application is not None:
        application["developer_image"] = package_application(
            application, directory,
            bytes.fromhex(application["source_identity_sha256"]),
            bytes.fromhex(application["build_identity_sha256"]))
    image_artifacts.publish(directory, reports, timing=timing)


def audit_timing(directory, *, timing, owners=None):
    meter = {"slate_platform_cycles_init", "slate_platform_cycles_now"}
    profiling = {"slate_timing_record", "slate_cycle_diagnostics"}
    for image in _images_for(timing=timing, owners=owners):
        output = toolchain.run([toolchain.tool("SLATE_ARM_NM"), "--defined-only",
                         directory / f"slate_{image}.elf"], capture=True)
        symbols = {line.split()[-1] for line in output.splitlines() if line.split()}
        found = symbols & (meter | profiling)
        expected = meter if image == "application" else set()
        if timing and image == "application":
            expected |= profiling
        if found != expected:
            raise RuntimeError(f"{image}: cycle instrumentation differs from selected profile: {sorted(found)}")
        diagnostics = ("capture_diagnostics", "accept_diagnostic_request", "service_diagnostic_reply")
        for name in diagnostics:
            present = any(name in symbol for symbol in symbols)
            if present != (timing and image == "application"):
                raise RuntimeError(f"{image}: diagnostic command {name} differs from selected profile")
        profile_markers = ('timing_profile_', 'timing_block_', 'timing_phase_record',
                           'timing_foreground_record', 'timing_timbre_context', 'ProfileProbe',
                           'ForegroundProbe', 'timing_usb_service_arrival', 'timing_host_service_arrival')
        if not (timing and image == "application") and any(
                marker in symbol for symbol in symbols for marker in profile_markers):
            raise RuntimeError(f"{image}: profile code or state escaped the timing build")
    print("PASS cycle meter in applications, detailed profiling in instrumented profiles only")


def _production_preset_identity(preset):
    path = ROOT / "CMakePresets.json"
    presets = read_json(path)
    if not isinstance(presets, dict) or type(presets.get("version")) is not int:
        raise RuntimeError("CMakePresets.json has no supported production preset set")
    configure_rows = presets.get("configurePresets")
    build_rows = presets.get("buildPresets")
    if not isinstance(configure_rows, list) or not isinstance(build_rows, list):
        raise RuntimeError("CMakePresets.json must define configure and build presets")
    configure_by_name = {row.get("name"): row for row in configure_rows if isinstance(row, dict)}
    build_by_name = {row.get("name"): row for row in build_rows if isinstance(row, dict)}
    configure_names = set()

    def include_configure(name):
        if name in configure_names:
            return
        row = configure_by_name.get(name)
        if not isinstance(row, dict):
            raise RuntimeError(f"CMake firmware preset references missing configure preset {name!r}")
        configure_names.add(name)
        parents = row.get("inherits", [])
        if isinstance(parents, str):
            parents = [parents]
        if not isinstance(parents, list) or any(not isinstance(parent, str) for parent in parents):
            raise RuntimeError(f"CMake configure preset {name!r} has invalid inheritance")
        for parent in parents:
            include_configure(parent)

    if preset not in ("firmware", "firmware-timing"):
        raise ValueError(f"unknown production preset scope {preset!r}")
    selected_presets = (preset,)
    for name in selected_presets:
        include_configure(name)
    selected_builds = []
    for name in selected_presets:
        row = build_by_name.get(name)
        if not isinstance(row, dict):
            raise RuntimeError(f"CMakePresets.json is missing build preset {name!r}")
        selected_builds.append(row)
    return {
        "version": presets["version"],
        "cmakeMinimumRequired": presets.get("cmakeMinimumRequired"),
        "configurePresets": [configure_by_name[name] for name in sorted(configure_names)],
        "buildPresets": selected_builds,
    }


def _image_source_paths(image, config):
    queue = [ROOT / relative for relative in sources(image)]
    include_directories = [ROOT / relative for relative in config["includeDirectories"]]
    found = set()
    while queue:
        path = queue.pop()
        if path in found:
            continue
        if not path.is_file():
            raise RuntimeError(f"firmware identity input is missing: {path.relative_to(ROOT)}")
        found.add(path)
        for line in path.read_text(encoding="utf-8").splitlines():
            match = SOURCE_INCLUDE.match(line)
            if match is None:
                continue
            include = match.group(2)
            candidates = ([path.parent / include] if match.group(1) == '"'
                          else [])
            candidates.extend(directory / include for directory in include_directories)
            dependency = next((candidate for candidate in candidates if candidate.is_file()), None)
            if dependency is None:
                continue
            if (dependency.resolve().is_relative_to(ROOT.resolve())
                    and dependency.suffix in FIRMWARE_SOURCE_SUFFIXES):
                queue.append(dependency)
    return found


def image_source_identity(image, *, timing=False):
    """Hash only source and build inputs consumed by one production image."""
    if image not in IMAGES or (timing and image != "application"):
        raise ValueError(f"unsupported production image/profile: {image!r}, timing={timing}")
    lock = toolchain.load_lock()
    config = lock["production"]
    source_paths = _image_source_paths(image, config)
    source_paths.update((ROOT / "firmware/generated/target/memory_layout.json",
                         ROOT / f"firmware/generated/target/{image}_memory.ld",
                         ROOT / "CMakeLists.txt"))
    source_paths.update(ROOT / relative for relative in PRODUCTION_CMAKE_INPUTS)
    source_paths.update(ROOT / relative for relative in IMAGE_CMAKE_INPUTS[image])
    missing = [path.relative_to(ROOT).as_posix() for path in source_paths if not path.is_file()]
    if missing:
        raise RuntimeError(f"firmware identity input is missing: {', '.join(sorted(missing))}")

    image_config = {
        "sharedSources": config["sharedSources"],
        "imageSources": config["imageSources"][image],
        "includeDirectories": config["includeDirectories"],
        "pathPrefixOptions": config["pathPrefixOptions"],
        "compileFlags": config["compileFlags"],
        "commonCompileFlags": lock["commonCompileFlags"],
        "optimization": config["imageOptimization"][image],
        "linkFlags": config["linkFlags"],
        "imageLinkFlags": config["imageLinkFlags"][image],
        "imageLibraries": config["imageLibraries"][image],
        "runtimeArchiveMembers": {
            f"lib{library}.a": config["runtimeArchiveMembers"].get(f"lib{library}.a", [])
            for library in config["imageLibraries"][image]
        },
    }
    preset_name = "firmware-timing" if timing else "firmware"
    digest = hashlib.sha256()
    for path in sorted(source_paths, key=lambda value: value.relative_to(ROOT).as_posix()):
        name = path.relative_to(ROOT).as_posix().encode("utf-8")
        content = path.read_bytes().replace(b"\r\n", b"\n")
        for value in (name, content):
            digest.update(struct.pack("<Q", len(value)))
            digest.update(value)
    for name, value in (("image-build-configuration", image_config),
                        ("CMakePresets.production", _production_preset_identity(preset_name))):
        encoded_name = name.encode("utf-8")
        encoded_value = canonical_json_bytes(value)
        digest.update(struct.pack("<Q", len(encoded_name)))
        digest.update(encoded_name)
        digest.update(struct.pack("<Q", len(encoded_value)))
        digest.update(encoded_value)
    return digest.digest()


def package_application(report, directory, source_identity_bytes, build_identity):
    layout = _layout()
    raw = (directory / "slate_application.bin").read_bytes()
    text = next(section for section in report["sections"] if section["name"] == ".text")
    metadata = next(section for section in report["sections"] if section["name"] == ".image_metadata")
    if (metadata["address"] != report["vector_address"] + application_format.MANIFEST_OFFSET_BYTES
            or metadata["size_bytes"] != application_format.MANIFEST_SIZE_BYTES):
        raise RuntimeError("application manifest reservation differs from supported format")
    arguments = (raw, layout, source_identity_bytes, build_identity,
                 text["address"] - report["vector_address"], text["size_bytes"])
    image = application_image.package(*arguments)
    path = directory / "slate_application.developer.bin"
    path.write_bytes(image)
    verified = application_image.verify(path.read_bytes(), layout)
    verified["path"] = path.relative_to(ROOT).as_posix()
    verified["flash_slack_bytes"] = next(region for region in layout["regions"] if region["name"] == "application")["size_bytes"] - len(image)
    print(f"PASS application developer image: {len(image)} bytes; SHA-256 {verified['sha256']}")
    return verified
