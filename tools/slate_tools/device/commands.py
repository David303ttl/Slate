# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Guarded device operations behind the Python command boundary."""

from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
import sys
import uuid
import platform

from slate_tools.build import production
from slate_tools.common.paths import HARDWARE_SESSIONS, ROOT
from slate_tools.command_contract import (
    ARG_HARDWARE_BOOT,
    ARG_SESSION,
    ARG_PROFILE,
    APPLICATION_PROFILES,
    PROFILE_TASKS,
    ARG_WORKER_DIRECTORY,
    DEVICE_PREVIEW_TASKS,
    DEVICE_WRITING_TASKS,
    TASK_DEVICE_INFO,
    TASK_EXIT_ROM_DFU,
    TASK_PREVIEW_BOOTLOADER,
    TASK_READBACK_APPLICATION,
    TASK_SERVICE_BOOTLOADER,
)
from slate_tools.device import developer_flash as flash
from slate_tools.device import verification
from slate_tools.device import rom_dfu, usb_transport
from slate_tools.generation import memory_layout, parameters, maintenance, diagnostics, wavetable_format
from slate_tools.images import artifacts
from slate_tools.common.files import write_json, JSON_INDENT_SPACES

WRITING_TASKS = DEVICE_WRITING_TASKS
PREVIEW_TASKS = DEVICE_PREVIEW_TASKS
SESSION_TIMEOUT_SECONDS = 900
GIT_TIMEOUT_SECONDS = 10
SESSION_TIMESTAMP_FORMAT = "%Y%m%dT%H%M%SZ"
EVIDENCE_DIRECTORY = HARDWARE_SESSIONS


def verification_receipt(profile="normal"):
    return verification.verification_receipt(profile)


def record_verification(profile="normal"):
    return verification.record_verification(profile)


def require_verification(profile="normal"):
    return verification.require_verification(profile)


def _verification_profiles(task, profile=None):
    if task in (TASK_PREVIEW_BOOTLOADER, TASK_SERVICE_BOOTLOADER):
        return ("bootloader",)
    application_profile = "timing" if profile == "timing" else "normal"
    return (application_profile, "bootloader")


def prepare(task, profile=None):
    if profile is not None and (profile not in APPLICATION_PROFILES or task not in PROFILE_TASKS):
        raise ValueError(f"{ARG_PROFILE} requires an application preview, flash or readback task")
    timing = profile == "timing"
    if task == TASK_DEVICE_INFO:
        memory_layout.generate(check=True)
        return production._layout(), None, None
    if task == TASK_EXIT_ROM_DFU:
        memory_layout.generate(check=True)
        return production._layout(), None, None
    memory_layout.generate(check=True)
    diagnostics.generate(check=True)
    wavetable_format.generate(check=True)
    layout = production._layout()
    owner = "bootloader" if task in (TASK_PREVIEW_BOOTLOADER, TASK_SERVICE_BOOTLOADER) else "application"
    if owner == "bootloader":
        maintenance.generate(check=True)
    else:
        parameters.generate(check=True)
    image_path = artifacts.programming_path(owner, timing=timing)
    report = artifacts.inspection(owner, timing=timing)
    current_source = production.image_source_identity(owner, timing=timing).hex()
    image = image_path.read_bytes()
    prepared = flash.plan(layout, owner, image)
    if (not isinstance(report, dict) or report.get("image") != owner
            or report.get("source_identity_sha256") != current_source
            or report.get("profile") != ("timing" if timing else "normal")):
        raise RuntimeError("build source identity is stale; rebuild and verify before using this image")
    digest = report.get("published_sha256", {}).get(image_path.name)
    if prepared["sha256"] != digest:
        raise RuntimeError("image differs from inspected production artifact")
    if owner == "application" and prepared["admission"]["source_identity_sha256"] != current_source:
        raise RuntimeError("application source identity is stale")
    if task in WRITING_TASKS:
        for receipt_profile in _verification_profiles(task, profile):
            require_verification(receipt_profile)
    return layout, prepared, image


