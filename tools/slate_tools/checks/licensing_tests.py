# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise license rejection and generated-source notice preservation."""

from pathlib import Path
from tempfile import TemporaryDirectory

from slate_tools.common import licensing


def run():
    for name in ("source.c", "source.cpp", "source.h", "vectors.def", "memory.ld",
                 "tool.py", "tool.ps1", "CMakeLists.txt", "config.cmake", "test.cpp.in"):
        path = Path(name)
        header = licensing.notice(path)
        licensing.inspect_notice(path, header + "\n")
        licensing.inspect_notice(path, header.replace("2026", "2026-2027"))
        if licensing.comment_style(path) == "hash":
            licensing.inspect_notice(path, "#!/usr/bin/env python3\n" + header)
        contributor = header.replace("2026 Pawel Marczak", "2027 Another Author")
        added = next(line for line in contributor.splitlines(True) if "FileCopyrightText" in line)
        licensing.inspect_notice(path, contributor)
        licensing.inspect_notice(path, header.replace("Pawel Marczak", "Pawel Marczak\n" + added.rstrip("\n")))
        for source in ("", header.replace("GPL-3.0-only", "MIT"),
                       header.replace("SPDX-FileCopyrightText", "Copyright"),
                       header.replace(" Pawel Marczak", ""),
                       header.replace("2026 ", ""), "code\n" + header):
            try:
                licensing.inspect_notice(path, source)
            except RuntimeError:
                pass
            else:
                raise RuntimeError(f"{name}: invalid license notice accepted")
        licensed = licensing.generated_notice(path, b"body\n")
        if licensing.generated_notice(path, licensed) != licensed:
            raise RuntimeError("generated notice is not idempotent")
    if licensing.generated_notice(Path("metadata.json"), b"{}") != b"{}":
        raise RuntimeError("license notice changed JSON encoding")
    with TemporaryDirectory() as directory:
        root = Path(directory)
        (root / "LICENSE").write_text((licensing.ROOT / "LICENSE").read_text())
        (root / "CMakeLists.txt").write_text(licensing.notice(Path("CMakeLists.txt")))
        for folder in licensing.SOURCE_DIRECTORIES:
            path = root / folder / "nested/new.py"
            path.parent.mkdir(parents=True)
            path.write_text(licensing.notice(path))
        upstream = root / "third_party/upstream/source.c"
        upstream.parent.mkdir(parents=True)
        upstream.write_text("/* upstream license retained */")
        licensing.check(root)
        (root / "tools/nested/new.py").write_text("")
        try:
            licensing.check(root)
        except RuntimeError:
            pass
        else:
            raise RuntimeError("new unlicensed source accepted")
    print("PASS SPDX rejection, recursive source discovery and generated notices")
