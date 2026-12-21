# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Guarded application and bootloader programming of user-selected images through STM32 ROM DFU."""

from contextlib import contextmanager
from datetime import datetime, timezone
import json
import platform
import uuid

from slate_tools.common.files import JSON_INDENT_SPACES, read_json
from slate_tools.common.paths import MEMORY_LAYOUT
from slate_tools.device import developer_flash as flash
from slate_tools.device import rom_dfu, rom_entry, rom_exit, usb_transport

SESSION_TIMESTAMP_FORMAT = "%Y%m%dT%H%M%SZ"
APPLICATION_TASK = "slate-manager-update"
BOOTLOADER_TASK = "slate-manager-bootloader"
DRIVER_HINT = ("No WinUSB-bound STM32 ROM DFU device was found. If Windows lists 'STM32 BOOTLOADER' "
               "without WinUSB, bind WinUSB to USB ID 0483:DF11 once with Zadig, then retry.")


def layout():
    return read_json(MEMORY_LAYOUT)


def admit(image, target_layout=None, owner="application"):
    """Return the programming plan after full admission for the owner."""
    return flash.plan(target_layout or layout(), owner, image)


def read_image(path, owner="application"):
    """Read at most the owner allocation plus one byte to detect oversize images."""
    target = layout()
    limit = flash.region(target, owner)["size_bytes"]
    with path.open("rb") as stream:
        image = stream.read(limit + 1)
    return image, admit(image, target, owner)


def _installed_bootloader(dfu, target_layout):
    """Read the installed bootloader and require valid vectors before any erase."""
    region = flash.region(target_layout, "bootloader")
    data = dfu.read(region["start_address"], region["size_bytes"])
    try:
        flash.plan(target_layout, "bootloader", data)
    except ValueError as error:
        raise RuntimeError(f"installed bootloader is not valid ({error}); "
                           "the application was not changed; bootloader service is required") from error
    return data


@contextmanager
def _rom_session(task, sessions, prepared, target_layout, image, *, log, progress, open_device,
                 driver_identity, wait_for_device, dfu_factory):
    """Open the single ROM DFU device and check it. The session record is written on every outcome."""
    log("Waiting for exactly one STM32 ROM DFU device")
    try:
        identity = wait_for_device()
    except TimeoutError as error:
        raise RuntimeError(usb_transport.driver_hint()) from error
    directory = sessions / (datetime.now(timezone.utc).strftime(SESSION_TIMESTAMP_FORMAT) + "-" + uuid.uuid4().hex)
    directory.mkdir(parents=True, exist_ok=False)
    save = lambda name, data: (directory / name).write_bytes(data)
    record = dict(task=task, success=False, plan=prepared, usb=identity,
                  layout_identity_sha256=target_layout["layout_identity_sha256"],
                  host=dict(platform=platform.platform()), trace=[])
    device = None
    try:
        device = open_device()
        dfu = dfu_factory(device, record["trace"])
        record["device"] = dfu.describe()
        record["driver"] = driver_identity(record["device"]["serial"])
        flash.check_flash_descriptor(record["device"], target_layout)
        record["protection"] = flash.protection(dfu, record["device"])
        flash.require_writable(record["protection"], prepared["sectors"])
        dfu.progress = progress
        save("programmed-image.bin", image)
        yield dfu, record, save, directory
        record["success"] = True
    except BaseException as error:
        record["error"] = str(error)
        raise
    finally:
        if device is not None:
            device.close()
        (directory / "session.json").write_text(json.dumps(record, indent=JSON_INDENT_SPACES) + "\n",
                                                encoding="utf-8")


def update(image, sessions, *, midi_port=None, log=print, progress=None,
           open_device=usb_transport.open_device, driver_identity=usb_transport.driver_identity,
           wait_for_device=rom_entry.wait_for_device, request_reset=rom_entry.request_reset,
           dfu_factory=rom_dfu.RomDfu):
    """Admit, enter ROM DFU, program the application owner, verify every owner and leave via the bootloader.

    The session directory retains the pre-write Flash snapshot, readbacks and a JSON record.
    """
    target_layout = layout()
    prepared = admit(image, target_layout)
    log(f"Image admitted: {len(image)} bytes, SHA-256 {prepared['sha256']}")
    if midi_port is not None:
        log(f"Requesting ROM DFU through MIDI port {midi_port!r}")
        request_reset(midi_port)
    with _rom_session(APPLICATION_TASK, sessions, prepared, target_layout, image, log=log, progress=progress,
                      open_device=open_device, driver_identity=driver_identity, wait_for_device=wait_for_device,
                      dfu_factory=dfu_factory) as (dfu, record, save, directory):
        log("Checking installed bootloader")
        bootloader = _installed_bootloader(dfu, target_layout)
        log("Saving full Flash snapshot, erasing application sectors, writing and reading back")
        record["result"] = flash.execute(dfu, target_layout, prepared, image, record["protection"], save,
                                         expected_bootloader=bootloader)
        log("Rechecking every Flash owner and leaving ROM DFU through the bootloader")
        evidence = rom_exit.exit_evidence(prepared, image, record["result"]["untouched_owner_sha256"])
        record["exit"] = rom_exit.execute(dfu, target_layout, evidence, save)
        log(f"Update complete. Session files: {directory}")
    return directory


def update_bootloader(image, sessions, *, log=print, progress=None,
                      open_device=usb_transport.open_device, driver_identity=usb_transport.driver_identity,
                      wait_for_device=rom_entry.wait_for_device, dfu_factory=rom_dfu.RomDfu):
    """Admit, program the bootloader owner of a device the user put in hardware ROM DFU and verify every owner.

    The device is not left through ROM: the user powers it down, opens JMP3 and reconnects.
    The installed bootloader may be damaged; the application owner must be preserved exactly.
    """
    target_layout = layout()
    prepared = admit(image, target_layout, "bootloader")
    log(f"Bootloader image admitted: {len(image)} bytes, SHA-256 {prepared['sha256']}")
    with _rom_session(BOOTLOADER_TASK, sessions, prepared, target_layout, image, log=log, progress=progress,
                      open_device=open_device, driver_identity=driver_identity, wait_for_device=wait_for_device,
                      dfu_factory=dfu_factory) as (dfu, record, save, directory):
        log("Saving full Flash snapshot, erasing bootloader sectors, writing and reading back")
        record["result"] = flash.execute(dfu, target_layout, prepared, image, record["protection"], save)
        log(f"Bootloader programmed and verified. Session files: {directory}")
    return directory
