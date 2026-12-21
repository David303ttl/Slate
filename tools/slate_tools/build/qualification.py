# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Configure, build, and inspect native host and Cortex-M4F compiler probes."""

from __future__ import annotations

from copy import deepcopy
from collections import Counter
import os
from pathlib import Path
import re
import subprocess
import sys


from slate_tools.common.paths import ROOT
from slate_tools import environment
from slate_tools.common.files import read_json
from slate_tools.build import toolchain, compile_commands, command_line, elf_attributes
BUILD_ROOT = ROOT / "build" / "qualification"


def _target_dir(profile: str) -> Path:
    return BUILD_ROOT / profile


def _configure(profile: str, *, clean: bool = False) -> Path:
    build_dir = _target_dir(profile)
    cmake = toolchain.tool("SLATE_CMAKE")
    preset = "host" if profile == "host" else "arm-probe"
    command = [cmake, "--preset", preset]
    if clean:
        command.append("--fresh")
    if profile not in ("host", "arm"):
        raise ValueError(f"unknown qualification profile: {profile}")
    toolchain.run(command)
    return build_dir


def _build(profile: str) -> str:
    build_dir = _target_dir(profile)
    if not (build_dir / "build.ninja").is_file():
        raise RuntimeError(f"{profile} profile is not configured; run doctor or verify first")
    preset = "host" if profile == "host" else "arm-probe"
    output = toolchain.run([toolchain.tool("SLATE_CMAKE"), "--build", "--preset", preset, "--clean-first", "--verbose"], capture=True)
    log_path = build_dir / "probe-build.txt"
    log_path.write_text(output, encoding="utf-8")
    return output


def _audit_compile_entry(profile: str, entry: dict) -> None:
    source = _source_suffix(entry)
    languages = {"probe_main.c": ("cFlags", "SLATE_ARM_GCC", "SLATE_HOST_CC"),
                 "probe_cpp.cpp": ("cxxFlags", "SLATE_ARM_GXX", "SLATE_HOST_CXX")}
    if source not in languages:
        raise RuntimeError(f"unexpected source in compiler qualification: {source}")
    language, arm_tool, host_tool = languages[source]
    command = compile_commands.compile_arguments(entry)
    directory = Path(entry["directory"])
    if not command or not command_line.same_path(command[0], Path(toolchain.tool(arm_tool if profile == "arm" else host_tool)), directory):
        raise RuntimeError(f"{source}: compiler is outside the pinned installation")
    expected_flags = list(toolchain.compiler_profile(profile)[language]) + toolchain.load_lock()["commonCompileFlags"]
    if profile == "arm":
        expected_flags.append("-DSLATE_EXPECT_ARM_PROFILE=1")
    flags = []
    output_count = source_count = include_count = 0
    index = 1
    while index < len(command):
        argument = command[index]
        if argument == "-o":
            index += 1
            expected_output = _target_dir(profile) / "CMakeFiles/slate_toolchain_probe.dir/tests/toolchain" / (source + toolchain.object_suffix(profile))
            if index >= len(command) or not command_line.same_path(command[index], expected_output, directory):
                raise RuntimeError(f"{source}: unexpected object output")
            output_count += 1
        elif argument == "-c":
            index += 1
            if index >= len(command) or not command_line.same_path(command[index], ROOT / "tests/toolchain" / source, directory):
                raise RuntimeError(f"{source}: unexpected source operand")
            source_count += 1
        elif argument.startswith("-I"):
            if not command_line.same_path(argument[len("-I"):], ROOT / "tests/toolchain", directory):
                raise RuntimeError(f"{source}: unapproved include directory")
            include_count += 1
        else:
            flags.append(argument)
        index += 1
    if (output_count, source_count, include_count) != (1, 1, 1) or Counter(flags) != Counter(expected_flags):
        raise RuntimeError(f"{profile} {source}: compiler arguments differ from the complete accepted profile: {flags!r}")


