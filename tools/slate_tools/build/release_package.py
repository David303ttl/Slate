# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Pack verified firmware, desktop tools, user guide PDFs and factory content into distr/release."""

import os
from pathlib import Path
import re
import stat
import tarfile
import tempfile
import zipfile

from slate_tools import environment
from slate_tools.build import manager_package
from slate_tools.common.files import read_json, sha256_file
from slate_tools.common.paths import DISTR, ROOT
from slate_tools.device import verification
from slate_tools.guide import render
from slate_tools.images import artifacts, official_banks

OUTPUT = DISTR / "release"
VERSION_PATTERN = re.compile(r"[0-9]+\.[0-9]+(?:\.[0-9]+)?(?:[-+][0-9A-Za-z.-]+)?")
REQUIRED_VERIFICATION_PROFILES = ("normal", "bootloader", "wavetable", "preset-bank", "capture", "editor")


def _release_version() -> str:
    metadata = read_json(render.METADATA)
    unset = render.unset_fields(metadata)
    if unset:
        raise RuntimeError(f"{render.METADATA.relative_to(ROOT).as_posix()} has unset release fields: {', '.join(unset)}")
    version = str(metadata.get("version", "")).strip()
    if not VERSION_PATTERN.fullmatch(version):
        raise ValueError(f"invalid release version {version!r} in {render.METADATA.relative_to(ROOT).as_posix()}")
    return version


def _require_manager() -> Path:
    suffix = ".exe" if os.name == "nt" else ""
    executable = manager_package.OUTPUT / f"{manager_package.EXECUTABLE_NAME}{suffix}"
    inspection_path = manager_package.OUTPUT / "inspection.json"
    if not executable.is_file() or not inspection_path.is_file():
        raise RuntimeError("missing Slate Manager package; run package-manager")
    inspection = read_json(inspection_path)
    expected_definitions = {
        path.as_posix(): sha256_file(ROOT / path)
        for path in manager_package.RUNTIME_DEFINITIONS
    }
    if (not isinstance(inspection, dict)
            or inspection.get("artifact") != executable.name
            or inspection.get("size_bytes") != executable.stat().st_size
            or inspection.get("sha256") != sha256_file(executable)
            or inspection.get("packaging_requirements_sha256") != sha256_file(manager_package.REQUIREMENTS)
            or inspection.get("runtime_definitions") != expected_definitions):
        raise RuntimeError("Slate Manager package is stale; rerun package-manager")
    return executable


def _require_docs() -> list[Path]:
    docs_dir = render.PDF_OUTPUT.parent
    paths: list[Path] = []
    for spec in render.DOCUMENTS:
        pdf_path = docs_dir / spec.filename
        if not pdf_path.is_file():
            raise RuntimeError(f"missing user guide PDF {spec.filename}; run build-docs")
        with pdf_path.open("rb") as handle:
            header = handle.read(len(render.PDF_SIGNATURE))
        if header != render.PDF_SIGNATURE:
            raise RuntimeError(f"invalid user guide PDF {pdf_path.relative_to(ROOT).as_posix()}; rerun build-docs")
        paths.append(pdf_path)
    return paths


def _bundle_entries(bundle_dir: Path, archive_root: Path) -> list[tuple[Path, Path]]:
    if not bundle_dir.is_dir():
        raise RuntimeError(f"missing VST3 bundle: {bundle_dir.relative_to(ROOT).as_posix()}")
    files = sorted((entry for entry in bundle_dir.rglob("*") if entry.is_file()),
                   key=lambda entry: entry.relative_to(bundle_dir).as_posix())
    if not files:
        raise RuntimeError(f"empty VST3 bundle: {bundle_dir.relative_to(ROOT).as_posix()}")
    return [(item, archive_root / item.relative_to(bundle_dir)) for item in files]


def _factory_entries(archive_root: Path) -> list[tuple[Path, Path]]:
    official = official_banks.catalog()
    official_banks._check_inventory(official, generate=False)
    paths = [*official_banks.record_paths(official), *official.wave_paths.values()]
    return [(path, archive_root / path.relative_to(official_banks.BANK_DIRECTORY))
            for path in sorted(paths, key=lambda entry: entry.relative_to(official_banks.BANK_DIRECTORY).as_posix())]


