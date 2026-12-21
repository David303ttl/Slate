# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Incremental host-test targets and fixture-runner selection."""

from slate_tools.build.host import build_targets

PYTHON_RUNNERS = {
    "application-image": ("application_image_tests", "run"),
    "application-status": ("application_status_tests", "run"),
    "boot-admission": ("boot_tests", "run"),
    "boot-control": ("boot_control_tests", "run_host"),
    "diagnostics": ("diagnostic_definition_tests", "run"),
    "filter-gain": ("filter_gain_tests", "run"),
    "manager": ("manager_tests", "run"),
    "morph-audio": ("morph_audio_tests", "run"),
    "pattern-banks": ("pattern_bank_tests", "run"),
    "preset-core": ("preset_tests", "run_core"),
    "program-banks": ("program_bank_tests", "run"),
    "public-sysex": ("public_sysex_tests", "run"),
    "release-package": ("release_package_tests", "run"),
    "sequencer-audio": ("sequencer_audio_tests", "run"),
    "stack-usage": ("stack_usage_tests", "run"),
    "usb": ("usb_tests", "run"),
    "waveform-reference": ("waveform_reference_tests", "run"),
    "wavetable": ("wavetable_tests", "run"),
    "wavetable-fm": ("wavetable_fm_tests", "run"),
    "wavetable-mips": ("wavetable_mip_tests", "run"),
}

PYTHON_TARGET_NAMES = tuple(sorted(PYTHON_RUNNERS))
def run_target(name: str) -> None:
    """Run a named Python suite or a CMake-registered host executable."""
    runner = PYTHON_RUNNERS.get(name)
    if runner is not None:
        module_name, function_name = runner
        from importlib import import_module
        module_path = (f"slate_tools.{module_name}" if "." in module_name
                       else f"slate_tools.checks.{module_name}")
        module = import_module(module_path)
        getattr(module, function_name)()
        return
    if (not isinstance(name, str) or not name
            or any(character not in "abcdefghijklmnopqrstuvwxyz0123456789_" for character in name)):
        raise ValueError("focused CMake test target names must match [a-z0-9_]+")
    build_targets(name + "_run")
