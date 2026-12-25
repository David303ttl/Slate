# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Regression checks for pinned tool location, version gates and ambient-variable scrubbing."""

from __future__ import annotations

import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from unittest.mock import patch

from slate_tools import environment
from slate_tools.environment import (
    ARM_COMPILER_ROLES,
    BUILD_BACKEND_ROLES,
    HOST_COMPILER_ROLES,
    HOST_TEST_ROLES,
    PYTHON_ROLES,
    REQUIRED_TOOL_NAMES,
    _check_runtime_identity,
    _check_target,
    pinned_python,
    resolve_tool,
    scrub_ambient,
    task_tool_roles,
    toolchain_root,
    validate_environment,
    validate_tool,
)
from slate_tools.common.files import (
    FILE_HASH_CHUNK_BYTES,
    canonical_json_bytes,
    sha256_bytes,
    sha256_file,
)


def _expect_failure(operation, fragments: tuple[str, ...]) -> None:
    try:
        operation()
    except (OSError, ValueError, RuntimeError) as error:
        message = str(error)
        if any(fragment not in message for fragment in fragments):
            raise RuntimeError(f"unexpected rejection message: {message}") from error
        return
    raise RuntimeError("invalid tool setup was accepted")


def _test_task_scoped_tools() -> None:
    from slate_tools.command_contract import ALL_TASKS

    complete = frozenset(REQUIRED_TOOL_NAMES)
    if task_tool_roles("generate") != PYTHON_ROLES or task_tool_roles("check") != PYTHON_ROLES:
        raise RuntimeError("source generation/checks must require only pinned Python")
    if task_tool_roles("setup") != PYTHON_ROLES:
        raise RuntimeError("setup must require only the pinned Python it runs under")
    if task_tool_roles("build") != PYTHON_ROLES | BUILD_BACKEND_ROLES | ARM_COMPILER_ROLES:
        raise RuntimeError("firmware build tool requirements include unrelated compilers")
    if task_tool_roles("test") != PYTHON_ROLES | BUILD_BACKEND_ROLES | HOST_COMPILER_ROLES:
        raise RuntimeError("host tests do not declare their compiler/build backend requirements")
    for task in ("verify-assets", "generate-banks", "prepare-bank"):
        if task_tool_roles(task) != HOST_TEST_ROLES:
            raise RuntimeError(f"{task} does not declare its host build graph requirements")
    expected_desktop = PYTHON_ROLES | frozenset(("cmake",)) if os.name == "nt" else HOST_TEST_ROLES
    for task in ("verify-capture", "verify-editor"):
        if task_tool_roles(task) != expected_desktop:
            raise RuntimeError(f"{task} requires unrelated toolchain roles")
    if task_tool_roles("package-manager") != PYTHON_ROLES:
        raise RuntimeError("Slate Manager packaging selected unrelated development tools")
    if task_tool_roles("build-quickstart") != PYTHON_ROLES or task_tool_roles("build-docs") != PYTHON_ROLES:
        raise RuntimeError("guide build selected unrelated development tools")
    if task_tool_roles("pack-release") != PYTHON_ROLES:
        raise RuntimeError("release packaging selected unrelated development tools")
    if task_tool_roles("doctor") != complete or task_tool_roles("verify-all") != complete:
        raise RuntimeError("complete compiler qualification does not select every pinned tool")
    for task in ALL_TASKS:
        task_tool_roles(task)
    for task in ("build-assets", "build-capture"):
        try:
            task_tool_roles(task)
        except ValueError:
            pass
        else:
            raise RuntimeError(f"removed task {task} still has tool requirements")
    print("PASS task tool scope: every public task selects only the pinned tools it uses")


