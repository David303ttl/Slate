# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Reject host paths and foreign firmware identifiers in published image artifacts."""

import ctypes
import os
from pathlib import Path
import re

from slate_tools.common.paths import ROOT

MIN_TEXT_RUN_BYTES = 8
MAX_WINDOWS_PATH_CHARS = 32768
HOST_PATH_PATTERN = re.compile(r"[A-Za-z]:[/\\]|\\\\[^\\\s]+\\|/(?:home|Users|tmp|private|mnt)/")
FOREIGN_IDENTIFIERS = re.compile(r"preenfm|preenttl", re.IGNORECASE)


def require_clean_text(text):
    if HOST_PATH_PATTERN.search(text):
        raise RuntimeError("published image artifact contains an absolute host path")
    if FOREIGN_IDENTIFIERS.search(text):
        raise RuntimeError("published image artifact contains a foreign firmware identifier")


def require_clean_binary(data):
    pattern = rb"[ -~]{" + str(MIN_TEXT_RUN_BYTES).encode("ascii") + rb",}"
    for match in re.finditer(pattern, data):
        require_clean_text(match[0].decode("ascii"))
    # UTF-16 filenames must not evade the printable-byte scan.
    for root in (str(ROOT), ROOT.as_posix()):
        if root.encode("utf-16-le") in data:
            raise RuntimeError("published image artifact contains a UTF-16 checkout path")


def _path_spellings(path):
    values = {str(path), path.as_posix()}
    if os.name == "nt":
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        function = kernel.GetShortPathNameW
        function.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint32]
        function.restype = ctypes.c_uint32
        required = function(str(path), None, 0)
        if required:
            buffer = ctypes.create_unicode_buffer(min(required, MAX_WINDOWS_PATH_CHARS))
            size = function(str(path), buffer, len(buffer))
            if 0 < size < len(buffer):
                values.update((buffer.value, buffer.value.replace("\\", "/")))
    return values


def require_clean_bundle(bundle):
    """Reject the checkout or home directory in any file of a published plug-in bundle."""
    needles = {spelling.lower().encode(encoding) for path in (ROOT, Path.home()) for spelling in _path_spellings(path)
               for encoding in ("utf-8", "utf-16-le")}
    files = [path for path in bundle.rglob("*") if path.is_file()]
    if not files:
        raise RuntimeError(f"published plug-in bundle is empty: {bundle.name}")
    for path in files:
        data = path.read_bytes().lower()
        if any(needle in data for needle in needles):
            raise RuntimeError(f"published plug-in contains a host path: {path.relative_to(bundle.parent)}")


def root_relative_map(text):
    roots = [(ROOT, ".")]
    compiler = os.environ.get("SLATE_ARM_GXX")
    if not compiler:
        raise RuntimeError("pinned ARM compiler is required to sanitize toolchain paths")
    roots.append((Path(compiler).parent.parent, "toolchains/arm"))
    replacements = [(spelling, replacement) for path, replacement in roots for spelling in _path_spellings(path)]
    for spelling, replacement in sorted(replacements, key=lambda row: len(row[0]), reverse=True):
        pattern = re.escape(spelling) + r"(?=[/\\]|$)"
        flags = re.IGNORECASE if os.name == "nt" else 0
        text = re.sub(pattern, lambda _: replacement, text, flags=flags)
    text = text.replace("\\", "/")
    require_clean_text(text)
    return text
