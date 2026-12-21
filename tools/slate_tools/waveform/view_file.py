# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Factory sources as resident views for host waveform analysis."""

from collections import namedtuple

from slate_tools.images import wavetable_author, wavetable_mips

View = namedtuple("View", "number source_frame frames start pcm")


def factory_sources():
    """Return {ordinal: (name, PCM16 source frames)} of the factory manifest, counted from one in manifest order."""
    return dict(enumerate(wavetable_author.load_sources(wavetable_author.FACTORY)[1].items(), 1))


def source_view(number, frames):
    """Every conditioned source cycle with its pitch rows, before projection to a bank kind."""
    start, rows = wavetable_mips.mip_rows(frames, wavetable_mips.SINGLE_SAMPLES)
    return View(number, 0, len(frames), start, rows)


def cycle_view(view, frame):
    """One zero-based cycle of a row-major view."""
    return View(view.number, frame + 1, 1, view.start,
                wavetable_mips.single_pcm(view.pcm, view.start, view.frames, frame))


def write(path, views):
    path.write_bytes(b"".join(bytes((view.number, view.source_frame, view.frames, view.start)) + view.pcm
                              for view in views))
    return path
