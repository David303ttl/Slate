# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Task boundary for the local dispatcher; never silently skip a requested gate."""

import argparse
from concurrent.futures import Future
import contextlib
from importlib import import_module
import io
import sys
import time

from slate_tools.build import qualification
from slate_tools.build import production
from slate_tools.device import commands
from slate_tools.command_contract import (
    parser, validate_arguments,
    TASK_SETUP,
    TASK_DOCTOR,
    TASK_MEASURE_RUNTIME,
    DEVICE_TASK_SET,
    TASK_BUILD,
    TASK_BUILD_TIMING,
    TASK_PACKAGE_MANAGER,
    TASK_BUILD_QUICKSTART,
    TASK_BUILD_DOCS,
    TASK_PACK_RELEASE,
    TASK_CHECK,
    TASK_GENERATE,
    TASK_GENERATE_BANKS,
    TASK_PREPARE_BANK,
    TASK_TEST,
    TASK_VERIFY,
    TASK_VERIFY_TIMING,
    TASK_VERIFY_ASSETS,
    TASK_VERIFY_CAPTURE,
    TASK_VERIFY_EDITOR,
    TASK_VERIFY_ALL,
)


def main(argv: list[str] | None = None) -> int:
    return dispatch(parser(__doc__, public=False).parse_args(argv))


FIRMWARE_SUITES = ("audio_tests", "preset_tests.run_core", "usb_tests", "public_sysex_tests")
ASSET_SUITES = ("wavetable_tests", "pattern_bank_tests", "program_bank_tests")
TOOL_SUITES = ("waveform_reference_tests.run_acid", "waveform_reference_tests.run_signals",
               "wavetable_mip_tests", "wavetable_fm_tests",
               "manager_tests", "sequencer_audio_tests", "morph_audio_tests")
NORMAL_SUITES = (*FIRMWARE_SUITES, "parameter_tests", "application_image_tests", "production_tests",
                 "stack_usage_tests", "windows_usb_tests", "linux_usb_tests", "device_tests",
                 "windows_midi_tests", "linux_midi_tests", "sequencer_audio_tests", "filter_gain_tests")
REGRESSION_SUITES = ("policy_tests", "licensing_tests", "environment_tests", "toolchain_setup_tests", "cli_tests", "evidence_tests",
                     "documentation_policy_tests", "guide_tests", "release_package_tests")
# These replace the shared ARM images or need no host build graph. Every other suite runs in the pool.
SERIAL_SUITES = frozenset(("audio_tests", "memory_layout_tests", "application_image_tests", "production_tests",
                           "device_tests", "device_tests.run_timing_preview", "boot_tests",
                           "boot_control_tests", "application_status_tests", "capture_tests",
                           "editor_tests"))
_suites: dict[str, Future | None] = {}


def _suite(name: str) -> tuple[str, float]:
    """Run one suite. `module.function` selects an entry point other than `run`."""
    module, _, function = name.partition(".")
    output = io.StringIO()
    started = time.perf_counter()
    with contextlib.redirect_stdout(output):
        getattr(import_module(f"slate_tools.checks.{module}"), function or "run")()
    return output.getvalue(), time.perf_counter() - started


def _report_suite(name: str, output: str, seconds: float) -> None:
    print(f"{output}TIME {seconds:6.1f} s {name}", flush=True)


def _run_suites(*names: str) -> None:
    """Start each suite once per process. `_finish_suites` collects the pooled ones."""
    from slate_tools.build import parallel
    selected = [name for name in dict.fromkeys(names) if name not in _suites]
    _suites.update((name, parallel.submit(_suite, name)) for name in selected if name not in SERIAL_SUITES)
    for name in selected:
        if name in SERIAL_SUITES:
            _report_suite(name, *_suite(name))
            _suites[name] = None


def _finish_suites() -> None:
    for name, future in _suites.items():
        if future is not None:
            _report_suite(name, *future.result())
            _suites[name] = None


def _cancel_suites() -> None:
    if any(future is not None for future in _suites.values()):
        from slate_tools.build import parallel
        parallel.cancel()


def _record(*profiles: str) -> None:
    """Write receipts once every started suite has passed."""
    _finish_suites()
    for profile in profiles:
        commands.record_verification(profile=profile)


def _runtime_tests() -> None:
    _run_suites(*ASSET_SUITES, *TOOL_SUITES, *FIRMWARE_SUITES)
    _finish_suites()


def _verify_normal_application() -> None:
    _run_suites("memory_layout_tests")
    production.build()
    _run_suites(*NORMAL_SUITES)


def _verify_bootloader() -> None:
    _run_suites("boot_tests", "boot_control_tests")


def _verify_timing() -> None:
    production.build(timing=True)
    _run_suites("application_status_tests", "diagnostic_definition_tests", "device_tests.run_timing_preview")