def _fixture_lock() -> dict:
    platform_id = environment.host_platform()
    tools = {name: {"version": name, "environmentName": f"SLATE_FIXTURE_{name}"}
             for name in REQUIRED_TOOL_NAMES}
    tool_paths = {name: f"fixture/{name}.exe" for name in REQUIRED_TOOL_NAMES}
    return {
        "platforms": {
            platform_id: {
                "packages": [],
                "toolPaths": tool_paths,
                "hostProfile": {"targetTriple": "x86_64-test", "linkFlags": []},
            },
        },
        "tools": tools,
        "profiles": {"host": {"cFlags": ["-std=c11"], "cxxFlags": ["-std=c++17", "-fno-exceptions", "-fno-rtti"]},
                     "arm": {"targetTriple": "arm-none-eabi"}},
        "rejectedEnvironment": ["CFLAGS"],
        "rejectedCMakeProjectHooks": [],
    }


def _test_environment_validation_scope() -> None:
    lock = _fixture_lock()
    with tempfile.TemporaryDirectory(prefix="slate tool root ") as temporary, \
            patch.object(environment, "TOOLCHAIN_ROOT", Path(temporary)):
        (Path(temporary) / "fixture").mkdir()
        for name in REQUIRED_TOOL_NAMES:
            (Path(temporary) / "fixture" / f"{name}.exe").write_bytes(b"x")
        with patch.dict(os.environ, {"PATH": os.environ.get("PATH", "")}), \
                patch.object(environment, "validate_tool") as validate, \
                patch.object(environment, "_check_target"), \
                patch.object(environment, "_check_runtime_identity"):
            selected = validate_environment(lock, task="generate")
            if set(selected) != {"python"} or [call.args[1] for call in validate.call_args_list] != ["python"]:
                raise RuntimeError("generate validated tools outside its Python dependency")
            validate.reset_mock()
            selected = validate_environment(lock, task="doctor")
            if set(selected) != set(REQUIRED_TOOL_NAMES):
                raise RuntimeError("doctor did not resolve the complete pinned tool set")
    print("PASS environment task validation: generation checks Python only; doctor checks all tools")


def _test_tool_location() -> None:
    with tempfile.TemporaryDirectory(prefix="Slate tool paths é 東京 ") as temporary:
        root = Path(temporary)
        (root / "arm" / "bin").mkdir(parents=True)
        executable = root / "arm" / "bin" / "tool fixture.exe"
        executable.write_bytes(b"tool")
        specification = {"path": "arm/bin/tool fixture.exe"}
        if resolve_tool(specification, "fixture", root=root) != executable.resolve():
            raise RuntimeError("tool lookup failed for a path with spaces and non-ASCII characters")
        _expect_failure(lambda: resolve_tool({"path": "arm/bin/missing.exe"}, "fixture", root=root),
                        ("fixture", "not installed", environment.SETUP_COMMAND))
        with patch.object(environment, "TOOLCHAIN_ROOT", root):
            platform_id = environment.host_platform()
            present_lock = {
                "platforms": {platform_id: {"toolPaths": {name: "arm/bin/tool fixture.exe" for name in REQUIRED_TOOL_NAMES}}},
                "tools": {name: {} for name in REQUIRED_TOOL_NAMES},
            }
            missing_lock = {
                "platforms": {platform_id: {"toolPaths": {name: "missing.exe" for name in REQUIRED_TOOL_NAMES}}},
                "tools": {name: {} for name in REQUIRED_TOOL_NAMES},
            }
            if pinned_python(present_lock) != executable.resolve():
                raise RuntimeError("pinned Python was not located in the toolchain directory")
            if pinned_python(missing_lock) is not None:
                raise RuntimeError("a missing pinned Python must report as not installed")
        with patch("slate_tools.environment.shutil.which", return_value=str(executable)):
            if resolve_tool({"system": True, "executable": "gcc"}, "hostCc", root=root) != executable.resolve():
                raise RuntimeError("system tool resolution did not return the resolved executable")
        with patch("slate_tools.environment.shutil.which", return_value=None):
            _expect_failure(lambda: resolve_tool({"system": True, "executable": "gcc"}, "hostCc", root=root),
                            ("hostCc", "gcc", "not installed on PATH"))
    if os.name == "nt":
        for disposable in ("C:\\Temp\\slate-pinned", "c:/temp/slate-pinned"):
            with patch.object(environment, "TOOLCHAIN_ROOT", Path(disposable)):
                _expect_failure(toolchain_root, ("disposable",))
        with patch.object(environment, "TOOLCHAIN_ROOT", Path("C:/Temporary/slate")):
            if toolchain_root() != Path("C:/Temporary/slate"):
                raise RuntimeError("a directory that only shares a name prefix with C:/Temp was rejected")
    with patch.object(environment, "TOOLCHAIN_ROOT", Path("relative/toolchain")):
        _expect_failure(toolchain_root, ("absolute",))
    print("PASS environment location: tools resolve under the toolchain directory; missing, relative and "
          "disposable roots are rejected")