def _audit_compile_commands(profile: str) -> None:
    compile_db_path = _target_dir(profile) / "compile_commands.json"
    if not compile_db_path.is_file():
        raise RuntimeError(f"{compile_db_path.relative_to(ROOT)} is missing; configure with doctor first")
    compile_db = read_json(compile_db_path)
    entries = {_source_suffix(entry): entry for entry in compile_db}
    if "probe_main.c" not in entries or "probe_cpp.cpp" not in entries:
        raise RuntimeError(f"{compile_db_path.relative_to(ROOT)} does not contain both language probes")
    for entry in entries.values():
        _audit_compile_entry(profile, entry)


def _source_suffix(entry: dict) -> str:
    return Path(entry["file"]).name


def _probe_executable(profile: str) -> Path:
    suffix = ".elf" if profile == "arm" else toolchain.host_executable_suffix()
    return _target_dir(profile) / f"slate_toolchain_probe{suffix}"


def _verify_macros(profile: str) -> None:
    compile_db_path = _target_dir(profile) / "compile_commands.json"
    if not compile_db_path.is_file():
        raise RuntimeError(f"{compile_db_path.relative_to(ROOT)} is missing; configure with doctor first")
    compile_db = read_json(compile_db_path)
    entries = {_source_suffix(entry): entry for entry in compile_db}
    if profile == "arm":
        expected = {"__ARM_ARCH_7EM__": "1", "__ARM_FP": "4", "__ARM_PCS_VFP": "1"}
    else:
        expected = {}

    for source, language in (("probe_main.c", "c"), ("probe_cpp.cpp", "c++")):
        entry = entries.get(source)
        if entry is None:
            raise RuntimeError(f"{compile_db_path.relative_to(ROOT)} is missing {source}")
        compiler, flags = compile_commands.entry_compiler_and_flags(entry)
        actual_triple = toolchain.run([compiler, "-dumpmachine"], capture=True).strip()
        if not toolchain.target_matches(profile, actual_triple):
            profile_spec = toolchain.compiler_profile(profile)
            expected_triple = profile_spec.get("targetTriple") or profile_spec.get("targetTriplePattern")
            raise RuntimeError(f"{compiler} target triple is {actual_triple!r}, expected {expected_triple!r}")
        output = toolchain.run([compiler, *flags, "-dM", "-E", "-x", language, os.devnull], capture=True)
        macros = dict(re.findall(r"^#define\s+(\w+)\s+(.+)$", output, re.MULTILINE))
        if profile == "arm":
            for macro, value in expected.items():
                if macros.get(macro) != value:
                    raise RuntimeError(f"{compiler} {language} predefined macro {macro}={macros.get(macro)!r}; expected {value}")
        if language == "c" and macros.get("__STDC_VERSION__") != "201112L":
            raise RuntimeError(f"{compiler} did not select the required C11 profile")
        if language == "c++":
            if macros.get("__cplusplus") != "201703L":
                raise RuntimeError(f"{compiler} did not select the required C++17 profile")
            if "__EXCEPTIONS" in macros or "__GXX_RTTI" in macros:
                raise RuntimeError(f"{compiler} exposes C++ exceptions or RTTI despite the locked profile")


GCC_RUNTIME_LINK_ARGUMENT = "-lgcc_s_asneeded"


