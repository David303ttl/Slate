# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Selected artifact and toolchain boundaries for software receipts."""

import json
from pathlib import Path
import tempfile
from unittest.mock import patch

from slate_tools.build import production
from slate_tools.common.files import read_json, sha256_bytes, sha256_file, write_json
from slate_tools.device import verification
from slate_tools.images import application_image, artifacts, official_banks, wavetable_author


def _write_image(root, owner, *, timing, source, build):
    label = artifacts.IMAGE_LABELS[owner]
    directory = root / "distr" / ("firmware" if owner == "application" else "bootloader")
    if timing:
        directory /= "timing"
    path = directory / f"{label}_v0.01.bin"
    path.parent.mkdir(parents=True, exist_ok=True)
    profile = "timing" if timing else "normal"
    data = f"{owner}-{profile}".encode("ascii")
    path.write_bytes(data)
    report = {
        "image": owner,
        "profile": profile,
        "source_identity_sha256": source,
        "build_identity_sha256": build,
        "published_sha256": {path.name: sha256_bytes(data)},
    }
    if owner == "application":
        report["developer_image"] = {
            "source_identity_sha256": source,
            "build_identity_sha256": build,
        }
    write_json(path.parent / "inspection.json", report)
    return path, report


def _reject(action, message):
    try:
        action()
    except (OSError, ValueError, RuntimeError) as error:
        if message not in str(error):
            raise AssertionError(f"expected {message!r}, got {error!r}") from error
        return
    raise AssertionError(f"accepted invalid verification state: {message}")


