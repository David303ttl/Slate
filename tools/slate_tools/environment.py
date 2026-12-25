# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Locate and validate the pinned build tools installed by `setup`."""

from __future__ import annotations

import json
import os
from pathlib import Path, PureWindowsPath
import platform
import re
import shutil
import subprocess
import sys
from typing import Mapping

from slate_tools.common.paths import LOCK_PATH, TOOLCHAIN_ROOT

TOOLCHAIN_LOCK_SCHEMA_VERSION = 1
SETUP_COMMAND = r".\tools\slate.ps1 setup" if os.name == "nt" else "./tools/slate.sh setup"
REQUIRED_TOOL_NAMES = (
    "cmake", "ninja", "python", "armGcc", "armGxx", "armAr", "armNm",
    "armObjcopy", "armObjdump", "armReadelf", "armSize", "armRanlib", "hostCc", "hostCxx",
)
PYTHON_ROLES = frozenset(("python",))
BUILD_BACKEND_ROLES = frozenset(("cmake", "ninja"))
HOST_COMPILER_ROLES = frozenset(("hostCc", "hostCxx"))
ARM_COMPILER_ROLES = frozenset(("armGcc", "armGxx", "armAr", "armNm", "armObjcopy",
                                "armObjdump", "armReadelf", "armSize", "armRanlib"))
FIRMWARE_BUILD_ROLES = PYTHON_ROLES | BUILD_BACKEND_ROLES | ARM_COMPILER_ROLES
HOST_TEST_ROLES = PYTHON_ROLES | BUILD_BACKEND_ROLES | HOST_COMPILER_ROLES
VERIFY_ROLES = FIRMWARE_BUILD_ROLES | HOST_COMPILER_ROLES
DISPOSABLE_DIRECTORIES = (PureWindowsPath("C:/Temp"),)
ARCHITECTURE_ALIASES = {
    "amd64": "x86_64",
    "x86_64": "x86_64",
    "aarch64": "aarch64",
    "arm64": "aarch64",
}


def host_platform(*, system: str | None = None, machine: str | None = None) -> str:
    """Return the canonical lock platform key for the current or given host."""
    os_name = (system if system is not None else platform.system()).lower()
    arch_raw = (machine if machine is not None else platform.machine()).lower()
    arch = ARCHITECTURE_ALIASES.get(arch_raw)
    if os_name == "windows" and arch == "x86_64":
        return "windows-x86_64"
    if os_name == "linux" and arch in ("x86_64", "aarch64"):
        return f"linux-{arch}"
    raise RuntimeError(f"unsupported host platform: {os_name}/{arch_raw}")


def platform_lock(lock: Mapping, platform_id: str | None = None) -> Mapping:
    """Return the platform-specific lock section for the active or given host."""
    selected = platform_id or host_platform()
    platforms = lock.get("platforms")
    if not isinstance(platforms, Mapping) or selected not in platforms:
        raise RuntimeError(f"toolchain lock does not define host platform {selected!r}")
    return platforms[selected]


def platform_packages(lock: Mapping, platform_id: str | None = None) -> list[dict]:
    packages = platform_lock(lock, platform_id).get("packages")
    if not isinstance(packages, list):
        raise RuntimeError("toolchain lock platform entry must define a packages list")
    return list(packages)


def host_profile(lock: Mapping, platform_id: str | None = None) -> dict:
    """Return the merged host compiler profile for the active or given host."""
    base = lock.get("profiles", {}).get("host", {})
    overlay = platform_lock(lock, platform_id).get("hostProfile", {})
    merged = dict(base)
    merged.update(overlay)
    return merged


def target_matches(actual: str, profile: Mapping) -> bool:
    """Check a compiler's -dumpmachine output against exact triple or regex pattern."""
    exact = profile.get("targetTriple")
    if exact is not None:
        return actual == str(exact)
    pattern = profile.get("targetTriplePattern")
    if pattern is not None:
        return re.fullmatch(str(pattern), actual) is not None
    raise RuntimeError("compiler profile must define targetTriple or targetTriplePattern")