def _audit_link_arguments(profile: str, arguments: list[str]) -> None:
    directory = _target_dir(profile)
    compiler = toolchain.tool("SLATE_ARM_GXX" if profile == "arm" else "SLATE_HOST_CXX")
    if not arguments or not command_line.same_path(arguments[0], Path(compiler), directory):
        raise RuntimeError(f"{profile}: link compiler differs from pinned C++ driver")
    expected = list(toolchain.compiler_profile(profile).get("linkFlags", []))
    if profile == "arm":
        expected += toolchain.arm_arch_flags() + toolchain.compiler_profile("arm")["probeLinkFlags"]
        expected += ["-Wl,-Map=slate_toolchain_probe.map"]
    actual_flags = []
    object_names = {"probe_main.c", "probe_cpp.cpp"}
    found_objects = []
    outputs = 0
    index = 1
    while index < len(arguments):
        argument = arguments[index]
        if argument == "-o":
            index += 1
            if index >= len(arguments) or not command_line.same_path(arguments[index], _probe_executable(profile), directory):
                raise RuntimeError(f"{profile}: unexpected link output")
            outputs += 1
        elif any(command_line.same_path(argument, directory / "CMakeFiles/slate_toolchain_probe.dir/tests/toolchain" / (name + toolchain.object_suffix(profile)), directory)
                 for name in object_names):
            found_objects.append(Path(argument).name)
        elif profile != "host" or argument != GCC_RUNTIME_LINK_ARGUMENT:
            actual_flags.append(argument)
        index += 1
    if outputs != 1 or len(found_objects) != len(object_names) or len(set(found_objects)) != len(object_names) or Counter(actual_flags) != Counter(expected):
        raise RuntimeError(f"{profile}: linker arguments differ from the complete accepted profile: {actual_flags!r}")


def _link_arguments(profile: str) -> list[str]:
    command_output = toolchain.run([toolchain.tool("SLATE_NINJA"), "-C", str(_target_dir(profile)), "-t", "commands"], capture=True)
    filename = _probe_executable(profile).name
    link_commands = []
    for line in command_output.splitlines():
        if filename not in line or " -o " not in line:
            continue
        arguments = command_line.split_ninja_command(line)
        if "-o" in arguments[:-1] and Path(arguments[arguments.index("-o") + 1]).name == filename:
            link_commands.append(arguments)
    if len(link_commands) != 1:
        raise RuntimeError(f"{profile}: cannot identify the single probe link command")
    return link_commands[0]


def _audit_link(profile: str) -> None:
    _audit_link_arguments(profile, _link_arguments(profile))


def _audit_arm_elf() -> None:
    elf = _probe_executable("arm")
    map_path = _target_dir("arm") / "slate_toolchain_probe.map"
    if not elf.is_file() or not map_path.is_file():
        raise RuntimeError("ARM probe ELF or linker map is missing")
    readelf = toolchain.tool("SLATE_ARM_READELF")
    elf_attributes.verify_elf_attributes(readelf, elf, description="ARM linked probe ELF")
    header = toolchain.run([readelf, "-h", str(elf)], capture=True)
    if not re.search(r"Machine:\s+ARM\b", header):
        raise RuntimeError("linked probe is not an ARM ELF")

    compile_db = read_json(_target_dir("arm") / "compile_commands.json")
    for entry in compile_db:
        if _source_suffix(entry) not in ("probe_main.c", "probe_cpp.cpp"):
            continue
        object_file = compile_commands.object_path(entry)
        if not object_file.is_file():
            raise RuntimeError(f"ARM probe object is missing: {object_file}")
        elf_attributes.verify_elf_attributes(readelf, object_file, description=f"ARM object for {_source_suffix(entry)}")

    nm = toolchain.tool("SLATE_ARM_NM")
    undefined = toolchain.run([nm, "--undefined-only", str(elf)], capture=True).strip()
    if undefined:
        raise RuntimeError(f"ARM probe ELF has unresolved runtime dependencies:\n{undefined}")

    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    load_lines = re.findall(r"(?m)^LOAD\s+(.+)$", map_text)
    libraries = [value.strip() for value in load_lines
                 if re.search(r"lib(?:gcc|c|stdc\+\+|supc\+\+)\.a", value)]
    if not libraries:
        raise RuntimeError("ARM linker map does not identify the selected C/C++ runtime archive paths")
    if not any("libgcc.a" in name for name in libraries):
        raise RuntimeError("ARM linker map does not identify libgcc runtime selection")
    selected_libgcc = toolchain.run([toolchain.tool("SLATE_ARM_GCC"), *toolchain.arm_arch_flags(), "-print-file-name=libgcc.a"], capture=True).strip()
    if not selected_libgcc or selected_libgcc == "libgcc.a":
        raise RuntimeError("ARM compiler could not resolve the selected libgcc archive")
    map_archive_paths = [Path(value) for value in libraries]
    selected_path = Path(selected_libgcc)
    try:
        loaded_selected = any(selected_path.samefile(candidate) for candidate in map_archive_paths)
    except OSError:
        loaded_selected = False
    normalized_selection = selected_libgcc.replace("\\", "/").casefold()
    normalized_loads = [value.replace("\\", "/").casefold() for value in libraries]
    if not loaded_selected and not any(normalized_selection in value for value in normalized_loads):
        raise RuntimeError(f"linker map does not load the compiler-selected runtime {selected_libgcc!r}")
    if "thumb/v7e-m+fp/hard" not in normalized_selection:
        raise RuntimeError(f"selected libgcc is outside the hard-float F405 multilib: {selected_libgcc}")
    linked_symbols = toolchain.run([nm, "--defined-only", str(elf)], capture=True)
    if "__aeabi_uldivmod" not in linked_symbols:
        raise RuntimeError("the ARM probe failed to link its 64-bit division runtime helper from the selected libgcc")
    print("ARM probe only: linked runtime archive inputs:")
    for name in libraries:
        print(f"  {name}")
    print("ARM probe only: ELF attributes are v7E-M, VFPv4-D16, hard-float VFP argument ABI")