def _verify_assets() -> None:
    from slate_tools.images import official_banks
    official_banks.run()
    _run_suites(*ASSET_SUITES)


def _generate_banks() -> None:
    from slate_tools.images import official_banks
    official_banks.run(generate=True)


def _prepare_bank(arguments: argparse.Namespace) -> None:
    from slate_tools.images import official_banks
    official_banks.prepare(arguments.source, project=arguments.project, bank=arguments.bank,
                           output=arguments.output,
                           waves=arguments.waves, min_distance=arguments.min_distance,
                           compare_against=arguments.compare_against or (), replace=arguments.replace)


def _verify_capture() -> None:
    _run_suites("capture_tests")


def _verify_editor() -> None:
    _run_suites("editor_tests")


def _verify_all_regressions() -> None:
    _run_suites(*TOOL_SUITES, *REGRESSION_SUITES)


def dispatch(arguments: argparse.Namespace) -> int:
    task = arguments.task
    try:
        validate_arguments(arguments)
        if task in DEVICE_TASK_SET:
            return commands.run(arguments)
        if task == TASK_SETUP:
            from slate_tools import setup_toolchain
            setup_toolchain.run()
            return 0
        if task == TASK_MEASURE_RUNTIME:
            from slate_tools.device import midi_transport, runtime_campaign
            return runtime_campaign.run(midi_transport.APPLICATION_PORT if arguments.midi_port is None else arguments.midi_port, arguments.din_port)
        if task == TASK_PACKAGE_MANAGER:
            from slate_tools.build import manager_package
            manager_package.package()
            return 0
        if task == TASK_BUILD_QUICKSTART:
            from slate_tools.guide import render
            render.build()
            return 0
        if task == TASK_BUILD_DOCS:
            from slate_tools.guide import render
            render.build_all()
            return 0
        if task == TASK_PACK_RELEASE:
            from slate_tools.build import release_package
            release_package.pack()
            return 0
        if task == TASK_GENERATE:
            from slate_tools.generation import memory_layout, parameters, maintenance, diagnostics, wavetable_format
            from slate_tools.generation import dsp, shared_contracts
            memory_layout.generate(check=False)
            dsp.generate(check=False)
            parameters.generate(check=False)
            shared_contracts.generate(check=False)
            maintenance.generate(check=False)
            diagnostics.generate(check=False)
            wavetable_format.generate(check=False)
            print("PASS generate: target, DSP catalogs, parameters, shared contracts, maintenance, diagnostics and wavetable format")
            return 0
        if task == TASK_GENERATE_BANKS:
            _generate_banks()
            return 0
        if task == TASK_PREPARE_BANK:
            _prepare_bank(arguments)
            return 0
        if task in (TASK_BUILD, TASK_BUILD_TIMING):
            timing = task == TASK_BUILD_TIMING
            production.build(timing=timing)
            detail = ("timing application" if timing else "normal application and bootloader")
            print(f"PASS build: inspected {detail} images in distr/")
            return 0
        if task == TASK_TEST:
            target = getattr(arguments, "test_target", None)
            if target is None:
                production.check_build_inputs()
                _runtime_tests()
                detail = "production-source host/runtime checks"
            else:
                from slate_tools.checks import host_tests
                host_tests.run_target(target)
                detail = f"focused host target {target}"
            print(f"PASS test: {detail}; ARM images and R5 NOT RUN; no verification receipt")
            return 0
        if task == TASK_CHECK:
            production.check_build_inputs()
        elif task == TASK_VERIFY:
            _verify_normal_application()
            _verify_bootloader()
            _record("normal", "bootloader")
        elif task == TASK_VERIFY_TIMING:
            _verify_timing()
            _record("timing")
        elif task == TASK_VERIFY_ASSETS:
            _verify_assets()
            _record("wavetable", "preset-bank")
        elif task == TASK_VERIFY_CAPTURE:
            _verify_capture()
            _record("capture")
        elif task == TASK_VERIFY_EDITOR:
            _verify_editor()
            _record("editor")
        elif task == TASK_VERIFY_ALL:
            qualification.run(TASK_VERIFY)
            _verify_capture()
            _verify_editor()
            _verify_normal_application()
            # Policy fixtures link against the ARM build.
            _verify_all_regressions()
            _verify_bootloader()
            _verify_timing()
            _verify_assets()
            _record("normal", "bootloader", "timing", "wavetable", "preset-bank", "capture", "editor")
        elif task == TASK_DOCTOR:
            qualification.run(task)
    except (OSError, ValueError, RuntimeError) as error:
        print(f"FAIL tools/slate_tools/contract.py [{task}]: {error}", file=sys.stderr)
        return 1
    finally:
        _cancel_suites()
    print(f"PASS {task}: applicable local gates; hardware validation NOT RUN")
    return 0


if __name__ == "__main__":
    sys.exit(main())
