# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Write or nonmutatingly check the generated DSP catalogs that share firmware/generated/dsp."""

from pathlib import Path

from slate_tools.common.generated_artifacts import synchronize
from slate_tools.common.paths import ROOT
from slate_tools.generation import envelope_shapes, fm_algorithms, fm_ratios, oscillator_waveforms, scales

DIRECTORY = Path('firmware/generated/dsp')


def generate(*, check=False, root=ROOT):
    artifacts = {**envelope_shapes.render(envelope_shapes.load(root)),
                 **fm_algorithms.render(fm_algorithms.load(root)),
                 **fm_ratios.render(fm_ratios.load(root)),
                 **oscillator_waveforms.render(oscillator_waveforms.load(root)),
                 **scales.render(scales.load(root))}
    return synchronize(root, DIRECTORY, artifacts, check=check, error_type=ValueError, label='DSP')