def _run_host_probe() -> None:
    executable = _probe_executable("host")
    if not executable.is_file():
        raise RuntimeError("host probe executable is missing")
    arguments = toolchain.local_arguments([executable])
    if arguments[0] != str(executable):
        raise RuntimeError("host probe executable path must remain absolute independently of the caller directory")
    toolchain.run([executable])


def _test_compile_command_parser() -> None:
    if os.name == "nt":
        command = (
            '"C:\\Program Files\\Slate Tools\\arm-none-eabi-gcc.exe" '
            '-DSLATE_EXPECT_ARM_PROFILE=1 '
            '"-IC:/Users/Example/Slate/build/clean source verification/tests/toolchain" '
            '-std=c11 -o "C:/Users/Example/Slate/build/clean source verification/probe_main.c.obj" '
            '-c "C:/Users/Example/Slate/build/clean source verification/tests/toolchain/probe_main.c"'
        )
        expected = [
            r"C:\Program Files\Slate Tools\arm-none-eabi-gcc.exe",
            "-DSLATE_EXPECT_ARM_PROFILE=1",
            "-IC:/Users/Example/Slate/build/clean source verification/tests/toolchain",
            "-std=c11",
            "-o",
            "C:/Users/Example/Slate/build/clean source verification/probe_main.c.obj",
            "-c",
            "C:/Users/Example/Slate/build/clean source verification/tests/toolchain/probe_main.c",
        ]
        actual = compile_commands.compile_arguments({"command": command})
        if actual != expected:
            raise RuntimeError(f"Windows command parser changed quoted paths: expected {expected!r}, received {actual!r}")
        print("PASS Windows compile-command parser preserves quoted executable, include and source paths")
    else:
        command = ('"/opt/Slate Tools/bin/arm-none-eabi-gcc" '
                   '-DSLATE_EXPECT_ARM_PROFILE=1 '
                   '"-I/opt/Slate Source/tests/toolchain" -std=c11 '
                   '-o "/opt/Slate Build/probe_main.c.o" -c "/opt/Slate Source/tests/toolchain/probe_main.c"')
        expected = ["/opt/Slate Tools/bin/arm-none-eabi-gcc", "-DSLATE_EXPECT_ARM_PROFILE=1",
                    "-I/opt/Slate Source/tests/toolchain", "-std=c11", "-o",
                    "/opt/Slate Build/probe_main.c.o", "-c", "/opt/Slate Source/tests/toolchain/probe_main.c"]
        actual = compile_commands.compile_arguments({"command": command})
        if actual != expected:
            raise RuntimeError(f"POSIX command parser changed quoted paths: expected {expected!r}, received {actual!r}")
        print("PASS POSIX command parser preserves quoted executable, include and source paths")


def _expect_rejected(command: list[str], description: str) -> None:
    result = subprocess.run(command, cwd=ROOT, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, check=False)
    if result.returncode == 0:
        raise RuntimeError(f"negative mutation unexpectedly compiled: {description}")
    print(f"PASS rejected mutation: {description}")


