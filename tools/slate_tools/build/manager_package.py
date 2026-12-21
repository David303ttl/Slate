# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Freeze Slate Manager into one standalone executable and publish it under distr/manager."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from slate_tools.common.files import JSON_INDENT_SPACES, sha256_bytes
from slate_tools.common.paths import BUILD, DISTR, ROOT, TOOLS
from slate_tools.manager.runtime import ICON_ICO, RUNTIME_DEFINITIONS, SELF_CHECK_PASSED

REQUIREMENTS = TOOLS / "environment" / "manager-packaging.txt"
WORK = BUILD / "manager-packaging"
ENVIRONMENT = WORK / "environment"
ENVIRONMENT_PYTHON = ENVIRONMENT / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
INSTALLED_MARKER = ENVIRONMENT / "requirements.sha256"
ENTRY = TOOLS / "slate_manager.py"
EXECUTABLE_NAME = "SlateManager"
OUTPUT = DISTR / "manager"
SELF_CHECK_TIMEOUT_SECONDS = 60


def _run(command):
    subprocess.run([str(part) for part in command], check=True, cwd=ROOT,
                   env={key: value for key, value in os.environ.items() if not key.startswith("PYTHON")})


def _packaging_environment():
    """Create or reuse the isolated build environment holding only the hash-pinned wheel set."""
    digest = sha256_bytes(REQUIREMENTS.read_bytes())
    if ENVIRONMENT_PYTHON.is_file() and INSTALLED_MARKER.is_file() and INSTALLED_MARKER.read_text() == digest:
        return digest
    shutil.rmtree(ENVIRONMENT, ignore_errors=True)
    _run([sys.executable, "-I", "-m", "venv", ENVIRONMENT])
    _run([ENVIRONMENT_PYTHON, "-I", "-m", "pip", "install", "--disable-pip-version-check", "--no-input",
          "--require-hashes", "--no-deps", "--only-binary=:all:", "-r", REQUIREMENTS])
    INSTALLED_MARKER.write_text(digest)
    return digest


def _self_check_command(executable: Path, report: Path) -> list[str]:
    command = [str(executable), "--self-check", str(report)]
    if os.name != "nt" and not os.environ.get("DISPLAY") and not os.environ.get("WAYLAND_DISPLAY"):
        xvfb = shutil.which("xvfb-run")
        if xvfb:
            return [xvfb, "-a", *command]
    return command


def _third_party_notices() -> list[tuple[str, Path]]:
    """Collect third-party license notices bundled inside the frozen Slate Manager executable."""
    notices = []
    python_license = Path(sys.base_prefix) / "LICENSE.txt"
    if python_license.is_file():
        notices.append(("PYTHON-LICENSE.txt", python_license))
    pyinstaller_copying = sorted(ENVIRONMENT.glob("**/pyinstaller-*.dist-info/licenses/COPYING.txt"))
    if pyinstaller_copying:
        notices.append(("PYINSTALLER-COPYING.txt", pyinstaller_copying[0]))
    return notices


def package():
    if sys.platform not in ("win32", "linux"):
        raise RuntimeError(f"Slate Manager packaging is unsupported on {sys.platform}")
    missing = [path.as_posix() for path in RUNTIME_DEFINITIONS if not (ROOT / path).is_file()]
    if missing:
        raise RuntimeError("missing Slate Manager runtime definitions: " + ", ".join(missing))
    requirements_digest = _packaging_environment()
    dist = WORK / "dist"
    command = [ENVIRONMENT_PYTHON, "-I", "-m", "PyInstaller", "--noconfirm", "--clean", "--onefile",
               "--name", EXECUTABLE_NAME, "--distpath", dist, "--workpath", WORK / "work",
               "--specpath", WORK, "--paths", TOOLS]
    if os.name == "nt":
        command.extend(["--windowed", "--icon", str(ROOT / ICON_ICO)])
    for path in RUNTIME_DEFINITIONS:
        command += ["--add-data", f"{ROOT / path}{os.pathsep}{path.parent.as_posix()}"]
    _run(command + [ENTRY])
    suffix = ".exe" if os.name == "nt" else ""
    executable = dist / f"{EXECUTABLE_NAME}{suffix}"
    report = WORK / "self-check.txt"
    report.unlink(missing_ok=True)
    check = subprocess.run(_self_check_command(executable, report),
                           timeout=SELF_CHECK_TIMEOUT_SECONDS, cwd=WORK)
    outcome = report.read_text(encoding="utf-8") if report.is_file() else "no self-check report"
    if check.returncode or outcome.strip() != SELF_CHECK_PASSED:
        raise RuntimeError(f"packaged Slate Manager self-check failed ({check.returncode}): {outcome}")
    OUTPUT.mkdir(parents=True, exist_ok=True)
    published = OUTPUT / executable.name
    shutil.copy2(executable, published)
    for notice_name, source in _third_party_notices():
        shutil.copy2(source, OUTPUT / notice_name)
    data = published.read_bytes()
    inspection = dict(artifact=published.name, size_bytes=len(data), sha256=sha256_bytes(data),
                      python=sys.version.split()[0], packaging_requirements_sha256=requirements_digest,
                      runtime_definitions={path.as_posix(): sha256_bytes((ROOT / path).read_bytes())
                                           for path in RUNTIME_DEFINITIONS})
    (OUTPUT / "inspection.json").write_text(json.dumps(inspection, indent=JSON_INDENT_SPACES) + "\n",
                                            encoding="utf-8")
    print(f"PASS Slate Manager: {published.relative_to(ROOT).as_posix()} {len(data):,} bytes, "
          f"SHA-256 {inspection['sha256']}; packaged runtime self-check passed")
    return published
