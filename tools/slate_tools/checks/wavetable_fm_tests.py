# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Wavetable FM row hint: production renders of the factory banks against binary64 references."""

from concurrent.futures import ThreadPoolExecutor
import csv
import io

from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT
from slate_tools.waveform import view_file

OUTPUT = ROOT / "build/wavetable-fm-analysis"
ANALYSIS_TARGET = "wavetable_fm_analysis"
# Factory cycles as (manifest source, zero-based source frame): sine, triangle, saw, Analog saw, brightest bell.
CYCLES = (("sine-saw", 0), ("sine-saw", 8), ("sine-saw", 15), ("analog", 3), ("bells", 31))
# Five cycles x three pitches x six FM indices x two row hints.
EXPECTED_CASES = 180
REQUIRED_INDICES = (6.0, 8.0)
PEAK_HINT = "peak"
NO_FM_INDEX = 0.0
# Peak hint, measured maxima 0.0382 % (all bins) and 0.0381 % (at or above 12 kHz) of output power. The carrier cycle
# also modulates, so the effective index, and with it the alias, scales with the stored peak of a bank.
PEAK_ALIAS_PERCENT = 0.04
PEAK_ALIAS_HIGH_BAND_PERCENT = 0.04
# Index 0: production matches the native model; lookup sampling alias at most 0.012 %.
NO_FM_NATIVE_PERCENT = 1e-6
NO_FM_ALIAS_PERCENT = 0.05


def _expect(condition, message):
    if not condition:
        raise AssertionError(message)


def run(executable=None):
    """Render the factory banks through the production source and bound the peak-hint sampling alias."""
    if executable is None:
        from slate_tools.checks.host_tests import build_targets
        build_targets(ANALYSIS_TARGET)
        executable = ROOT / "build/host-tests" / (ANALYSIS_TARGET + toolchain.host_executable_suffix())
    OUTPUT.mkdir(parents=True, exist_ok=True)
    sources = {name: view_file.source_view(number, frames)
               for number, (name, frames) in view_file.factory_sources().items()}

    def analyze(cycle):
        name, frame = cycle
        views = view_file.write(OUTPUT / f"cycle-{name}-{frame}.views", [view_file.cycle_view(sources[name], frame)])
        return toolchain.run([executable, views], capture=True).splitlines(keepends=True)

    with ThreadPoolExecutor() as renders:
        tables = list(renders.map(analyze, CYCLES))
    text = "".join(tables[0][:1] + [row for table in tables for row in table[1:]])
    (OUTPUT / "analysis.csv").write_text(text, encoding="utf-8")
    rows = list(csv.DictReader(io.StringIO(text)))
    _expect(len(rows) == EXPECTED_CASES, f"wavetable FM analysis produced {len(rows)} cases, expected {EXPECTED_CASES}")
    indices = {float(row["index"]) for row in rows}
    _expect(all(index in indices for index in REQUIRED_INDICES), "wavetable FM analysis misses index 6 or 8")
    worst_nominal = 0.0
    for row in rows:
        label = f'bank {row["bank"]} frame {row["frame"]} {row["hz"]} Hz index {row["index"]} {row["hint"]}'
        if float(row["index"]) == NO_FM_INDEX:
            _expect(float(row["impl_pct"]) <= NO_FM_NATIVE_PERCENT, f"{label}: production differs from native model")
            _expect(float(row["alias_pct"]) <= NO_FM_ALIAS_PERCENT, f"{label}: lookup sampling alias")
        elif row["hint"] == PEAK_HINT:
            _expect(float(row["alias_pct"]) <= PEAK_ALIAS_PERCENT, f"{label}: sampling alias {row['alias_pct']} %")
            _expect(float(row["alias_hf_pct"]) <= PEAK_ALIAS_HIGH_BAND_PERCENT,
                    f"{label}: sampling alias above 12 kHz {row['alias_hf_pct']} %")
        else:
            worst_nominal = max(worst_nominal, float(row["alias_hf_pct"]))
    print(f"wavetable-fm: {len(rows)} cases; nominal-hint alias above 12 kHz reaches {worst_nominal:.2f} %")
