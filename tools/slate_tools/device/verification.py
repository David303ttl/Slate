# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Artifact-scoped software verification receipts."""

from slate_tools.build import production
from slate_tools.common.files import canonical_json_bytes, read_json, sha256_bytes, sha256_file, write_json
from slate_tools.common.paths import LOCK_PATH, ROOT
from slate_tools.images import artifacts, application_image

RECEIPT_DIRECTORY = ROOT / "build" / "verification"
PROFILE_TASKS = {
    "normal": "verify",
    "timing": "verify-timing",
    "bootloader": "verify",
    "wavetable": "verify-assets",
    "preset-bank": "verify-assets",
    "capture": "verify-capture",
    "editor": "verify-editor",
}


def _require_profile(profile):
    if profile not in PROFILE_TASKS:
        raise ValueError(f"unknown verification profile {profile!r}; expected one of {', '.join(PROFILE_TASKS)}")


def _toolchain_identity():
    return sha256_file(LOCK_PATH)


def _file_artifact(path):
    if not path.is_file():
        raise RuntimeError(f"verified artifact is missing: {path.relative_to(ROOT)}")
    return {"sha256": sha256_file(path), "size_bytes": path.stat().st_size}


def _directory_artifact(path):
    if not path.is_dir():
        raise RuntimeError(f"verified artifact is missing: {path.relative_to(ROOT)}")
    files = []
    for item in sorted((entry for entry in path.rglob("*") if entry.is_file()),
                       key=lambda entry: entry.relative_to(path).as_posix()):
        files.append({"path": item.relative_to(path).as_posix(), **_file_artifact(item)})
    if not files:
        raise RuntimeError(f"verified artifact directory is empty: {path.relative_to(ROOT)}")
    return {"sha256": sha256_bytes(canonical_json_bytes(files)),
            "size_bytes": sum(item["size_bytes"] for item in files)}


def _firmware_artifacts(profile):
    timing = profile == "timing"
    owner = "bootloader" if profile == "bootloader" else "application"
    expected_profile = "timing" if timing else "normal"
    source_identity = production.image_source_identity(owner, timing=timing).hex()
    path = artifacts.programming_path(owner, timing=timing)
    inspection = artifacts.inspection(owner, timing=timing)
    artifact = _file_artifact(path)
    if (not isinstance(inspection, dict) or inspection.get("image") != owner
            or inspection.get("source_identity_sha256") != source_identity
            or inspection.get("profile") != expected_profile):
        raise RuntimeError(f"{profile} image source/profile is stale; rebuild and run {PROFILE_TASKS[profile]}")
    if inspection.get("published_sha256", {}).get(path.name) != artifact["sha256"]:
        raise RuntimeError(f"{profile} image differs from its inspection: {path.relative_to(ROOT)}")
    build_identity = inspection.get("build_identity_sha256")
    if not isinstance(build_identity, str):
        raise RuntimeError(f"{profile} image inspection has no current build identity")
    if owner == "application":
        package = inspection.get("developer_image")
        if (not isinstance(package, dict)
                or package.get("source_identity_sha256") != source_identity
                or package.get("build_identity_sha256") != build_identity):
            raise RuntimeError(f"{profile} application inspection has no matching package identity")
        admitted = application_image.verify(path.read_bytes(), production._layout())
        if (admitted["source_identity_sha256"] != source_identity
                or admitted["build_identity_sha256"] != build_identity):
            raise RuntimeError(f"{profile} application identity differs from its inspection")
    return {path.relative_to(ROOT).as_posix(): artifact}, source_identity, build_identity


def _wavetable_artifacts():
    from slate_tools.images import official_banks
    return {path.relative_to(ROOT).as_posix(): _file_artifact(path)
            for path in official_banks.catalog().wave_paths.values()}


def _preset_bank_evidence():
    from slate_tools.images import official_banks, wavetable_author
    official = official_banks.catalog()
    inputs = [official_banks.CATALOG, official.pattern_source,
              *(entry.source for entry in official.programs.values())]
    if official.wave_paths:
        inputs.append(wavetable_author.FACTORY)
    outputs = [*official_banks.record_paths(official), *official.wave_paths.values()]
    return {
        "artifacts": {path.relative_to(ROOT).as_posix(): _file_artifact(path) for path in outputs},
        "inputs": {path.relative_to(ROOT).as_posix(): _file_artifact(path) for path in inputs},
    }


PLUGIN_BUNDLES = {"capture": "distr/Slate Capture.vst3", "editor": "distr/Slate Editor.vst3"}


def _plugin_artifacts(profile):
    path = ROOT / PLUGIN_BUNDLES[profile]
    return {path.relative_to(ROOT).as_posix(): _directory_artifact(path)}


def verification_receipt(profile="normal"):
    _require_profile(profile)
    receipt = {
        "profile": profile,
        "task": PROFILE_TASKS[profile],
        "artifacts": {},
        "toolchain_lock_sha256": _toolchain_identity(),
    }
    if profile in ("normal", "timing", "bootloader"):
        artifact_map, source_identity, build_identity = _firmware_artifacts(profile)
        receipt.update(artifacts=artifact_map,
                       source_identity_sha256=source_identity,
                       build_identity_sha256=build_identity)
    elif profile == "wavetable":
        receipt["artifacts"] = _wavetable_artifacts()
    elif profile == "preset-bank":
        receipt.update(_preset_bank_evidence())
    else:
        receipt["artifacts"] = _plugin_artifacts(profile)
    return receipt


def receipt_path(profile="normal"):
    _require_profile(profile)
    return RECEIPT_DIRECTORY / f"{profile}.json"


def record_verification(profile="normal"):
    receipt = verification_receipt(profile)
    RECEIPT_DIRECTORY.mkdir(parents=True, exist_ok=True)
    write_json(receipt_path(profile), receipt)
    return receipt


def require_verification(profile="normal"):
    _require_profile(profile)
    path = receipt_path(profile)
    if not path.is_file():
        raise RuntimeError(f"no {profile} software verification receipt; run python tools/slate.py {PROFILE_TASKS[profile]}")
    if read_json(path) != verification_receipt(profile):
        raise RuntimeError(f"{profile} artifact, source, build, or toolchain changed since verification; "
                           f"rerun python tools/slate.py {PROFILE_TASKS[profile]}")
