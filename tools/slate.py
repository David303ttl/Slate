# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Public command line for local Slate development tasks."""

import os
from pathlib import Path
import sys


def _trusted_standard_library_paths() -> list[str]:
    raw_stdlib = getattr(sys, "_stdlib_dir", None)
    if raw_stdlib:
        stdlib_root = os.path.normcase(os.path.realpath(raw_stdlib))
    elif os.name == "nt":
        stdlib_root = os.path.normcase(os.path.realpath(os.path.join(sys.base_prefix, "Lib")))
    else:
        version = f"python{sys.version_info.major}.{sys.version_info.minor}"
        stdlib_root = os.path.normcase(os.path.realpath(os.path.join(sys.base_prefix, "lib", version)))
    allowed_roots = {stdlib_root}
    if os.name == "nt":
        allowed_roots.add(os.path.normcase(os.path.realpath(os.path.join(sys.base_prefix, "DLLs"))))
        zip_name = f"python{sys.version_info.major}{sys.version_info.minor}.zip"
        zip_path = os.path.join(sys.base_prefix, zip_name)
        if os.path.isfile(zip_path):
            allowed_roots.add(os.path.normcase(os.path.realpath(zip_path)))
    trusted = []
    for candidate in sys.path:
        if not candidate:
            continue
        resolved = os.path.normcase(os.path.realpath(candidate))
        try:
            common = os.path.commonpath((stdlib_root, resolved))
        except ValueError:
            common = ""
        within_standard_library = common == stdlib_root
        within_dlls_or_zip = any(resolved == root for root in allowed_roots if root != stdlib_root)
        if (not within_standard_library and not within_dlls_or_zip
                or "site-packages" in resolved or "dist-packages" in resolved):
            continue
        if resolved not in trusted:
            trusted.append(resolved)
    return trusted


def _restart_isolated() -> None:
    """Restart imports without Python environment variables or site packages."""
    if sys.flags.isolated:
        return
    executable = sys.executable
    script = os.path.abspath(__file__)
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith("PYTHON")}
    arguments = [executable, "-I", "-S", script, *sys.argv[1:]]
    if os.name == "nt":
        sys.path[:] = _trusted_standard_library_paths()
        from subprocess import run
        result = run(arguments, env=environment, check=False)
        raise SystemExit(result.returncode)
    os.execve(executable, arguments, environment)


if __name__ == "__main__":
    _restart_isolated()

import argparse

TOOLS_DIRECTORY = os.path.dirname(os.path.abspath(__file__))
if TOOLS_DIRECTORY not in sys.path:
    sys.path.insert(0, TOOLS_DIRECTORY)

from slate_tools.command_contract import (  # noqa: E402
    ALL_TASKS, parser, validate_arguments,
)
from slate_tools.environment import pinned_python, validate_environment  # noqa: E402

TASKS = ALL_TASKS


def _dispatch(arguments: argparse.Namespace) -> int:
    from slate_tools.contract import dispatch
    return dispatch(arguments)


def main(argv: list[str] | None = None) -> int:
    arguments = parser(__doc__, public=True).parse_args(argv)
    task = arguments.task
    try:
        validate_arguments(arguments)
        validate_environment(task=task)
        return _dispatch(arguments)
    except (OSError, ValueError, RuntimeError) as error:
        print(f"FAIL tools/slate.py [{task}]: {error}", file=sys.stderr)
        return 1


def _delegate_to_pinned_python() -> int | None:
    """Re-run under the pinned interpreter when another Python started the command."""
    try:
        python = pinned_python()
    except RuntimeError:
        return None
    if python is None or python == Path(sys.executable).resolve():
        return None
    from subprocess import run
    return run([str(python), "-I", "-S", os.path.abspath(__file__), *sys.argv[1:]], check=False).returncode


if __name__ == "__main__":
    delegated = _delegate_to_pinned_python()
    if delegated is not None:
        raise SystemExit(delegated)
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stderr.reconfigure(encoding="utf-8")
    raise SystemExit(main())
