# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Runner for the production signal renderer: raw arrays in, raw arrays out."""

from array import array
from pathlib import Path

from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT

Q14_SCALE = 1 << 14
WORK_DIRECTORY = ROOT / "build/waveform-tests"


def write_array(path, typecode, values):
    with path.open("wb") as stream:
        array(typecode, values).tofile(stream)
    return path


def read_array(path, typecode):
    values = array(typecode)
    values.frombytes(path.read_bytes())
    return values.tolist()


class Signals:
    """Builds waveform_signals and renders production arithmetic through files in a scratch directory."""

    def __init__(self, scratch):
        from slate_tools.checks.host_tests import build_targets
        build_targets("waveform_signals")
        self.executable = ROOT / "build/host-tests" / ("waveform_signals" + toolchain.host_executable_suffix())
        self.scratch = Path(scratch)

    def _render(self, mode, output, *inputs):
        toolchain.run([self.executable, mode, *inputs, self.scratch / output])
        return self.scratch / output

    def folded(self, mode, words):
        path = write_array(self.scratch / "words.u32", "I", words)
        return read_array(self._render(mode, "folded.f32", path), "f")

    def pcm16(self, cycle, words):
        """PCM codes read from one cycle at each phase word."""
        paths = [write_array(self.scratch / "cycle.s16", "h", cycle), write_array(self.scratch / "read.u32", "I", words)]
        return [value / Q14_SCALE for value in read_array(self._render("pcm16", "read.s32", *paths), "i")]

    def saw(self, rows, words):
        """Unit-scale samples of built-in saw rows, one row index per phase word."""
        paths = [write_array(self.scratch / "rows.u8", "B", rows), write_array(self.scratch / "saw.u32", "I", words)]
        return read_array(self._render("saw", "saw.f32", *paths), "f")

    def spans(self, duty_word, increments):
        """Saw, bounded pulse and Acid band-limited square per frame through the production span path."""
        path = write_array(self.scratch / "span-increments.u32", "I", increments)
        values = read_array(self._render("spans", "spans.f32", str(duty_word), path), "f")
        return values[0::3], values[1::3], values[2::3]

    def levels(self, magnitudes):
        """(current, retiring, progress) per decision after each decision, one decision per block."""
        values = read_array(self._render("levels", "levels.u8",
                                         write_array(self.scratch / "magnitudes.u32", "I", magnitudes)), "B")
        return [tuple(values[index:index + 3]) for index in range(0, len(values), 3)]

    def acid(self, increments):
        path = write_array(self.scratch / "increments.u32", "I", increments)
        return read_array(self._render("acid", "acid.f32", path), "f")
