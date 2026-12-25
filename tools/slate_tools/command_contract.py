# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Canonical local task names and public argument spellings."""

import argparse
from pathlib import Path

TASK_SETUP = "setup"
TASK_DOCTOR = "doctor"
TASK_GENERATE = "generate"
TASK_GENERATE_BANKS = "generate-banks"
TASK_PREPARE_BANK = "prepare-bank"
TASK_CHECK = "check"
TASK_TEST = "test"
TASK_BUILD = "build"
TASK_BUILD_TIMING = "build-timing"
TASK_VERIFY = "verify"
TASK_VERIFY_TIMING = "verify-timing"
TASK_VERIFY_ASSETS = "verify-assets"
TASK_VERIFY_CAPTURE = "verify-capture"
TASK_VERIFY_EDITOR = "verify-editor"
TASK_VERIFY_ALL = "verify-all"
TASK_MEASURE_RUNTIME = "measure-runtime"
TASK_PACKAGE_MANAGER = "package-manager"
TASK_BUILD_QUICKSTART = "build-quickstart"
TASK_BUILD_DOCS = "build-docs"
TASK_PACK_RELEASE = "pack-release"

TASK_DEVICE_INFO = "device-info"
TASK_PREVIEW_APPLICATION = "preview-application"
TASK_FLASH_APPLICATION = "flash-application"
TASK_READBACK_APPLICATION = "readback-application"
TASK_EXIT_ROM_DFU = "exit-rom-dfu"
TASK_PREVIEW_BOOTLOADER = "preview-bootloader"
TASK_SERVICE_BOOTLOADER = "service-bootloader"

GENERAL_TASKS = (
    TASK_SETUP,
    TASK_DOCTOR,
    TASK_GENERATE,
    TASK_GENERATE_BANKS,
    TASK_PREPARE_BANK,
    TASK_CHECK,
    TASK_TEST,
    TASK_BUILD,
    TASK_BUILD_TIMING,
    TASK_VERIFY,
    TASK_VERIFY_TIMING,
    TASK_VERIFY_ASSETS,
    TASK_VERIFY_CAPTURE,
    TASK_VERIFY_EDITOR,
    TASK_VERIFY_ALL,
    TASK_MEASURE_RUNTIME,
    TASK_PACKAGE_MANAGER,
    TASK_BUILD_QUICKSTART,
    TASK_BUILD_DOCS,
    TASK_PACK_RELEASE,
)
DEVICE_TASKS = (
    TASK_DEVICE_INFO,
    TASK_PREVIEW_APPLICATION,
    TASK_FLASH_APPLICATION,
    TASK_READBACK_APPLICATION,
    TASK_EXIT_ROM_DFU,
    TASK_PREVIEW_BOOTLOADER,
    TASK_SERVICE_BOOTLOADER,
)
DEVICE_PREVIEW_TASKS = (TASK_PREVIEW_APPLICATION, TASK_PREVIEW_BOOTLOADER)
DEVICE_WRITING_TASKS = (TASK_FLASH_APPLICATION, TASK_SERVICE_BOOTLOADER)
ALL_TASKS = GENERAL_TASKS + DEVICE_TASKS
DEVICE_TASK_SET = frozenset(DEVICE_TASKS)

ARG_HARDWARE_BOOT = "--hardware-boot"
ARG_WORKER_DIRECTORY = "--worker-directory"
ARG_SESSION = "--session"
ARG_PROFILE = "--profile"
ARG_MIDI_PORT = "--midi-port"
ARG_DIN_PORT = "--din-port"
ARG_TEST_TARGET = "--target"
APPLICATION_PROFILES = ("normal", "timing")
PROFILE_TASKS = (TASK_PREVIEW_APPLICATION, TASK_FLASH_APPLICATION, TASK_READBACK_APPLICATION)


def parser(description: str, *, public: bool) -> argparse.ArgumentParser:
    result = argparse.ArgumentParser(description=description)
    if public:
        result.add_argument("task", choices=ALL_TASKS)
    else:
        result.add_argument("--task", required=True, choices=ALL_TASKS)
    for option in (ARG_MIDI_PORT, ARG_DIN_PORT, ARG_SESSION):
        result.add_argument(option)
    result.add_argument(ARG_PROFILE, choices=APPLICATION_PROFILES)
    result.add_argument(ARG_TEST_TARGET, dest="test_target")
    bank = result.add_argument_group("prepare-bank options")
    bank.add_argument("--source", type=Path, help="authored Program bank JSON")
    bank.add_argument("--project", type=int, help="override the authored project number")
    bank.add_argument("--bank", type=int, help="override the authored bank number (default: 0)")
    bank.add_argument("--output", type=Path, help="output directory or PROGRAM.SLT (default: build/program-banks)")
    bank.add_argument("--waves", type=Path, help="directory of W000.BIN-W255.BIN banks (default: the factory banks)")
    bank.add_argument("--compare-against", type=Path, action="append", help="another authored bank JSON")
    bank.add_argument("--min-distance", type=float, help="override spectral spacing threshold (0 disables spacing)")
    bank.add_argument("--replace", action="store_true", help="allow replacing an existing custom output file")
    result.add_argument(ARG_HARDWARE_BOOT, action="store_true")
    result.add_argument(ARG_WORKER_DIRECTORY, help=argparse.SUPPRESS)
    return result


def validate_arguments(arguments: argparse.Namespace) -> None:
    task = arguments.task
    bank_options = ("source", "project", "bank", "output", "waves", "compare_against", "min_distance")
    if task == TASK_PREPARE_BANK:
        if arguments.source is None:
            raise ValueError(f"{task} requires --source <bank.json>")
    elif any(getattr(arguments, field, None) is not None for field in bank_options) or getattr(arguments, "replace", False):
        raise ValueError("Program bank options are only accepted by prepare-bank")
    test_target = getattr(arguments, "test_target", None)
    if test_target is not None and not test_target.strip():
        raise ValueError(f"{ARG_TEST_TARGET} must name a focused test")
    if test_target is not None and task != TASK_TEST:
        raise ValueError(f"{ARG_TEST_TARGET} is only accepted by test")
    for option, value in ((ARG_MIDI_PORT, arguments.midi_port), (ARG_DIN_PORT, arguments.din_port)):
        if value is not None and not value.strip():
            raise ValueError(f"{option} must name a MIDI port")
    if (arguments.midi_port is not None or arguments.din_port is not None) and task != TASK_MEASURE_RUNTIME:
        raise ValueError("MIDI port selection requires measure-runtime")
    if arguments.profile is not None and task not in PROFILE_TASKS:
        raise ValueError(f"{ARG_PROFILE} is only accepted by application preview, flash and readback")
    if arguments.hardware_boot and task != TASK_SERVICE_BOOTLOADER:
        raise ValueError(f"{ARG_HARDWARE_BOOT} is only accepted for service-bootloader")
    if task not in DEVICE_TASK_SET and (arguments.hardware_boot or any(value is not None for value in (
            arguments.worker_directory, arguments.session))):
        raise ValueError("device arguments are only accepted by explicit device tasks")
