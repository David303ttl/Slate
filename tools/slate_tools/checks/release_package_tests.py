# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Verification, layout and failure-mode checks for release archive packaging."""

from __future__ import annotations

import contextlib
import io
import json
import os
from pathlib import Path
import tarfile
import tempfile
from unittest.mock import patch
import zipfile

from slate_tools.build import manager_package, release_package
from slate_tools.common.files import sha256_bytes, sha256_file
from slate_tools.device import verification
from slate_tools.guide import render
from slate_tools.images import artifacts, official_banks


def _reject(action, fragment: str) -> None:
    try:
        action()
    except (OSError, ValueError, RuntimeError) as error:
        if fragment not in str(error):
            raise AssertionError(f"expected {fragment!r}, got {error!r}") from error
        return
    raise AssertionError(f"release packaging accepted invalid state: {fragment}")


def _archive_members(path: Path) -> set[str]:
    if path.suffix == ".zip":
        with zipfile.ZipFile(path) as archive:
            return set(archive.namelist())
    with tarfile.open(path, "r:gz") as archive:
        return {member.name for member in archive.getmembers() if member.isfile()}


def run() -> None:
    checks = 0
    with tempfile.TemporaryDirectory(prefix="slate-release-pack-") as temporary:
        root = Path(temporary)
        distr = root / "distr"
        (root / "LICENSE").write_text("GPL-3.0-only\n", encoding="utf-8")

        versions = root / "definitions/build/image_versions.json"
        versions.parent.mkdir(parents=True, exist_ok=True)
        versions.write_text(json.dumps({"bootloader": "0.1", "application": "0.1"}), encoding="utf-8")

        guide_meta = root / "docs/user/guide.json"
        guide_meta.parent.mkdir(parents=True, exist_ok=True)
        guide_payload = {
            "title": "Slate",
            "subtitle": "Quickstart Guide",
            "version": "0.1.1",
            "downloads": [{"label": "Firmware", "url": "https://example.com/v0.1.1"}],
            "legal": "GPL-3.0-only",
        }
        guide_meta.write_text(json.dumps(guide_payload), encoding="utf-8")

        docs_dir = distr / "docs"
        docs_dir.mkdir(parents=True, exist_ok=True)
        for spec in render.DOCUMENTS:
            (docs_dir / spec.filename).write_bytes(b"%PDF-1.7\nfixture\n")
        pdf = docs_dir / "Slate-Quickstart.pdf"
        manual_pdf = docs_dir / "Slate-Manual.pdf"

        boot_dir = distr / "bootloader"
        app_dir = distr / "firmware"
        timing_dir = app_dir / "timing"
        for directory in (boot_dir, app_dir, timing_dir):
            directory.mkdir(parents=True, exist_ok=True)
        boot_bin = boot_dir / "slate_bootloader_v0.1.bin"
        app_bin = app_dir / "slate_firmware_v0.1.bin"
        boot_bin.write_bytes(b"bootloader")
        app_bin.write_bytes(b"firmware")
        # Developer diagnostics in distr/ must never enter release archives.
        for diagnostic in (
            boot_dir / "slate_bootloader_v0.1.elf",
            boot_dir / "slate_bootloader_v0.1.map",
            boot_dir / "inspection.json",
            app_dir / "slate_firmware_v0.1.elf",
            app_dir / "slate_firmware_v0.1.map",
            app_dir / "inspection.json",
            timing_dir / "slate_firmware_v0.1.bin",
            timing_dir / "inspection.json",
        ):
            diagnostic.write_bytes(b"diagnostic")

        req = root / "tools/environment/manager-packaging.txt"
        req.parent.mkdir(parents=True, exist_ok=True)
        req.write_text("pyinstaller==6.0\n", encoding="utf-8")
        runtime_def = Path("definitions/build/image_versions.json")

        manager_dir = distr / "manager"
        manager_dir.mkdir(parents=True, exist_ok=True)
        manager_name = "SlateManager.exe" if os.name == "nt" else "SlateManager"
        manager_exe = manager_dir / manager_name
        manager_bytes = b"manager-binary"
        manager_exe.write_bytes(manager_bytes)
        python_notice = manager_dir / "PYTHON-LICENSE.txt"
        pyinstaller_notice = manager_dir / "PYINSTALLER-COPYING.txt"
        python_notice.write_text("PSF", encoding="utf-8")
        pyinstaller_notice.write_text("PyInstaller", encoding="utf-8")
        manager_inspection = {
            "artifact": manager_name,
            "size_bytes": len(manager_bytes),
            "sha256": sha256_bytes(manager_bytes),
            "packaging_requirements_sha256": sha256_file(req),
            "runtime_definitions": {runtime_def.as_posix(): sha256_file(root / runtime_def)},
        }
        (manager_dir / "inspection.json").write_text(json.dumps(manager_inspection), encoding="utf-8")

        capture_dir = distr / "Slate Capture.vst3"
        editor_dir = distr / "Slate Editor.vst3"
        capture_bin = capture_dir / "Contents/Resources/LICENSE"
        editor_bin = editor_dir / "Contents/Resources/LICENSE"
        for path, content in ((capture_bin, b"capture-license"), (editor_bin, b"editor-license")):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)

        bank_dir = root / "banks/SLATE"
        project_file = bank_dir / "PROJ/P000/PROJECT.SLT"
        program_file = bank_dir / "PROJ/P000/G00/B000/PROGRAM.SLT"
        bank_name_file = bank_dir / "PROJ/P000/G00/B000/BANK.SLT"
        wave_file = bank_dir / "WAVES/W000.BIN"
        stray_file = bank_dir / "SCRATCH.TMP"
        for path, content in (
            (project_file, b"project"),
            (program_file, b"program"),
            (bank_name_file, b"bank"),
            (wave_file, b"wave"),
            (stray_file, b"stray"),
        ):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)

        official = official_banks.OfficialCatalog(
            project=0,
            project_path=project_file,
            pattern_source=root / "definitions/presets/patterns.json",
            programs={0: official_banks.OfficialBank(0, root / "definitions/presets/b000.json",
                                                     True, "Init", program_file)},
            wave_paths={0: wave_file},
        )
        record_paths = [project_file, program_file, bank_name_file]
        release_output = distr / "release"
        platform_id = "windows-x86_64" if os.name == "nt" else "linux-x86_64"

        with patch.object(release_package, "ROOT", root), \
                patch.object(release_package, "OUTPUT", release_output), \
                patch.object(release_package.environment, "host_platform", return_value=platform_id), \
                patch.object(verification, "ROOT", root), \
                patch.object(verification, "require_verification") as require_verif, \
                patch.object(artifacts, "VERSION_DEFINITION", versions), \
                patch.object(artifacts, "IMAGE_DIRECTORIES", {"application": app_dir, "bootloader": boot_dir}), \
                patch.object(manager_package, "OUTPUT", manager_dir), \
                patch.object(manager_package, "REQUIREMENTS", req), \
                patch.object(manager_package, "RUNTIME_DEFINITIONS", (runtime_def,)), \
                patch.object(render, "METADATA", guide_meta), \
                patch.object(render, "PDF_OUTPUT", pdf), \
                patch.object(official_banks, "BANK_DIRECTORY", bank_dir), \
                patch.object(official_banks, "catalog", return_value=official), \
                patch.object(official_banks, "record_paths", return_value=record_paths):

            stray_file.unlink()
            with contextlib.redirect_stdout(io.StringIO()):
                platform_archive, factory_archive, checksums = release_package.pack()

            assert [call.args[0] for call in require_verif.call_args_list] == list(
                release_package.REQUIRED_VERIFICATION_PROFILES
            )
            prefix = f"Slate-v0.1.1-{platform_id}"
            expected_platform = {
                f"{prefix}/LICENSE",
                *(f"{prefix}/docs/{spec.filename}" for spec in render.DOCUMENTS),
                f"{prefix}/bootloader/slate_bootloader_v0.1.bin",
                f"{prefix}/firmware/slate_firmware_v0.1.bin",
                f"{prefix}/manager/{manager_name}",
                f"{prefix}/manager/PYTHON-LICENSE.txt",
                f"{prefix}/manager/PYINSTALLER-COPYING.txt",
                f"{prefix}/Slate Capture.vst3/Contents/Resources/LICENSE",
                f"{prefix}/Slate Editor.vst3/Contents/Resources/LICENSE",
            }
            actual_platform = _archive_members(platform_archive)
            assert actual_platform == expected_platform, f"unexpected platform members: {actual_platform}"
            assert not any(
                name.endswith((".elf", ".map", "inspection.json")) or "/timing/" in name or "/SLATE/" in name
                for name in actual_platform
            )
            actual_factory = _archive_members(factory_archive)
            assert actual_factory == {
                "SLATE/PROJ/P000/PROJECT.SLT",
                "SLATE/PROJ/P000/G00/B000/PROGRAM.SLT",
                "SLATE/PROJ/P000/G00/B000/BANK.SLT",
                "SLATE/WAVES/W000.BIN",
            }
            expected_sums = "".join(
                f"{sha256_file(path)}  {path.name}\n"
                for path in sorted((platform_archive, factory_archive), key=lambda p: p.name)
            )
            assert checksums.read_text(encoding="utf-8") == expected_sums
            checks += 1

            # Reject unset guide fields.
            guide_meta.write_text(json.dumps({**guide_payload, "version": ""}), encoding="utf-8")
            _reject(release_package.pack, "unset release fields")
            guide_meta.write_text(json.dumps(guide_payload), encoding="utf-8")
            checks += 1

            # Reject stale Slate Manager executable or changed runtime definitions.
            manager_exe.write_bytes(b"modified-manager")
            _reject(release_package.pack, "Slate Manager package is stale")
            manager_exe.write_bytes(manager_bytes)
            versions.write_text(json.dumps({"bootloader": "0.2", "application": "0.2"}), encoding="utf-8")
            _reject(release_package.pack, "Slate Manager package is stale")
            versions.write_text(json.dumps({"bootloader": "0.1", "application": "0.1"}), encoding="utf-8")
            checks += 2

            # Reject invalid or missing documentation PDF.
            manual_pdf.write_bytes(b"not a pdf")
            _reject(release_package.pack, "invalid user guide PDF")
            manual_pdf.unlink()
            _reject(release_package.pack, "missing user guide PDF")
            checks += 2

            # Reject failed verification receipt.
            require_verif.side_effect = RuntimeError("no normal software verification receipt")
            _reject(release_package.pack, "no normal software verification receipt")
            checks += 1

    print(f"PASS release packaging: {checks} layout, checksum and freshness rejection checks")