def _expect_audit_rejected(profile: str, entry: dict, description: str) -> None:
    try:
        _audit_compile_entry(profile, entry)
    except RuntimeError:
        print(f"PASS rejected compile-command mutation: {description}")
        return
    raise RuntimeError(f"compile-command audit accepted mutation: {description}")


def _replace_flag(entry: dict, old: str, new: str) -> dict:
    mutated = deepcopy(entry)
    if "arguments" in mutated:
        arguments = mutated["arguments"]
        try:
            arguments[arguments.index(old)] = new
        except ValueError:
            arguments.append(new)
    else:
        mutated["command"] = mutated["command"].replace(old, new)
    return mutated


def _negative_mutation_tests() -> None:
    arm_cc = toolchain.tool("SLATE_ARM_GCC")
    arm_cxx = toolchain.tool("SLATE_ARM_GXX")
    source = ROOT / "tests" / "toolchain"
    c_flags = toolchain.arm_flags("cFlags")
    cxx_flags = toolchain.arm_flags("cxxFlags")
    _expect_rejected([arm_cc, *["-std=gnu11" if value == "-std=c11" else value for value in c_flags],
                      "-ffreestanding", "-DSLATE_EXPECT_ARM_PROFILE=1", "-I", str(source),
                      "-fsyntax-only", str(source / "probe_main.c")],
                     "GNU C dialect in place of the C11 language mode")
    positive_cxx_flags = ["-fexceptions" if value == "-fno-exceptions" else
                          "-frtti" if value == "-fno-rtti" else value for value in cxx_flags]
    _expect_rejected([arm_cxx, *positive_cxx_flags, "-DSLATE_EXPECT_ARM_PROFILE=1", "-I", str(source), "-fsyntax-only",
                      str(source / "probe_cpp.cpp")],
                     "C++ exceptions and RTTI enabled")
    soft_c_flags = ["-mfloat-abi=soft" if value == "-mfloat-abi=hard" else value for value in c_flags]
    _expect_rejected([arm_cc, *soft_c_flags, "-DSLATE_EXPECT_ARM_PROFILE=1", "-I", str(source),
                      "-fsyntax-only", str(source / "probe_main.c")],
                     "soft-float ABI in place of the hard-float F405 ABI")

    compile_db = read_json(_target_dir("arm") / "compile_commands.json")
    entries = {_source_suffix(entry): entry for entry in compile_db}
    _expect_audit_rejected("arm", _replace_flag(entries["probe_main.c"], "-std=c11", "-std=gnu11"),
                           "C dialect changed to gnu11")
    _expect_audit_rejected("arm", _replace_flag(entries["probe_main.c"], "-mfloat-abi=hard", "-mfloat-abi=soft"),
                           "float ABI changed to soft")
    _expect_audit_rejected("arm", _replace_flag(entries["probe_cpp.cpp"], "-fno-rtti", "-frtti"),
                           "RTTI enabled")
    _expect_audit_rejected("arm", _replace_flag(entries["probe_cpp.cpp"], "-fno-exceptions", "-fexceptions"),
                           "exceptions enabled")


def _test_complete_command_policy() -> None:
    for profile in ("host", "arm"):
        entries = read_json(_target_dir(profile) / "compile_commands.json")
        for entry in entries:
            mutated = dict(entry, arguments=compile_commands.compile_arguments(entry) + ["-fshort-enums"])
            _expect_audit_rejected(profile, mutated, "unapproved enum ABI option")
        arguments = _link_arguments(profile)
        try:
            _audit_link_arguments(profile, arguments + ["-Wl,--defsym,unapproved=1"])
        except RuntimeError:
            print(f"PASS {profile}: unapproved linker arguments rejected")
        else:
            raise RuntimeError("unapproved linker arguments accepted")


