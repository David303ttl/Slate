# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Parse and bound CMake/Ninja command edges on qualified hosts."""

import ctypes
import os
from pathlib import Path
import re
import shlex

if os.name == "nt":
    from ctypes import wintypes

from slate_tools.common.paths import ROOT


def windows_command_processor() -> Path:
    """Resolve the active Windows command processor without a machine path default."""
    if os.name != "nt":
        raise RuntimeError("Windows command processor is only available on Windows")
    system_root = os.environ.get("SystemRoot") or os.environ.get("WINDIR")
    if not system_root:
        raise RuntimeError("Windows SystemRoot/WINDIR is unavailable")
    executable = Path(system_root) / "System32" / "cmd.exe"
    if not executable.is_file():
        raise RuntimeError(f"Windows command processor is missing: {executable}")
    return executable.resolve()


def split_command_line(command: str) -> list[str]:
    if os.name == "nt":
        argument_count = ctypes.c_int()
        command_line_to_argv = ctypes.WinDLL("shell32", use_last_error=True).CommandLineToArgvW
        command_line_to_argv.argtypes = (wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_int))
        command_line_to_argv.restype = ctypes.POINTER(wintypes.LPWSTR)
        argv = command_line_to_argv(command, ctypes.byref(argument_count))
        if not argv:
            error_code = ctypes.get_last_error()
            raise RuntimeError(f"cannot parse Windows compiler command line (Win32 error {error_code})")
        try:
            return [argv[index] for index in range(argument_count.value)]
        finally:
            kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
            kernel32.LocalFree.argtypes = (ctypes.c_void_p,)
            kernel32.LocalFree.restype = ctypes.c_void_p
            kernel32.LocalFree(ctypes.cast(argv, ctypes.c_void_p))
    import shlex
    return shlex.split(command, posix=True)


def split_ninja_command(command: str) -> list[str]:
    if os.name == "nt":
        match = re.fullmatch(r'(.*?) /C "cd \. && (.*?) && cd \."', command)
        if match:
            if not same_path(match[1].strip('"'), windows_command_processor(), ROOT):
                raise RuntimeError("Ninja command uses an unapproved Windows command processor")
            return split_command_line(match[2])
        return split_command_line(command)
    segments = split_posix_ninja_edge(command)
    commands = [segment for segment in segments if segment != ["cd", "."]]
    if len(commands) != 1:
        raise RuntimeError("Ninja edge contains more than one command")
    return commands[0]


def split_posix_ninja_edge(command: str, *, working_directory: Path | None = None) -> list[list[str]]:
    """Parse CMake/Ninja's bounded POSIX `&&` edge without executing shell syntax."""
    tokens = shlex.split(command, posix=True)
    if not tokens:
        raise RuntimeError("Ninja edge is empty")
    if tokens[0] == ":":
        tokens = tokens[1:]
        if not tokens or tokens[0] != "&&":
            raise RuntimeError("Ninja edge has an invalid leading CMake no-op")
        tokens = tokens[1:]
    if tokens and tokens[-1] == ":":
        tokens = tokens[:-1]
        if not tokens or tokens[-1] != "&&":
            raise RuntimeError("Ninja edge has an invalid trailing CMake no-op")
        tokens = tokens[:-1]
    segments: list[list[str]] = []
    current: list[str] = []
    for token in tokens:
        if token == "&&":
            if not current:
                raise RuntimeError("Ninja edge contains an empty shell command")
            segments.append(current)
            current = []
        else:
            current.append(token)
    if not current:
        raise RuntimeError("Ninja edge ends with an empty shell command")
    segments.append(current)
    if any(token in {";", "||", "|", ">", "<"} for segment in segments for token in segment):
        raise RuntimeError("Ninja edge contains unsupported shell syntax")
    for segment in segments:
        if segment and segment[0] == "cd":
            allowed = segment == ["cd", "."]
            if len(segment) == 2 and working_directory is not None:
                allowed = allowed or same_path(segment[1], working_directory, ROOT)
            if not allowed:
                raise RuntimeError("Ninja edge contains an unsupported working-directory change")
    return segments


def same_path(value: str, expected: Path, directory: Path) -> bool:
    path = Path(value)
    if not path.is_absolute():
        path = directory / path
    return path.resolve() == expected.resolve()


def split_windows_production_edge(command: str) -> tuple[list[str], str]:
    processor, separator, inner = command.partition(' /C "cd . && ')
    if not separator or not same_path(processor.strip('"'), windows_command_processor(), ROOT):
        raise RuntimeError("unsupported link command wrapper")
    link, separator, tail = inner.partition(" && ")
    if not separator or not link or not tail:
        raise RuntimeError("unsupported link command wrapper: missing conversion edge")
    return split_command_line(link), tail.strip()


def split_windows_conversion_edge(command: str, *, working_directory: Path) -> list[list[str]]:
    wrapper = re.fullmatch(r'(.*?) /C "cd /D (.*?) && (.*?)""', command)
    if (not wrapper or not same_path(wrapper[1].strip('"'), windows_command_processor(), ROOT)
            or not same_path(wrapper[2].strip('"'), working_directory, ROOT)):
        raise RuntimeError("unsupported conversion command wrapper")
    return [split_command_line(part) for part in wrapper[3].split(" && ")]


def split_posix_production_edge(command: str, *, working_directory: Path) -> list[list[str]]:
    segments = split_posix_ninja_edge(command, working_directory=working_directory)
    if len(segments) == 4 and segments[1][0] == "cd":
        return [segments[0], segments[2], segments[3]]
    if len(segments) == 3 and all(segment[0] != "cd" for segment in segments):
        return segments
    raise RuntimeError("POSIX link edge must contain one link and two conversions")
