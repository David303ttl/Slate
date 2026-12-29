# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Runtime definitions Slate Manager reads, and the bundle self-check."""

from pathlib import Path
import traceback

from slate_tools.common.paths import MEMORY_LAYOUT, PRESET_LIMITS, ROOT, USB_DEFINITION

ICON_PNG = Path("tools/slate_tools/manager/slate_manager.png")
ICON_ICO = Path("tools/slate_tools/manager/slate_manager.ico")

RUNTIME_DEFINITIONS = tuple(Path(path) for path in (
    "definitions/midi/wire.json",
    "definitions/platform/display.json",
    "definitions/dsp/envelope_shapes.json",
    "definitions/dsp/fm_algorithms.json",
    "definitions/dsp/fm_ratios.json",
    "definitions/dsp/oscillator_waveforms.json",
    "definitions/dsp/scales.json",
    "definitions/parameters/identities.json",
    "definitions/parameters/nrpn_layout.json",
    "definitions/parameters/parameters.json",
    "definitions/wavetables/format.json",
    PRESET_LIMITS.relative_to(ROOT).as_posix(),
    USB_DEFINITION.relative_to(ROOT).as_posix(),
    MEMORY_LAYOUT.relative_to(ROOT).as_posix(),
    ICON_PNG.as_posix(),
    ICON_ICO.as_posix(),
))
SELF_CHECK_PASSED = "Slate Manager runtime check passed"


def _check():
    missing = [path.as_posix() for path in RUNTIME_DEFINITIONS if not (ROOT / path).is_file()]
    if missing:
        raise FileNotFoundError("missing runtime definitions: " + ", ".join(missing))
    from slate_tools.common import preset_files
    from slate_tools.device import firmware_update, public_sysex, rom_entry  # noqa: F401
    from slate_tools.images import project_files, wav_source, wave_library  # noqa: F401
    from slate_tools.images.preset_preview import describe
    from slate_tools.images.preset_reader import catalog
    from slate_tools.manager import app  # noqa: F401
    firmware_update.layout()
    project_files.init_project()
    kind = preset_files.ACID_PATTERN
    file = preset_files.SlotFile.empty(preset_files.kind_file(kind))
    file.put(file.slots[0], b"INIT".ljust(preset_files.name_bytes(kind), bytes(1)) + catalog().default_acid_pattern())
    if not describe(kind, file.payload(file.slots[0])).steps:
        raise ValueError("ACID preview unavailable")


def self_check(report=None):
    """Load every runtime definition and owner module without opening a window or a device.

    A windowed executable has no console, so the outcome is also written to the optional report path.
    """
    try:
        _check()
    except Exception:  # The report carries any import or definition failure.
        outcome, status = traceback.format_exc(), 1
    else:
        outcome, status = SELF_CHECK_PASSED + "\n", 0
    print(outcome, end="")
    if report is not None:
        Path(report).write_text(outcome, encoding="utf-8")
    return status
