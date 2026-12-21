# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Regression checks for pinned package download, verification and extraction."""

from __future__ import annotations

import hashlib
import io
from pathlib import Path
import tarfile
import tempfile
from unittest.mock import patch
import zipfile

from slate_tools import setup_toolchain


def _expect_failure(operation, fragments: tuple[str, ...]) -> None:
    try:
        operation()
    except (OSError, ValueError, RuntimeError) as error:
        if any(fragment not in str(error) for fragment in fragments):
            raise RuntimeError(f"unexpected rejection message: {error}") from error
        return
    raise RuntimeError("invalid package was accepted")


def _write_zip(path: Path, members: dict[str, bytes]) -> str:
    with zipfile.ZipFile(path, "w") as bundle:
        for name, data in members.items():
            bundle.writestr(name, data)
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _write_tar(path: Path, mode: str, members: dict[str, bytes], links: dict[str, str] | None = None) -> str:
    links = links or {}
    with tarfile.open(path, mode) as bundle:
        for name, data in members.items():
            info = tarfile.TarInfo(name)
            info.size = len(data)
            info.mode = 0o755
            bundle.addfile(info, io.BytesIO(data))
        for name, target in links.items():
            info = tarfile.TarInfo(name)
            info.type = tarfile.LNKTYPE
            info.linkname = target
            bundle.addfile(info)
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _package(identifier: str, archive: Path, digest: str, destination: str, strip: int) -> dict:
    return {"id": identifier, "url": archive.as_uri(), "sha256": digest,
            "destination": destination, "stripComponents": strip}


def _test_extraction_and_markers() -> None:
    with tempfile.TemporaryDirectory(prefix="slate setup é ") as temporary:
        base = Path(temporary)
        root = base / "toolchain"
        zip_path = base / "tool.zip"
        zip_digest = _write_zip(zip_path, {"top/bin/tool.exe": b"zip", "top/readme.txt": b"r"})
        tar_path = base / "lib.pkg.tar.zst"
        tar_digest = _write_tar(tar_path, "w:zst", {".PKGINFO": b"meta", "ucrt64/bin/lib.dll": b"tar"},
                                {"ucrt64/bin/alias.dll": "ucrt64/bin/lib.dll"})
        xz_path = base / "arm.tar.xz"
        xz_digest = _write_tar(xz_path, "w:xz", {"arm-14/bin/arm-none-eabi-gcc": b"arm-elf"})
        gz_path = base / "cmake.tar.gz"
        gz_digest = _write_tar(gz_path, "w:gz", {"cmake-4/bin/cmake": b"cmake-bin"})
        archive_package = _package("tool", zip_path, zip_digest, "tool", 1)
        overlay_package = _package("lib", tar_path, tar_digest, ".", 0)
        xz_package = _package("arm", xz_path, xz_digest, "arm", 1)
        gz_package = _package("cmake", gz_path, gz_digest, "cmake", 1)

        setup_toolchain._install(archive_package, root)
        setup_toolchain._install(overlay_package, root)
        setup_toolchain._install(xz_package, root)
        setup_toolchain._install(gz_package, root)
        if (root / "tool" / "bin" / "tool.exe").read_bytes() != b"zip":
            raise RuntimeError("stripComponents did not remove the archive's top directory")
        if (root / "ucrt64" / "bin" / "lib.dll").read_bytes() != b"tar" or (root / ".PKGINFO").exists():
            raise RuntimeError("tar.zst extraction did not install payload files only")
        if (root / "ucrt64" / "bin" / "alias.dll").read_bytes() != b"tar":
            raise RuntimeError("a hard link was not installed as a copy of its target")
        if (root / "arm" / "bin" / "arm-none-eabi-gcc").read_bytes() != b"arm-elf":
            raise RuntimeError("tar.xz extraction did not install the expected payload")
        if (root / "cmake" / "bin" / "cmake").read_bytes() != b"cmake-bin":
            raise RuntimeError("tar.gz extraction did not install the expected payload")
        if (root / ".packages" / "tool").read_text(encoding="utf-8").strip() != zip_digest:
            raise RuntimeError("an installed package did not record its SHA-256")

        zip_path.unlink()
        with patch.object(setup_toolchain, "_download", side_effect=AssertionError("downloaded an installed package")):
            setup_toolchain._install(archive_package, root)

        changed = base / "changed.zip"
        changed_digest = _write_zip(changed, {"top/bin/other.exe": b"new"})
        setup_toolchain._install(_package("tool", changed, changed_digest, "tool", 1), root)
        if (root / "tool" / "bin" / "tool.exe").exists() or not (root / "tool" / "bin" / "other.exe").exists():
            raise RuntimeError("a changed package did not replace its destination")
    print("PASS toolchain setup: archives extract with stripped roots; installed packages are skipped; "
          "changed packages replace their destination")


def _test_rejections() -> None:
    with tempfile.TemporaryDirectory(prefix="slate setup rejection ") as temporary:
        base = Path(temporary)
        root = base / "toolchain"
        archive = base / "tool.zip"
        digest = _write_zip(archive, {"top/tool.exe": b"x"})
        wrong = _package("tool", archive, "0" * 64, "tool", 1)
        with patch.object(setup_toolchain, "DOWNLOAD_RETRY_SECONDS", 0):
            _expect_failure(lambda: setup_toolchain._install(wrong, root), ("SHA-256 mismatch",))
        if (root / ".packages" / "tool").exists() or (root / "tool").exists():
            raise RuntimeError("a package with a wrong SHA-256 was installed")
        if any((root / setup_toolchain.CACHE_DIRECTORY).glob("*")):
            raise RuntimeError("a rejected download was left in the cache")

        escaping = base / "escape.zip"
        escaping_digest = _write_zip(escaping, {"top/../../outside.txt": b"x"})
        _expect_failure(lambda: setup_toolchain._install(_package("bad", escaping, escaping_digest, "bad", 1), root),
                        ("escapes its destination",))
        if (base / "outside.txt").exists():
            raise RuntimeError("an archive member escaped the toolchain directory")

        missing = _package("gone", base / "missing.zip", digest, "gone", 0)
        with patch.object(setup_toolchain, "DOWNLOAD_RETRY_SECONDS", 0):
            _expect_failure(lambda: setup_toolchain._install(missing, root), ("cannot download",))
    print("PASS toolchain setup: wrong hashes, escaping members and missing downloads are rejected without installing")


def run() -> None:
    _test_extraction_and_markers()
    _test_rejections()


if __name__ == "__main__":
    run()