def task_tool_roles(task: str) -> frozenset[str]:
    """Return only the pinned executables used by a public task."""
    if task in {"doctor", "verify-all"}:
        return frozenset(REQUIRED_TOOL_NAMES)
    if task in {"setup", "generate", "check", "measure-runtime", "package-manager", "build-quickstart", "build-docs", "pack-release"}:
        return PYTHON_ROLES
    if task in {"test", "verify-assets", "generate-banks", "prepare-bank"}:
        return HOST_TEST_ROLES
    if task in {"build", "build-timing"}:
        return FIRMWARE_BUILD_ROLES
    if task in {"verify", "verify-timing"}:
        return VERIFY_ROLES
    if task in {"verify-capture", "verify-editor"}:
        return PYTHON_ROLES | frozenset(("cmake",)) if os.name == "nt" else HOST_TEST_ROLES
    if task in {
        "device-info", "preview-application", "flash-application", "readback-application",
        "exit-rom-dfu", "preview-bootloader", "service-bootloader",
    }:
        return PYTHON_ROLES
    raise ValueError(f"no tool requirements are defined for task {task!r}")


def load_lock(path: Path = LOCK_PATH) -> dict:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise RuntimeError(f"cannot read toolchain lock {path}: {error}") from error
    if not isinstance(data, dict) or data.get("schemaVersion") != TOOLCHAIN_LOCK_SCHEMA_VERSION:
        version = data.get("schemaVersion") if isinstance(data, dict) else None
        raise RuntimeError(f"unsupported tool lock schemaVersion {version!r} in {path}")
    return data


def _tool_specs(lock: Mapping, platform_id: str | None = None) -> dict[str, dict]:
    tools = lock.get("tools")
    if not isinstance(tools, dict) or set(tools) != set(REQUIRED_TOOL_NAMES):
        raise RuntimeError("toolchain lock must define exactly the pinned tool roles")
    entry = platform_lock(lock, platform_id)
    tool_paths = entry.get("toolPaths", {})
    system_tools = entry.get("systemTools", {})
    merged: dict[str, dict] = {}
    for role in REQUIRED_TOOL_NAMES:
        spec = dict(tools[role])
        if role in tool_paths:
            spec["path"] = tool_paths[role]
            spec["system"] = False
        elif role in system_tools:
            spec.update(system_tools[role])
            spec["system"] = True
        else:
            raise RuntimeError(f"toolchain lock platform entry omits tool {role!r}")
        merged[role] = spec
    return merged


def _in_disposable_directory(path: Path) -> bool:
    if os.name != "nt":
        return False
    parts = tuple(part.casefold() for part in PureWindowsPath(path).parts)
    return any(parts[:len(root.parts)] == tuple(part.casefold() for part in root.parts)
               for root in DISPOSABLE_DIRECTORIES)


def toolchain_root() -> Path:
    """Return the validated directory holding the installed pinned tools."""
    if not TOOLCHAIN_ROOT.is_absolute():
        raise RuntimeError(f"SLATE_TOOLCHAIN_DIR must be an absolute directory; received {str(TOOLCHAIN_ROOT)!r}")
    if _in_disposable_directory(TOOLCHAIN_ROOT):
        raise RuntimeError(f"the toolchain directory {TOOLCHAIN_ROOT} is disposable; use a persistent location")
    return TOOLCHAIN_ROOT


def resolve_tool(tool: Mapping, key: str, *, root: Path | None = None) -> Path:
    if tool.get("system"):
        executable = str(tool["executable"])
        found = shutil.which(executable)
        if not found:
            raise RuntimeError(f"required system tool '{key}' ({executable}) is not installed on PATH")
        return Path(found).resolve()
    path = (root if root is not None else toolchain_root()) / str(tool["path"])
    if not path.is_file():
        raise RuntimeError(f"required tool '{key}' is not installed at {path}. Run {SETUP_COMMAND}")
    return path.resolve()