def _test_cmake_cache_policy() -> None:
    command = [toolchain.tool("SLATE_CMAKE"), "--fresh", "-S", str(ROOT),
               "-B", str(BUILD_ROOT / "rejected-options"), "-G", "Ninja",
               f"-DCMAKE_MAKE_PROGRAM={toolchain.tool('SLATE_NINJA')}", "-DSLATE_BUILD_PROFILE=host",
               f"-DCMAKE_C_COMPILER={toolchain.tool('SLATE_HOST_CC')}",
               f"-DCMAKE_CXX_COMPILER={toolchain.tool('SLATE_HOST_CXX')}",
               "-DCMAKE_C_FLAGS=-fshort-enums"]
    result = subprocess.run(command, cwd=ROOT, text=True, capture_output=True)
    if result.returncode == 0 or "Unapproved CMake option CMAKE_C_FLAGS" not in result.stdout + result.stderr:
        raise RuntimeError(f"CMake cache-option rejection failed: {result.stdout}{result.stderr}")
    print("PASS direct CMake configuration rejects unapproved cached ABI flags")

    hook_names = toolchain.load_lock()["rejectedCMakeProjectHooks"]
    for hook in hook_names:
        test_directory = BUILD_ROOT / "rejected-project-hooks" / hook
        test_directory.mkdir(parents=True, exist_ok=True)
        marker = test_directory / "hook-executed.txt"
        hook_file = test_directory / "hook.cmake"
        marker.unlink(missing_ok=True)
        hook_file.write_text(f'file(WRITE "{marker.as_posix()}" "executed")\n', encoding="utf-8")
        command = [toolchain.tool("SLATE_CMAKE"), "--fresh", "-S", str(ROOT), "-B", str(test_directory),
                   "-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={toolchain.tool('SLATE_NINJA')}",
                   "-DSLATE_BUILD_PROFILE=host", f"-DCMAKE_C_COMPILER={toolchain.tool('SLATE_HOST_CC')}",
                   f"-DCMAKE_CXX_COMPILER={toolchain.tool('SLATE_HOST_CXX')}", f"-D{hook}={hook_file}"]
        result = subprocess.run(command, cwd=ROOT, text=True, capture_output=True)
        combined_output = result.stdout + result.stderr
        normalized_output = " ".join(combined_output.split())
        if (result.returncode == 0 or f"Unapproved CMake project hook {hook}" not in normalized_output
                or marker.exists()):
            raise RuntimeError(f"CMake project-hook rejection failed for {hook}: "
                               f"exit {result.returncode}; marker exists={marker.exists()}; {combined_output}")
        print(f"PASS direct CMake configuration rejects {hook} before executing its hook")


SUPPORTED_ARCHIVE_SUFFIXES = (".zip", ".pkg.tar.zst", ".tar.xz", ".tar.gz", ".tgz")


def _audit_packages(lock: dict) -> None:
    platforms = lock.get("platforms")
    if not isinstance(platforms, dict) or not platforms:
        raise RuntimeError("toolchain lock must define host platform entries")
    for platform_id, entry in platforms.items():
        packages = entry.get("packages")
        if not isinstance(packages, list) or not packages:
            raise RuntimeError(f"toolchain lock platform {platform_id!r} has no packages")
        identifiers = [package["id"] for package in packages]
        if len(set(identifiers)) != len(identifiers):
            raise RuntimeError(f"toolchain lock package ids must be unique for {platform_id}")
        for package in packages:
            if not re.fullmatch(r"[0-9a-f]{64}", package["sha256"]):
                raise RuntimeError(f"toolchain package {package['id']} ({platform_id}) has an invalid SHA-256")
            if not package["url"].startswith("https://"):
                raise RuntimeError(f"toolchain package {package['id']} ({platform_id}) must download over HTTPS")
            if not str(package["url"]).endswith(SUPPORTED_ARCHIVE_SUFFIXES):
                raise RuntimeError(f"toolchain package {package['id']} ({platform_id}) has an unsupported archive type")


