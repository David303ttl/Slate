# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""ARM fixture compilation, linking, image copy and rejection helpers for check suites."""

import json
import shutil
import subprocess

from slate_tools.build import compile_commands, production, toolchain
from slate_tools.common.paths import ROOT


def reject(action, rule):
    try:
        action()
    except RuntimeError as error:
        if rule not in str(error):
            raise RuntimeError(f"expected {rule}, got: {error}") from error
        return 1
    raise RuntimeError(f"mutation accepted: {rule}")


def compile_fixture(case, source, extra_flags=()):
    case.mkdir(parents=True, exist_ok=True)
    fixture, obj = case / "mutation.c", case / "mutation.o"
    fixture.write_text(source)
    toolchain.run([toolchain.tool("SLATE_ARM_GCC"), *toolchain.arm_flags("cFlags"),
                   *toolchain.load_lock()["commonCompileFlags"],
                   *production.image_compile_flags("application", "c"), *extra_flags,
                   *["-I" + str(ROOT / name) for name in production.configuration()["includeDirectories"]],
                   "-c", fixture, "-o", obj])
    return obj


def link_fixture(image, case, obj, roots=(), extra_flags=(), rejection=None, replace_parameters=False, libraries=None):
    name = f"slate_{image}"
    entries = json.loads((production.BUILD / "compile_commands.json").read_text(encoding="utf-8"))
    objects = [compile_commands.object_path(e) for e in entries if f"{name}.dir" in compile_commands.object_path(e).parts]
    if len(objects) != len(production.sources(image)):
        raise RuntimeError(f"{image}: fixture lost production objects")
    if replace_parameters:
        objects = [path for path in objects if path.name != "parameters.cpp" + toolchain.object_suffix("arm")]
    libraries = production.configuration()["imageLibraries"][image] if libraries is None else libraries
    elf = case / f"{name}.elf"
    command = [toolchain.tool("SLATE_ARM_GXX"), *toolchain.arm_arch_flags(), *production.configuration()["linkFlags"],
               *production.configuration()["imageLinkFlags"][image],
               "-T" + str(ROOT / f"firmware/generated/target/{image}_memory.ld"),
               *["-Wl," + flag for flag in production._layout()["required_link_flags"]],
               *["-Wl,--undefined=" + root for root in roots], *extra_flags,
               "-Wl,-Map=" + str(case / f"{name}.map"), *objects, obj, *["-l" + library for library in libraries], "-o", elf]
    result = subprocess.run(toolchain.local_arguments(command), cwd=ROOT, capture_output=True, text=True)
    output = result.stdout + result.stderr
    if rejection:
        if result.returncode == 0 or rejection not in output:
            raise RuntimeError(f"{case}: expected linker rejection {rejection}: {output}")
        return
    if result.returncode != 0 or "warning:" in output.lower():
        raise RuntimeError(f"{case}: valid fixture link failed or warned: {output}")
    for format_name, suffix in (("binary", "bin"), ("ihex", "hex")):
        toolchain.run([toolchain.tool("SLATE_ARM_OBJCOPY"), "-O", format_name, elf, case / f"{name}.{suffix}"])


def copy_image(image, case):
    case.mkdir(parents=True, exist_ok=True)
    for suffix in ("elf", "map", "bin", "hex"):
        shutil.copyfile(production.BUILD / f"slate_{image}.{suffix}", case / f"slate_{image}.{suffix}")