def _write_atomic(target: Path, writer) -> Path:
    target.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temp_name = tempfile.mkstemp(prefix=f".{target.name}.", suffix=".tmp", dir=target.parent)
    os.close(descriptor)
    temp_path = Path(temp_name)
    try:
        writer(temp_path)
        os.replace(temp_path, target)
    except Exception:
        temp_path.unlink(missing_ok=True)
        raise
    return target


def _write_zip(target: Path, entries: list[tuple[Path, Path]]) -> Path:
    ordered = sorted(entries, key=lambda pair: pair[1].as_posix())

    def write(path: Path) -> None:
        with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for source, arc_path in ordered:
                info = zipfile.ZipInfo.from_file(source, arcname=arc_path.as_posix())
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = (stat.S_IMODE(source.stat().st_mode) & 0xFFFF) << 16
                archive.writestr(info, source.read_bytes())

    return _write_atomic(target, write)


def _write_tar_gz(target: Path, entries: list[tuple[Path, Path]]) -> Path:
    ordered = sorted(entries, key=lambda pair: pair[1].as_posix())

    def write(path: Path) -> None:
        with tarfile.open(path, "w:gz") as archive:
            for source, arc_path in ordered:
                archive.add(source, arcname=arc_path.as_posix(), recursive=False)

    return _write_atomic(target, write)


def pack() -> tuple[Path, Path, Path]:
    """Validate verified build outputs and pack the platform and factory release archives."""
    version = _release_version()
    for profile in REQUIRED_VERIFICATION_PROFILES:
        verification.require_verification(profile)
    platform_id = environment.host_platform()
    license_path = ROOT / "LICENSE"
    if not license_path.is_file():
        raise RuntimeError("missing repository LICENSE file")
    bootloader = artifacts.programming_path("bootloader")
    application = artifacts.programming_path("application")
    manager = _require_manager()
    docs = _require_docs()
    capture_dir = ROOT / verification.PLUGIN_BUNDLES["capture"]
    editor_dir = ROOT / verification.PLUGIN_BUNDLES["editor"]

    prefix = Path(f"Slate-v{version}-{platform_id}")
    manager_notices = [
        (path, prefix / "manager" / path.name)
        for name in ("PYTHON-LICENSE.txt", "PYINSTALLER-COPYING.txt")
        if (path := manager.parent / name).is_file()
    ]
    platform_entries = [
        (license_path, prefix / "LICENSE"),
        *((doc, prefix / "docs" / doc.name) for doc in docs),
        (bootloader, prefix / "bootloader" / bootloader.name),
        (application, prefix / "firmware" / application.name),
        (manager, prefix / "manager" / manager.name),
        *manager_notices,
        *_bundle_entries(capture_dir, prefix / capture_dir.name),
        *_bundle_entries(editor_dir, prefix / editor_dir.name),
    ]
    factory_entries = _factory_entries(Path("SLATE"))

    archive_suffix = ".zip" if os.name == "nt" else ".tar.gz"
    platform_archive = OUTPUT / f"Slate-v{version}-{platform_id}{archive_suffix}"
    factory_archive = OUTPUT / f"Slate-v{version}-factory-content.zip"
    checksums_file = OUTPUT / f"SHA256SUMS-{platform_id}.txt"

    if os.name == "nt":
        _write_zip(platform_archive, platform_entries)
    else:
        _write_tar_gz(platform_archive, platform_entries)
    _write_zip(factory_archive, factory_entries)

    checksum_lines = [
        f"{sha256_file(path)}  {path.name}\n"
        for path in sorted((platform_archive, factory_archive), key=lambda item: item.name)
    ]
    _write_atomic(checksums_file, lambda path: path.write_bytes("".join(checksum_lines).encode("utf-8")))

    for path in (platform_archive, factory_archive):
        print(f"PASS release archive: {path.relative_to(ROOT).as_posix()} "
              f"{path.stat().st_size:,} bytes, SHA-256 {sha256_file(path)}")
    print(f"PASS release checksums: {checksums_file.relative_to(ROOT).as_posix()}")
    return platform_archive, factory_archive, checksums_file
