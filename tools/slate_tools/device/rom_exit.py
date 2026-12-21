# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Evidence-bound ROM DFU exit through the installed Slate bootloader."""

import re

from slate_tools.command_contract import TASK_FLASH_APPLICATION
from slate_tools.common.files import read_json, sha256_bytes
from slate_tools.device import developer_flash as flash, transaction_ledger

SESSION_NAME = re.compile(r"[0-9]{8}T[0-9]{6}Z-[0-9a-f]{32}")


def flash_session(root, name, layout):
    """Validate a successful application flash record and all retained readbacks."""
    if not name or SESSION_NAME.fullmatch(name) is None:
        raise ValueError("an explicit application flash session name is required")
    directory = (root / name).resolve()
    if directory.parent != root.resolve():
        raise ValueError("application flash session must stay under build/hardware")
    record = read_json(directory / "execution.json")
    if (not record.get("success") or record.get("exit_code") != 0
            or record.get("task") != TASK_FLASH_APPLICATION
            or record.get("layout_identity_sha256") != layout["layout_identity_sha256"]):
        raise ValueError("application flash session does not match this layout")

    image = (directory / "programmed-image.bin").read_bytes()
    readback = (directory / "programmed-readback.bin").read_bytes()
    plan = flash.plan(layout, "application", image)
    result = record.get("result", {})
    if (record.get("plan") != plan or readback != image
            or result.get("readback_sha256") != sha256_bytes(image)):
        raise ValueError("application flash session image or readback evidence differs")

    flash_geometry = layout["flash"]
    snapshot = (directory / "flash-before.bin").read_bytes()
    expected_snapshot_bytes = (flash_geometry["end_address_exclusive"]
                               - flash_geometry["base_address"])
    if (len(snapshot) != expected_snapshot_bytes
            or sha256_bytes(snapshot) != result.get("flash_before_sha256")):
        raise ValueError("application flash session pre-write Flash snapshot differs")

    expected_owner_hashes = result.get("untouched_owner_sha256", {})
    owner_hashes = {}
    expected_owners = {row["name"] for row in layout["regions"] if row["name"] != "application"}
    if set(expected_owner_hashes) != expected_owners:
        raise ValueError("application flash session lacks complete owner-preservation evidence")
    for allocation in layout["regions"]:
        owner = allocation["name"]
        if owner == "application":
            continue
        data = (directory / f"{owner}-readback.bin").read_bytes()
        if len(data) != allocation["size_bytes"] or sha256_bytes(data) != expected_owner_hashes[owner]:
            raise ValueError(f"application flash session {owner} evidence differs")
        if owner == "bootloader":
            flash.plan(layout, "bootloader", data)
        owner_hashes[owner] = expected_owner_hashes[owner]
    return exit_evidence(plan, image, owner_hashes, session=name)


def exit_evidence(plan, image, owner_hashes, *, session=None):
    """Evidence that ROM exit rechecks: the admitted plan, its image and preserved owner hashes."""
    return dict(session=session, plan=plan, image=image, owner_hashes=owner_hashes)


def execute(dfu, layout, evidence, save):
    """Recheck all Flash owners, then leave ROM through the generated bootloader base."""
    plan = evidence["plan"]
    application = dfu.read(plan["start_address"], plan["size_bytes"])
    save("application-readback.bin", application)
    if application != evidence["image"]:
        raise RuntimeError("application differs from the verified flash session")

    observed_owner_hashes = {}
    for allocation in layout["regions"]:
        owner = allocation["name"]
        if owner == "application":
            continue
        data = dfu.read(allocation["start_address"], allocation["size_bytes"])
        save(f"{owner}-readback.bin", data)
        digest = sha256_bytes(data)
        if digest != evidence["owner_hashes"][owner]:
            raise RuntimeError(f"{owner} differs from the verified flash session")
        observed_owner_hashes[owner] = digest

    bootloader = flash.region(layout, "bootloader")
    manifest_state = dfu.leave(bootloader["start_address"])
    transaction_ledger.forget()
    return dict(application_sha256=sha256_bytes(application),
                owner_sha256=observed_owner_hashes,
                bootloader_start_address=bootloader["start_address"],
                dfu_manifest_state=manifest_state)