def _git(*arguments):
    result = subprocess.run(["git", *arguments], cwd=ROOT, capture_output=True, encoding="utf-8",
                            errors="strict", timeout=GIT_TIMEOUT_SECONDS, check=True)
    return result.stdout.strip()


def session(arguments, directory):
    """One bounded child owns the USB handle and writes evidence even on failure."""
    layout, prepared, image = prepare(arguments.task, getattr(arguments, "profile", None))
    exit_evidence = None
    if arguments.task == TASK_EXIT_ROM_DFU:
        from slate_tools.device import rom_exit
        exit_evidence = rom_exit.flash_session(
            EVIDENCE_DIRECTORY, arguments.session, layout)
    if arguments.task in PREVIEW_TASKS:
        print(json.dumps(dict(writes_hardware=False, plan=prepared), indent=JSON_INDENT_SPACES))
        return 0
    if arguments.task == TASK_SERVICE_BOOTLOADER and not arguments.hardware_boot:
        raise ValueError(f"bootloader service requires {ARG_HARDWARE_BOOT} after JMP3 ROM entry")
    directory.mkdir(parents=True, exist_ok=False)
    record_plan = exit_evidence["plan"] if exit_evidence is not None else prepared
    owner = prepared.get("owner") if isinstance(prepared, dict) else None
    source_identity = None
    if owner in production.IMAGES:
        timing = owner == "application" and getattr(arguments, "profile", None) == "timing"
        source_identity = production.image_source_identity(owner, timing=timing).hex()
    image_versions = {owner: artifacts.version(owner)} if owner in artifacts.IMAGE_LABELS else {}
    record = dict(task=arguments.task, plan=record_plan, success=False,
                  source_revision=_git("rev-parse", "HEAD"), dirty_status=_git("status", "--porcelain"),
                  image_versions=image_versions,
                  host=dict(platform=platform.platform(), python=sys.version),
                  layout_identity_sha256=layout["layout_identity_sha256"],
                  image_bases={row["name"]: row["start_address"] for row in layout["regions"]},
                  command=[sys.executable, "-E", "-S", *sys.argv], trace=[])
    if source_identity is not None:
        record["source_identity_sha256"] = source_identity
    if exit_evidence is not None:
        record["flash_session"] = exit_evidence["session"]
    device = None
    try:
        device = usb_transport.open_device()
        dfu = rom_dfu.RomDfu(device, record["trace"])
        record["device"] = dfu.describe()
        actual_serial = record["device"]["serial"]
        record["host"]["driver"] = usb_transport.driver_identity(actual_serial)
        flash.check_flash_descriptor(record["device"], layout)
        record["protection"] = flash.protection(dfu, record["device"])
        save = lambda name, data: (directory / name).write_bytes(data)
        if arguments.task in WRITING_TASKS:
            save("programmed-image.bin", image)
            receipt_profiles = _verification_profiles(
                arguments.task, getattr(arguments, "profile", None))
            record["verification"] = {
                profile: verification_receipt(profile) for profile in receipt_profiles
            }
            bootloader = None
            if prepared["owner"] == "application":
                bootloader_path = artifacts.programming_path("bootloader")
                bootloader = bootloader_path.read_bytes()
                artifact_key = bootloader_path.relative_to(ROOT).as_posix()
                expected = record["verification"]["bootloader"]["artifacts"].get(artifact_key, {}).get("sha256")
                if flash.sha256(bootloader) != expected:
                    raise RuntimeError("bootloader artifact changed since verify")
            record["result"] = flash.execute(dfu, layout, prepared, image, record["protection"], save,
                                             expected_bootloader=bootloader)
        elif arguments.task == TASK_EXIT_ROM_DFU:
            from slate_tools.device import rom_exit
            record["result"] = rom_exit.execute(dfu, layout, exit_evidence, save)
        elif arguments.task == TASK_READBACK_APPLICATION:
            actual = dfu.read(prepared["start_address"], len(image))
            save("programmed-readback.bin", actual)
            if actual != image:
                raise RuntimeError("application readback differs from current admitted image")
            record["result"] = dict(readback_sha256=flash.sha256(actual))
        record["success"] = True
        record["exit_code"] = 0
        print(json.dumps({key: value for key, value in record.items()
                          if key in ("device", "protection", "result", "success")}, indent=JSON_INDENT_SPACES), flush=True)
        return 0
    except BaseException as error:
        record["error"] = str(error)
        record["exit_code"] = 1
        raise
    finally:
        if device is not None:
            device.close()
        write_json(directory / "execution.json", record)


