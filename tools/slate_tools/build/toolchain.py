# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Pinned compiler profiles, executable selection and local process execution."""
from __future__ import annotations
from functools import lru_cache
import os
import re
import shlex
import subprocess
from pathlib import Path
from typing import Iterable
from slate_tools.common.paths import ROOT, LOCK_PATH
from slate_tools.common.files import read_json
from slate_tools import environment

# CMake runs the generator from other working directories, so its path stays absolute.
ABSOLUTE_MAKE_PROGRAM_OPTION = "-DCMAKE_MAKE_PROGRAM="

def load_lock() -> dict:
    return read_json(LOCK_PATH)


def tool(name: str) -> str:
    value = os.environ.get(name, "")
    if not value:
        raise RuntimeError(f"required pinned tool environment variable {name} is unset; run python tools/slate.py doctor")
    path = Path(value)
    if not path.is_absolute() or not path.is_file():
        raise RuntimeError(f"{name} must resolve to an existing absolute executable path, got {value!r}")
    return str(path)


def local_arguments(command: Iterable[str], cwd: Path = ROOT) -> list[str]:
    args = [str(value) for value in command]
    # Keep all repository operands relative for every pinned tool, including
    # ARM binutils that may pass file names through a locale-dependent runtime.
    if args and (_is_locked_tool(args[0]) or Path(args[0]).is_relative_to((ROOT / "build"))):
        relative = Path(os.path.relpath(ROOT, cwd))
        spellings = ((str(ROOT), str(relative)), (ROOT.as_posix(), relative.as_posix()))
        # Windows resolves the executable before applying the child's cwd.
        # Preserve its absolute path while making only file operands relative.
        for value_index, value in enumerate(args[1:], start=1):
            if value.startswith(ABSOLUTE_MAKE_PROGRAM_OPTION):
                continue
            for root, replacement in spellings:
                pattern = re.escape(root) + r"(?=[/\\=]|$)"
                flags = re.IGNORECASE if os.name == "nt" else 0
                value = re.sub(pattern, lambda _: replacement, value, flags=flags)
            args[value_index] = value
    return args


@lru_cache(maxsize=None)
def _resolved(path: Path) -> Path:
    return path.resolve()


def _is_locked_tool(executable: str) -> bool:
    """Match a command against the active platform's approved executable paths."""
    candidate = Path(executable)
    if not candidate.is_absolute():
        return False
    for specification in load_lock()["tools"].values():
        path = os.environ.get(specification.get("environmentName", ""))
        if path and _resolved(candidate) == _resolved(Path(path)):
            return True
    return False


def run(command: Iterable[str], *, cwd: Path = ROOT, capture: bool = False) -> str:
    args = local_arguments(command, cwd)
    display = subprocess.list2cmdline(args) if os.name == "nt" else shlex.join(args)
    if capture:
        result = subprocess.run(args, cwd=cwd, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, encoding="utf-8", errors="replace", check=False)
        if result.returncode != 0:
            raise RuntimeError(f"command failed ({result.returncode}): {display}\n{result.stdout}")
        return result.stdout
    result = subprocess.run(args, cwd=cwd, check=False)
    if result.returncode != 0:
        raise RuntimeError(f"command failed ({result.returncode}): {display}")
    return ""


def object_suffix(profile: str = "host") -> str:
    if profile == "arm":
        return ".obj"
    return ".obj" if os.name == "nt" else ".o"


def host_executable_suffix() -> str:
    return ".exe" if os.name == "nt" else ""


def arm_flags(language: str) -> list[str]:
    return list(compiler_profile("arm")[language])


def compiler_profile(profile: str) -> dict:
    lock = load_lock()
    if profile == "host":
        return environment.host_profile(lock)
    return lock["profiles"][profile]


def target_triple(profile: str) -> str:
    return str(compiler_profile(profile)["targetTriple"])


def target_matches(profile: str, actual: str) -> bool:
    return environment.target_matches(actual, compiler_profile(profile))


def arm_arch_flags() -> list[str]:
    return [flag for flag in arm_flags("cFlags") if flag.startswith("-m")]