def run():
    checks = 0
    with tempfile.TemporaryDirectory(prefix="slate-verification-") as temporary:
        root = Path(temporary)
        versions = root / "image-versions.json"
        versions.write_text(json.dumps({"application": "0.01", "bootloader": "0.01"}), encoding="utf-8")
        identities = {
            ("application", False): ("a1" * 32, "a2" * 32),
            ("bootloader", False): ("b1" * 32, "b2" * 32),
            ("application", True): ("c1" * 32, "c2" * 32),
        }
        app_normal, _ = _write_image(root, "application", timing=False,
                                      source=identities[("application", False)][0],
                                      build=identities[("application", False)][1])
        bootloader, _ = _write_image(root, "bootloader", timing=False,
                                     source=identities[("bootloader", False)][0],
                                     build=identities[("bootloader", False)][1])
        app_timing, _ = _write_image(root, "application", timing=True,
                                    source=identities[("application", True)][0],
                                    build=identities[("application", True)][1])
        admitted = {
            b"application-normal": dict(source_identity_sha256=identities[("application", False)][0],
                                         build_identity_sha256=identities[("application", False)][1]),
            b"application-timing": dict(source_identity_sha256=identities[("application", True)][0],
                                         build_identity_sha256=identities[("application", True)][1]),
        }
        bank_package = root / "banks"
        projects = bank_package / "SLATE/PROJ"
        bank, fm_bank, fm_expansion = (projects / f"P000/G00/B00{i}/PROGRAM.SLT" for i in range(3))
        project_file = projects / "P000/PROJECT.SLT"
        bank_names = tuple(projects / f"P000/G00/B00{i}/BANK.SLT" for i in range(3))
        wave = bank_package / "SLATE/WAVES/W000.BIN"
        waves = root / "definitions/wavetables/factory.json"
        catalog = root / "definitions/presets/official_banks.json"
        capture_file = root / "distr/Slate Capture.vst3/Contents/Resources/SlateCapture.vst3"
        for path, data in ((wave, b"factory wavetable bank"), (bank, b"factory preset bank"), (fm_bank, b"FM bank"),
                           (fm_expansion, b"FM expansion"), (capture_file, b"capture artifact"),
                           (project_file, b"project"), (waves, b'{"banks": [{"number": 0}]}'),
                           *((name, b"bank name") for name in bank_names)):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        catalog.parent.mkdir(parents=True)
        write_json(catalog.with_name('patterns.json'), {'acid': {}, 'linear': {}, 'banks': []})
        write_json(catalog, {"project": 0, "patterns": "patterns.json",
                             "programs": [dict(bank=i, title=f"Bank {i}", source=f"bank{i}.json",
                                               wavetables=i == 0) for i in range(3)]})
        for i in range(3):
            write_json(catalog.with_name(f"bank{i}.json"), {})

        def source_identity(owner, *, timing=False):
            return bytes.fromhex(identities[(owner, timing)][0])

        def verify_application(data, _layout):
            return admitted[data]

        toolchain_identity = ["qualified-a"]
        with patch.object(verification, "ROOT", root), \
                patch.object(official_banks, "CATALOG", catalog), \
                patch.object(official_banks, "BANK_DIRECTORY", bank_package / "SLATE"), \
                patch.object(verification, "RECEIPT_DIRECTORY", root / "build/verification"), \
                patch.object(verification, "_toolchain_identity",
                             side_effect=lambda: toolchain_identity[0]), \
                patch.object(production, "image_source_identity", side_effect=source_identity), \
                patch.object(production, "_layout", return_value={}), \
                patch.object(application_image, "verify", side_effect=verify_application), \
                patch.object(artifacts, "IMAGE_DIRECTORIES", {
                    "application": root / "distr/firmware", "bootloader": root / "distr/bootloader"}), \
                patch.object(artifacts, "VERSION_DEFINITION", versions), \
                patch.object(wavetable_author, "FACTORY", waves):
            normal = verification.verification_receipt("normal")
            assert set(normal) == {"profile", "task", "artifacts", "source_identity_sha256",
                                  "build_identity_sha256", "toolchain_lock_sha256"}
            assert normal["task"] == "verify"
            assert normal["source_identity_sha256"] == identities[("application", False)][0]
            assert normal["build_identity_sha256"] == identities[("application", False)][1]
            assert normal["artifacts"] == {"distr/firmware/slate_firmware_v0.01.bin": {
                "sha256": sha256_file(app_normal), "size_bytes": app_normal.stat().st_size}}
            checks += 1

            aggregate = root / "build/firmware/inspection.json"
            aggregate.parent.mkdir(parents=True)
            baseline = verification.verification_receipt("normal")
            aggregate.write_text("not valid JSON", encoding="utf-8")
            assert verification.verification_receipt("normal") == baseline
            aggregate.unlink()
            assert verification.verification_receipt("normal") == baseline
            checks += 2

            for sibling in (bootloader, app_timing, wave, bank, capture_file):
                original = sibling.read_bytes()
                sibling.write_bytes(original + b" changed")
                assert verification.verification_receipt("normal") == baseline, sibling
                sibling.write_bytes(original)
                checks += 1
            for sibling_inspection in (bootloader.parent / "inspection.json",
                                       app_timing.parent / "inspection.json"):
                original = read_json(sibling_inspection)
                changed = dict(original, source_identity_sha256="ff" * 32)
                write_json(sibling_inspection, changed)
                assert verification.verification_receipt("normal") == baseline, sibling_inspection
                write_json(sibling_inspection, original)
                checks += 1

            bootloader_receipt = verification.verification_receipt("bootloader")
            timing_receipt = verification.verification_receipt("timing")
            original_app = app_normal.read_bytes()
            app_normal.write_bytes(original_app + b" changed")
            assert verification.verification_receipt("bootloader") == bootloader_receipt
            assert verification.verification_receipt("timing") == timing_receipt
            _reject(lambda: verification.verification_receipt("normal"), "differs from its inspection")
            app_normal.write_bytes(original_app)
            checks += 3

            verification.record_verification("normal")
            app_normal.write_bytes(original_app + b" changed")
            _reject(lambda: verification.require_verification("normal"), "differs from its inspection")
            app_normal.write_bytes(original_app)
            checks += 1

            verification.record_verification("normal")
            toolchain_identity[0] = "qualified-b"
            _reject(lambda: verification.require_verification("normal"), "changed since verification")
            toolchain_identity[0] = "qualified-a"
            checks += 1

            selected_identity = identities[("application", False)]
            identities[("application", False)] = ("d1" * 32, selected_identity[1])
            _reject(lambda: verification.verification_receipt("normal"), "source/profile is stale")
            identities[("application", False)] = selected_identity
            checks += 1

            wavetable = verification.verification_receipt("wavetable")
            preset_bank = verification.verification_receipt("preset-bank")
            assert set(preset_bank["artifacts"]) == {
                path.relative_to(root).as_posix()
                for path in (bank, fm_bank, fm_expansion, project_file, wave, *bank_names)}
            verification.record_verification("preset-bank")
            fm_expansion.write_bytes(b"edited FM bank")
            _reject(lambda: verification.require_verification("preset-bank"), "changed since verification")
            fm_expansion.unlink()
            _reject(lambda: verification.require_verification("preset-bank"), "missing")
            fm_expansion.write_bytes(b"FM expansion")
            write_json(catalog.with_name("bank2.json"), {"changed": True})
            _reject(lambda: verification.require_verification("preset-bank"), "changed since verification")
            write_json(catalog.with_name("bank2.json"), {})
            checks += 3
            original_bank = bank.read_bytes()
            bank.write_bytes(b"changed preset")
            assert verification.verification_receipt("wavetable") == wavetable
            bank.write_bytes(original_bank)
            wave.write_bytes(b"changed bank")
            _reject(lambda: verification.require_verification("preset-bank"), "changed since verification")
            checks += 2

            capture = verification.verification_receipt("capture")
            capture_artifact = capture["artifacts"]["distr/Slate Capture.vst3"]
            assert set(capture_artifact) == {"sha256", "size_bytes"}
            verification.record_verification("capture")
            capture_file.write_bytes(capture_file.read_bytes() + b" changed")
            _reject(lambda: verification.require_verification("capture"), "changed since verification")
            checks += 2

    print(f"PASS verification receipts: {checks} selected artifact and toolchain boundary checks")
    return checks