def run(arguments):
    if arguments.hardware_boot and arguments.task != TASK_SERVICE_BOOTLOADER:
        raise ValueError(f"{ARG_HARDWARE_BOOT} is only accepted for separate bootloader service")
    prior_session = getattr(arguments, "session", None)
    if arguments.task == TASK_EXIT_ROM_DFU:
        from slate_tools.device import rom_exit
        layout, _, _ = prepare(arguments.task)
        rom_exit.flash_session(EVIDENCE_DIRECTORY, prior_session, layout)
    elif prior_session is not None:
        raise ValueError(f"{ARG_SESSION} is only accepted for ROM DFU exit")
    if arguments.worker_directory:
        directory = Path(arguments.worker_directory).resolve()
        if directory.parent != EVIDENCE_DIRECTORY.resolve():
            raise ValueError(f"internal {ARG_WORKER_DIRECTORY} evidence must stay under build/hardware")
        return session(arguments, directory)
    # Admission precedes process creation and any backend access.
    _, prepared, _ = prepare(arguments.task, getattr(arguments, "profile", None))
    if arguments.task in PREVIEW_TASKS:
        print(json.dumps(dict(writes_hardware=False, plan=prepared), indent=JSON_INDENT_SPACES))
        return 0
    if arguments.task == TASK_SERVICE_BOOTLOADER and not arguments.hardware_boot:
        raise ValueError(f"bootloader service requires {ARG_HARDWARE_BOOT} after JMP3 ROM entry")
    name = datetime.now(timezone.utc).strftime(SESSION_TIMESTAMP_FORMAT) + "-" + uuid.uuid4().hex
    directory = EVIDENCE_DIRECTORY / name
    EVIDENCE_DIRECTORY.mkdir(parents=True, exist_ok=True)
    command = [sys.executable, "-E", "-S", str(ROOT / "tools/run.py"),
               "--task", arguments.task,
               ARG_WORKER_DIRECTORY, str(directory)]
    if getattr(arguments, "profile", None) is not None:
        command.extend((ARG_PROFILE, arguments.profile))
    if arguments.hardware_boot:
        command.append(ARG_HARDWARE_BOOT)
    if prior_session is not None:
        command.extend((ARG_SESSION, prior_session))
    print(f"Running {arguments.task}; evidence: {directory}", flush=True)
    try:
        result = subprocess.run(command, cwd=ROOT, capture_output=True, encoding="utf-8",
                                errors="replace", timeout=SESSION_TIMEOUT_SECONDS)
        output = result.stdout + result.stderr
        exit_code = result.returncode
    except subprocess.TimeoutExpired as error:
        output = "Device session timed out; reconnect hardware ROM before retrying.\n"
        output += (error.stdout or b"").decode("utf-8", errors="replace")
        exit_code = 1
    directory.mkdir(parents=True, exist_ok=True)
    (directory / "host-output.txt").write_text(output, encoding="utf-8")
    write_json(directory / "process.json", dict(command=command, exit_code=exit_code))
    if arguments.task == TASK_EXIT_ROM_DFU and exit_code == 0:
        # The exit re-read and matched every Flash owner, so both sessions' raw images are redundant.
        for session_directory in (directory, EVIDENCE_DIRECTORY / prior_session):
            for raw in session_directory.glob("*.bin"):
                raw.unlink()
        # Success means the application is up: its USB MIDI ports exist for the next tool.
        from slate_tools.device import midi_transport
        try:
            waited = midi_transport.wait_for_port()
            output += f"Application MIDI port {midi_transport.APPLICATION_PORT!r} enumerated after {waited:.1f} s\n"
        except RuntimeError as error:
            output += f"{error}\n"
            exit_code = 1
            write_json(directory / "process.json", dict(command=command, exit_code=exit_code))
    print(output, end="")
    return exit_code