def _test_version_gates() -> None:
    with tempfile.TemporaryDirectory(prefix="slate ASCII-é identity ") as temporary:
        executable = Path(temporary) / "fixture-compiler"
        payload = b"pinned\x00tool\xffbytes" + bytes(range(256)) * (FILE_HASH_CHUNK_BYTES // 256 + 1)
        executable.write_bytes(payload)
        expected = hashlib.sha256(executable.read_bytes()).hexdigest()
        if sha256_file(executable) != expected or sha256_bytes(payload) != expected:
            raise RuntimeError("shared SHA-256 helpers differ for binary data across a chunk boundary")
        specification = {"versionArgs": ["--version"], "versionPattern": r"fixture compiler 1\.0",
                         "version": "1.0", "environmentName": "SLATE_TEST_COMPILER"}
        result = subprocess.CompletedProcess(args=[str(executable)], returncode=0,
                                             stdout="fixture compiler 2.0\n", stderr="")
        with patch("slate_tools.environment.subprocess.run", return_value=result):
            _expect_failure(lambda: validate_tool(specification, "fixture", executable),
                            ("fixture", "version mismatch", "1.0"))
        result.stdout = "fixture compiler 1.0\n"
        with patch("slate_tools.environment.subprocess.run", return_value=result), \
                patch.dict(os.environ, {}, clear=False):
            validate_tool(specification, "fixture", executable)
            if os.environ.get("SLATE_TEST_COMPILER") != str(executable):
                raise RuntimeError("a validated tool was not exported for build steps")
            del os.environ["SLATE_TEST_COMPILER"]

    identity = {"z": "é漢字", "a": [1, 2]}
    expected_identity = b'{"a":[1,2],"z":"\\u00e9\\u6f22\\u5b57"}'
    if canonical_json_bytes(identity) != expected_identity:
        raise RuntimeError("canonical JSON identity changed ordering, escaping or compact encoding")
    print("PASS environment identity: executable versions are enforced; shared SHA-256 and canonical JSON are stable")


def _test_ambient_variables() -> None:
    lock = {"rejectedEnvironment": ["CFLAGS"], "rejectedCMakeProjectHooks": ["CMAKE_PROJECT_INCLUDE"]}
    with patch.dict(os.environ, {"CFLAGS": "injected", "CMAKE_PROJECT_INCLUDE": "hook", "KEEP": "1"}):
        removed = scrub_ambient(lock)
        if sorted(removed) != ["CFLAGS", "CMAKE_PROJECT_INCLUDE"] or "CFLAGS" in os.environ \
                or "CMAKE_PROJECT_INCLUDE" in os.environ or os.environ.get("KEEP") != "1":
            raise RuntimeError("inherited compiler flags and CMake hooks were not scrubbed in isolation")
    with patch.dict(os.environ, {"CFLAGS": ""}):
        if scrub_ambient(lock) != []:
            raise RuntimeError("an empty inherited variable was reported")
    print("PASS environment injection: inherited compiler flags and CMake hooks are removed from the process")


def _test_targets_and_python_identity() -> None:
    assert environment.host_platform(system="Windows", machine="AMD64") == "windows-x86_64"
    assert environment.host_platform(system="Linux", machine="x86_64") == "linux-x86_64"
    assert environment.host_platform(system="Linux", machine="aarch64") == "linux-aarch64"
    assert environment.host_platform(system="Linux", machine="arm64") == "linux-aarch64"
    _expect_failure(lambda: environment.host_platform(system="Darwin", machine="arm64"), ("unsupported host platform",))
    with tempfile.TemporaryDirectory(prefix="slate targets ") as temporary:
        root = Path(temporary)
        compiler = root / "arm-none-eabi-gcc"
        with patch("slate_tools.environment._run_probe", return_value="arm-none-eabi\n"):
            _check_target("armGcc", compiler, {"targetTriple": "arm-none-eabi"})
        with patch("slate_tools.environment._run_probe", return_value="wrong-target\n"):
            _expect_failure(lambda: _check_target("armGcc", compiler, {"targetTriple": "arm-none-eabi"}),
                            ("armGcc", "target mismatch", "wrong-target"))
        linux_x64_profile = {"targetTriplePattern": r"^x86_64-(?:[a-z0-9_]+-)?linux(?:-gnu)?$"}
        for triple in ("x86_64-linux-gnu", "x86_64-pc-linux-gnu", "x86_64-redhat-linux"):
            with patch("slate_tools.environment._run_probe", return_value=triple + "\n"):
                _check_target("hostCc", compiler, linux_x64_profile)
        with patch("slate_tools.environment._run_probe", return_value="aarch64-linux-gnu\n"):
            _expect_failure(lambda: _check_target("hostCc", compiler, linux_x64_profile),
                            ("hostCc", "target mismatch", "aarch64-linux-gnu"))
        python = root / "python"
        python.touch()
        with patch("slate_tools.environment.sys.executable", str(python)):
            _check_runtime_identity(python.resolve())
        with patch("slate_tools.environment.sys.executable", str(root / "other")):
            _expect_failure(lambda: _check_runtime_identity(python.resolve()), ("pinned Python",))
    print("PASS environment identity: host platforms, compiler targets and the active Python are checked")


def _test_bootstrap_path_allowlist() -> None:
    tools_directory = str(Path(__file__).resolve().parents[3])
    if tools_directory not in sys.path:
        sys.path.insert(0, tools_directory)
    import slate

    with tempfile.TemporaryDirectory(prefix="slate stdlib path ") as temporary:
        prefix = Path(temporary) / "Python"
        stdlib = prefix / "Lib"
        hostile = prefix / "share" / "hostile"
        site_packages = stdlib / "site-packages"
        for directory in (stdlib, hostile, site_packages):
            directory.mkdir(parents=True)
        original = list(sys.path)
        previous_prefix = sys.base_prefix
        previous_stdlib = getattr(sys, "_stdlib_dir", None)
        try:
            sys.path[:] = [str(stdlib), str(stdlib / "encodings"), str(hostile), str(site_packages)]
            sys.base_prefix = str(prefix)
            sys._stdlib_dir = str(stdlib)
            trusted = slate._trusted_standard_library_paths()
        finally:
            sys.path[:] = original
            sys.base_prefix = previous_prefix
            if previous_stdlib is None:
                del sys._stdlib_dir
            else:
                sys._stdlib_dir = previous_stdlib
    normalized = [os.path.normcase(os.path.realpath(path)) for path in trusted]
    if os.path.normcase(os.path.realpath(hostile)) in normalized:
        raise RuntimeError("interpreter-prefix sibling was admitted as a standard-library path")
    if os.path.normcase(os.path.realpath(stdlib)) not in normalized:
        raise RuntimeError("actual standard-library root was removed from the isolated bootstrap path")
    print("PASS environment startup: only interpreter standard-library roots survive bootstrap isolation")


def run() -> None:
    _test_task_scoped_tools()
    _test_environment_validation_scope()
    _test_tool_location()
    _test_version_gates()
    _test_ambient_variables()
    _test_targets_and_python_identity()
    _test_bootstrap_path_allowlist()


if __name__ == "__main__":
    run()
