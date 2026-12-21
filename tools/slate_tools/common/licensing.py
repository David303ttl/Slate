# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Slate source notices and local license enforcement."""

from pathlib import Path
import re

from slate_tools.common.paths import ROOT

LICENSE_ID = "GPL-3.0-only"
COPYRIGHT_HOLDER = "Pawel Marczak"
FIRST_YEAR = 2026
SOURCE_DIRECTORIES = ("firmware", "tools", "tests", "cmake")
C_SUFFIXES = {".c", ".cpp", ".h", ".hpp", ".def", ".ld", ".s", ".S"}
SCRIPT_SUFFIXES = {".py", ".ps1", ".sh", ".cmake"}


def comment_style(path):
    path = Path(path)
    if path.suffix == ".in":
        path = path.with_suffix("")
    if path.suffix in C_SUFFIXES:
        return "c"
    if path.suffix == ".lua":
        return "lua"
    if path.suffix in SCRIPT_SUFFIXES or path.name == "CMakeLists.txt":
        return "hash"
    return None


def notice(path):
    lines = (f"SPDX-FileCopyrightText: {FIRST_YEAR} {COPYRIGHT_HOLDER}",
             f"SPDX-License-Identifier: {LICENSE_ID}")
    if comment_style(path) == "c":
        return "/* " + "\n * ".join(lines) + "\n */\n"
    if comment_style(path) == "hash":
        return "".join("# " + line + "\n" for line in lines)
    if comment_style(path) == "lua":
        return "".join("-- " + line + "\n" for line in lines)
    return ""


def generated_notice(path, content):
    """Preserve template notices and license generated source without altering JSON."""
    if b"SPDX-License-Identifier:" in content:
        return content
    return notice(path).encode("utf-8") + content


def licensed_artifacts(artifacts):
    return {path: generated_notice(path, content) for path, content in artifacts.items()}


def inspect_notice(path, source):
    style = comment_style(path)
    if style is None:
        return
    if source.startswith("#!"):
        source = source.partition("\n")[2]
    if style == "c":
        match = re.match(r"(?:(?:/\*.*?\*/|//[^\n]*)\s*)+", source, re.S)
    elif style == "lua":
        match = re.match(r"(?:--[^\n]*\n)+", source)
    else:
        match = re.match(r"(?:#[^\n]*\n)+", source)
    header = match[0] if match else ""
    identifiers = re.findall(r"SPDX-License-Identifier: ([^\n*]+)", header)
    copyrighted = re.search(r"SPDX-FileCopyrightText: \d{4}(?:-\d{4})? +[^\s*]", header)
    if [value.strip() for value in identifiers] != [LICENSE_ID] or not copyrighted:
        raise RuntimeError(f"{path}: missing/invalid SPDX license or copyright notice")


def check(root=ROOT):
    root = Path(root)
    license_text = (root / "LICENSE").read_text(encoding="utf-8")
    if "GNU GENERAL PUBLIC LICENSE" not in license_text or "Version 3, 29 June 2007" not in license_text:
        raise RuntimeError("LICENSE: GPLv3 license text missing")
    paths = [root / "CMakeLists.txt"]
    for directory in SOURCE_DIRECTORIES:
        paths.extend(path for path in (root / directory).rglob("*")
                     if path.is_file() and comment_style(path) is not None)
    for path in sorted(paths):
        inspect_notice(path.relative_to(root), path.read_text(encoding="utf-8"))
    print("PASS Slate SPDX source/template/build/tooling notices and GPLv3 license text")