def _audit_profile_files() -> None:
    lock = toolchain.load_lock()
    if set(lock["tools"]) != set(environment.REQUIRED_TOOL_NAMES):
        raise RuntimeError("toolchain lock does not define exactly the pinned tool roles")
    if not str(lock["profiles"]["arm"].get("targetTriple", "")).strip():
        raise RuntimeError("toolchain lock profile 'arm' has no target triple")
    for platform_id in lock.get("platforms", {}):
        environment._tool_specs(lock, platform_id)
        profile = environment.host_profile(lock, platform_id)
        if not (str(profile.get("targetTriple", "")).strip() or str(profile.get("targetTriplePattern", "")).strip()):
            raise RuntimeError(f"toolchain lock host profile for {platform_id!r} has no target triple or pattern")
    _audit_packages(lock)
    host = toolchain.compiler_profile("host")
    for language, required in (("cFlags", "-std=c11"), ("cxxFlags", "-std=c++17")):
        if required not in host.get(language, []):
            raise RuntimeError(f"qualified host {language} profile must include {required}")
    for flag in ("-fno-exceptions", "-fno-rtti"):
        if host["cxxFlags"].count(flag) != 1:
            raise RuntimeError(f"qualified host C++ profile must contain {flag} exactly once")
    arm = toolchain.compiler_profile("arm")
    expected = ["-mcpu=cortex-m4", "-mthumb", "-mfpu=fpv4-sp-d16", "-mfloat-abi=hard"]
    for language in ("cFlags", "cxxFlags"):
        flags = arm[language]
        if any(flags.count(value) != 1 for value in expected):
            raise RuntimeError(f"toolchain lock {language} does not contain each Cortex-M4F ABI flag exactly once")
    if "-std=c11" not in arm["cFlags"]:
        raise RuntimeError("toolchain lock C profile must include -std=c11")
    for flag in ("-std=c++17", "-fno-exceptions", "-fno-rtti"):
        if arm["cxxFlags"].count(flag) != 1:
            raise RuntimeError(f"toolchain lock C++ profile must contain {flag} exactly once")
    if "-fno-exceptions" in arm["cFlags"] or "-fno-rtti" in arm["cFlags"]:
        raise RuntimeError("C++-only runtime flags must not leak into the C profile")


def _test_cmake_presets() -> None:
    for preset_type, expected in (
        ("configure", {"host", "arm-probe", "firmware"}),
        ("build", {"host", "arm-probe", "firmware"}),
    ):
        output = toolchain.run([toolchain.tool("SLATE_CMAKE"), f"--list-presets={preset_type}"], capture=True)
        found = set(re.findall(r'"([^"]+)"', output))
        if not expected.issubset(found):
            raise RuntimeError(f"CMake {preset_type} presets do not expose {sorted(expected)}: {output}")
        print(f"PASS CMake {preset_type} presets: {', '.join(sorted(expected))}")


def _doctor() -> None:
    _audit_profile_files()
    host_dir = _configure("host", clean=True)
    arm_dir = _configure("arm", clean=True)
    _audit_compile_commands("host")
    _audit_compile_commands("arm")
    _audit_link("host")
    _audit_link("arm")
    _verify_macros("host")
    _verify_macros("arm")
    print(f"Configured host compiler probes in {host_dir.relative_to(ROOT)}")
    print(f"Configured ARM compiler probes in {arm_dir.relative_to(ROOT)}")


def _test() -> None:
    _test_compile_command_parser()
    _test_cmake_presets()
    _build("host")
    _build("arm")
    _audit_arm_elf()
    _run_host_probe()
    _negative_mutation_tests()
    _test_complete_command_policy()
    _test_cmake_cache_policy()


def run(task: str) -> None:
    """Run the requested compiler qualification checks; raise on failure."""
    if task == "doctor":
        environment.validate_environment(task="doctor")
        _doctor()
    elif task == "check":
        _audit_profile_files()
        print("Compiler profile definitions match the locked language and ABI requirements")
    elif task == "verify":
        environment.validate_environment(task="verify-all")
        _doctor()
        _test()
    else:
        raise ValueError(f"unsupported compiler qualification command: {task!r}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: python -m tools.qualification <doctor|check|verify>")
    run(sys.argv[1])