def pinned_python(lock: Mapping | None = None) -> Path | None:
    """Return the installed pinned interpreter, or None before `setup`."""
    spec = _tool_specs(lock if lock is not None else load_lock())["python"]
    path = toolchain_root() / str(spec["path"])
    return path.resolve() if path.is_file() else None


def _run_probe(path: Path, arguments: list[str]) -> str:
    try:
        result = subprocess.run([str(path), *arguments], capture_output=True, text=True,
                                encoding="utf-8", errors="replace", check=False)
    except OSError as error:
        raise RuntimeError(f"tool probe could not execute {path}: {error}") from error
    output = result.stdout + result.stderr
    if result.returncode != 0:
        raise RuntimeError(f"tool version probe failed with exit {result.returncode} at {path}: {output.strip()}")
    return output


def validate_tool(tool: Mapping, key: str, path: Path) -> None:
    """Check the executable's reported version and export it for build steps."""
    version_output = _run_probe(path, [str(value) for value in tool.get("versionArgs", [])])
    pattern = str(tool.get("versionPattern", ""))
    if not pattern or not re.search(pattern, version_output):
        remediation = "" if tool.get("system") else f" Run {SETUP_COMMAND}"
        raise RuntimeError(f"tool '{key}' version mismatch at {path}: expected {tool.get('version')} matching "
                           f"{pattern!r}, received {version_output.strip()!r}.{remediation}")
    environment_name = str(tool.get("environmentName", ""))
    if not environment_name:
        raise RuntimeError(f"tool '{key}' has no environmentName in the lock")
    os.environ[environment_name] = str(path)


def scrub_ambient(lock: Mapping) -> list[str]:
    """Remove inherited compiler and CMake injection variables from this process."""
    removed = []
    for name in [str(raw) for raw in lock.get("rejectedEnvironment", [])] + \
            [str(raw) for raw in lock.get("rejectedCMakeProjectHooks", [])]:
        if os.environ.pop(name, "").strip():
            removed.append(name)
    if removed:
        print(f"NOTE ignoring inherited build variables: {', '.join(removed)}")
    return removed


def _check_target(tool_key: str, path: Path, profile: Mapping) -> None:
    actual = _run_probe(path, ["-dumpmachine"]).strip()
    if not target_matches(actual, profile):
        expected = profile.get("targetTriple") or profile.get("targetTriplePattern")
        raise RuntimeError(f"{tool_key} target mismatch: expected {expected!r}, received {actual!r}")


def _check_runtime_identity(python: Path) -> None:
    current = Path(sys.executable).resolve()
    if current != python:
        raise RuntimeError(f"Slate is running under {current}, but the pinned Python is {python}; "
                           f"start it with {SETUP_COMMAND.rsplit(' ', 1)[0]} <task>")


def validate_environment(lock: Mapping | None = None, *, task: str) -> dict[str, Path]:
    """Validate only the pinned tools required by one task."""
    selected_lock = lock if lock is not None else load_lock()
    roles = task_tool_roles(task)
    scrub_ambient(selected_lock)
    specs = _tool_specs(selected_lock)
    root = toolchain_root()
    resolved = {key: resolve_tool(specs[key], key, root=root) for key in roles}
    for key in roles:
        validate_tool(specs[key], key, resolved[key])

    arm_profile = selected_lock.get("profiles", {}).get("arm", {})
    if "armGcc" in resolved:
        _check_target("armGcc", resolved["armGcc"], arm_profile)
    if "hostCc" in resolved:
        _check_target("hostCc", resolved["hostCc"], host_profile(selected_lock))
        if not specs["hostCc"].get("system"):
            host_bin = str(resolved["hostCc"].parent)
            path_entries = os.environ.get("PATH", "").split(os.pathsep)
            if host_bin not in path_entries:
                os.environ["PATH"] = host_bin + (os.pathsep + os.environ["PATH"] if os.environ.get("PATH") else "")
    if "python" in resolved:
        _check_runtime_identity(resolved["python"])

    print(f"PASS pinned tools: {', '.join(sorted(roles))}")
    return resolved
