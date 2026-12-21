# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Audit the pinned mathematical runtime closure selected by the linker."""

from slate_tools.build import toolchain
from pathlib import Path
import re

def audit(image, map_text, directory, inspect_object):
    config = toolchain.load_lock()["production"]
    libraries = config["imageLibraries"][image]
    approved = {}
    for library in libraries:
        name = "lib" + library + ".a"
        path = Path(toolchain.run([toolchain.tool("SLATE_ARM_GXX"), *toolchain.arm_arch_flags(),
                            "-print-file-name=" + name], capture=True).strip()).resolve()
        if not path.is_file() or "thumb/v7e-m+fp/hard" not in path.as_posix():
            raise RuntimeError(f"{image}: unexpected runtime archive path {path}")
        approved[path] = set(config["runtimeArchiveMembers"][name])
    for value in re.findall(r"^LOAD\s+([^\r\n]+)$", map_text, re.M):
        if re.search(r"\.(?:a|lib)$", value, re.I) and Path(value).resolve() not in approved:
            raise RuntimeError(f"{image}: unexpected linked runtime archive {value}")
    header = map_text.split("Discarded input sections", 1)[0]
    members = re.findall(r"^([^\s][^\r\n]+?\.(?:a|lib))\(([^)]+)\)\s*$", header, re.M)
    records = []
    for archive_name, member in sorted(set(members)):
        archive = Path(archive_name).resolve()
        if archive not in approved or member not in approved[archive] or Path(member).name != member:
            raise RuntimeError(f"{image}: unreviewed runtime archive member {archive_name}({member})")
        output = directory / "runtime" / archive.name
        output.mkdir(parents=True, exist_ok=True)
        toolchain.run([toolchain.tool("SLATE_ARM_AR"), "x", archive, member], cwd=output)
        obj = output / member
        sections = inspect_object(obj)
        for section in sections:
            if section["size_bytes"] and "ALLOC" in section["flags"] and "READONLY" not in section["flags"]:
                raise RuntimeError(f"{obj}: unexpected mutable runtime section {section['name']}")
        records.append(dict(archive=archive.name, member=member))
    return records
