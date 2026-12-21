# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Install the packages pinned in the toolchain lock into the toolchain directory."""

from __future__ import annotations

import hashlib
import os
from pathlib import Path, PurePosixPath
import posixpath
import shutil
import sys
import tarfile
import time
import urllib.error
import urllib.request
import zipfile

from slate_tools import environment

DOWNLOAD_CHUNK_BYTES = 1 << 20
DOWNLOAD_TIMEOUT_SECONDS = 60
DOWNLOAD_ATTEMPTS = 3
DOWNLOAD_RETRY_SECONDS = 5
CACHE_DIRECTORY = ".cache"
MARKER_DIRECTORY = ".packages"
USER_AGENT = "slate-setup"
ZIP_UNIX_MODE_SHIFT = 16
POSIX_PERMISSION_MASK = 0o777
TAR_MODES = {
    ".zst": "r:zst",
    ".xz": "r:xz",
    ".gz": "r:gz",
    ".tgz": "r:gz",
}


def _download(url: str, expected_sha256: str, destination: Path) -> None:
    """Fetch one archive and keep it only when its SHA-256 equals the locked value."""
    destination.parent.mkdir(parents=True, exist_ok=True)
    last_error: Exception | None = None
    for attempt in range(1, DOWNLOAD_ATTEMPTS + 1):
        digest = hashlib.sha256()
        try:
            request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
            with urllib.request.urlopen(request, timeout=DOWNLOAD_TIMEOUT_SECONDS) as response, \
                    destination.open("wb") as output:
                while chunk := response.read(DOWNLOAD_CHUNK_BYTES):
                    digest.update(chunk)
                    output.write(chunk)
        except (OSError, urllib.error.URLError) as error:
            last_error = error
        else:
            if digest.hexdigest() == expected_sha256:
                return
            destination.unlink(missing_ok=True)
            raise RuntimeError(f"SHA-256 mismatch for {url}: expected {expected_sha256}, received {digest.hexdigest()}")
        if attempt < DOWNLOAD_ATTEMPTS:
            time.sleep(DOWNLOAD_RETRY_SECONDS)
    destination.unlink(missing_ok=True)
    raise RuntimeError(f"cannot download {url}: {last_error}")


def _target(name: str, strip: int, destination: Path) -> Path | None:
    parts = PurePosixPath(name).parts[strip:]
    if not parts:
        return None
    if ".." in parts or PurePosixPath(*parts).is_absolute() or ":" in parts[0]:
        raise RuntimeError(f"archive member {name!r} escapes its destination")
    if parts[0].startswith("."):
        return None
    return destination.joinpath(*parts)


def _apply_posix_mode(target: Path, mode: int) -> None:
    if os.name != "nt" and mode:
        os.chmod(target, mode & POSIX_PERMISSION_MASK)


def _extract_zip(archive: Path, strip: int, destination: Path) -> None:
    with zipfile.ZipFile(archive) as bundle:
        for member in bundle.infolist():
            target = _target(member.filename, strip, destination)
            if target is None or member.is_dir():
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            with bundle.open(member) as source, target.open("wb") as output:
                shutil.copyfileobj(source, output)
            unix_mode = (member.external_attr >> ZIP_UNIX_MODE_SHIFT) & POSIX_PERMISSION_MASK
            _apply_posix_mode(target, unix_mode)


def _tar_mode(archive: Path) -> str:
    mode = TAR_MODES.get(archive.suffix.lower())
    if mode is None:
        raise RuntimeError(f"unsupported archive format: {archive.name}")
    return mode


def _extract_tar(archive: Path, strip: int, destination: Path) -> None:
    """Extract regular files and bounded links, preserving POSIX permissions and symlinks."""
    resolved_destination = destination.resolve()
    with tarfile.open(archive, _tar_mode(archive)) as bundle:
        for member in bundle:
            target = _target(member.name, strip, destination)
            if target is None or not (member.isreg() or member.islnk() or member.issym()):
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            if member.isreg():
                source = bundle.extractfile(member)
                if source is None:
                    raise RuntimeError(f"archive member {member.name!r} has no content")
                with source, target.open("wb") as output:
                    shutil.copyfileobj(source, output)
                _apply_posix_mode(target, member.mode)
                continue
            if os.name != "nt" and member.issym():
                link_target = PurePosixPath(member.linkname)
                if link_target.is_absolute():
                    raise RuntimeError(f"archive symlink {member.name!r} uses an absolute target {member.linkname!r}")
                resolved_link = (target.parent / member.linkname).resolve()
                if not resolved_link.is_relative_to(resolved_destination):
                    raise RuntimeError(f"archive symlink {member.name!r} escapes its destination")
                if target.exists() or target.is_symlink():
                    target.unlink()
                os.symlink(member.linkname, target)
                continue
            linked = member.linkname if member.islnk() else str(PurePosixPath(member.name).parent / member.linkname)
            original = _target(posixpath.normpath(linked), strip, destination)
            if original is None or not original.is_file():
                raise RuntimeError(f"archive link {member.name!r} points to missing {member.linkname!r}")
            shutil.copyfile(original, target)
            _apply_posix_mode(target, original.stat().st_mode)


def _install(package: dict, root: Path) -> None:
    identifier, url, digest = package["id"], package["url"], package["sha256"]
    marker = root / MARKER_DIRECTORY / identifier
    if marker.is_file() and marker.read_text(encoding="utf-8").strip() == digest:
        print(f"OK   {identifier}: installed")
        return
    archive = root / CACHE_DIRECTORY / url.rsplit("/", 1)[-1]
    print(f"GET  {identifier}", flush=True)
    _download(url, digest, archive)
    destination = (root / package["destination"]).resolve()
    if destination != root.resolve():
        if Path(sys.executable).resolve().is_relative_to(destination):
            raise RuntimeError(f"{identifier} replaces the running interpreter; start setup with {environment.SETUP_COMMAND}")
        shutil.rmtree(destination, ignore_errors=True)
    destination.mkdir(parents=True, exist_ok=True)
    strip = int(package["stripComponents"])
    (_extract_zip if archive.suffix.lower() == ".zip" else _extract_tar)(archive, strip, destination)
    archive.unlink()
    marker.parent.mkdir(parents=True, exist_ok=True)
    marker.write_text(digest + "\n", encoding="utf-8")
    print(f"OK   {identifier}: installed")


def run() -> None:
    lock = environment.load_lock()
    root = environment.toolchain_root()
    root.mkdir(parents=True, exist_ok=True)
    print(f"Toolchain directory: {root}")
    for package in environment.platform_packages(lock):
        _install(package, root)
    shutil.rmtree(root / CACHE_DIRECTORY, ignore_errors=True)
    environment.validate_environment(lock, task="doctor")
    entry = environment.SETUP_COMMAND.rsplit(" ", 1)[0]
    print(f"Setup complete. Next: {entry} verify")
