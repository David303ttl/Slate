# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Musical scale catalog: parameter choices and the root-relative pitch-class mask table."""

from pathlib import Path

from slate_tools.common.files import read_json
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import ROOT
from slate_tools.generation.parameter_validation import PANEL_LABEL_COLUMNS
from slate_tools.generation.shared_contracts import LOCKED_MIDI_DATA_BITS

DEFINITION = Path('definitions/dsp/scales.json')
HEADER = Path('firmware/generated/dsp/scales.h')
SCHEMA_VERSION = 1
PITCH_CLASSES = 12
MAXIMUM_SCALES = 1 << LOCKED_MIDI_DATA_BITS
ENTRY_FIELDS = {'name', 'label', 'compact_label', 'intervals'}


def parse_catalog(entries):
    """Validate the ordered scale list; the first entry is chromatic so the default shapes nothing."""
    if type(entries) is not list or not 0 < len(entries) <= MAXIMUM_SCALES:
        raise ValueError(f'scales: catalog size must be 1..{MAXIMUM_SCALES}')
    scales = []
    for entry in entries:
        if type(entry) is not dict or set(entry) != ENTRY_FIELDS:
            raise ValueError('scales: entry fields')
        name, label, compact, intervals = (entry[key] for key in ('name', 'label', 'compact_label', 'intervals'))
        if not all(type(text) is str and text for text in (name, label, compact)):
            raise ValueError('scales: names and labels must be nonempty strings')
        # One column short of a full field so the scale stays separated from the root on the panel.
        if len(compact) > PANEL_LABEL_COLUMNS:
            raise ValueError(f'scales: {name} compact label exceeds {PANEL_LABEL_COLUMNS} columns')
        if type(intervals) is not list or not intervals or intervals[0] != 0 or \
                any(type(step) is not int for step in intervals) or \
                intervals != sorted(set(intervals)) or intervals[-1] >= PITCH_CLASSES:
            raise ValueError(f'scales: {name} intervals must ascend uniquely from 0 below {PITCH_CLASSES}')
        mask = sum(1 << step for step in intervals)
        scales.append({'name': name, 'label': label, 'compact_label': compact, 'mask': mask})
    if len({scale['name'] for scale in scales}) != len(scales) or \
            len({scale['mask'] for scale in scales}) != len(scales):
        raise ValueError('scales: duplicate name or interval set')
    if scales[0]['mask'] != (1 << PITCH_CLASSES) - 1:
        raise ValueError('scales: the first scale must be chromatic')
    return scales


def load(root=ROOT):
    data = read_json(root / DEFINITION)
    if set(data) != {'schema_version', 'scales'} or data['schema_version'] != SCHEMA_VERSION:
        raise ValueError('scales: schema fields')
    return parse_catalog(data['scales'])


def choices(root=ROOT):
    """Parameter choice catalog owned by the scale definition; the choice code is the table index."""
    return [{'name': scale['name'], 'label': scale['label'], 'compact_label': scale['compact_label'],
             'nrpn_code': index} for index, scale in enumerate(load(root))]


def render(scales):
    rows = ',\n'.join(f"    UINT16_C(0x{scale['mask']:03X}) /* {index} {scale['label']} */"
                      for index, scale in enumerate(scales))
    source = f'''/* Generated from {DEFINITION.as_posix()}. Do not edit. */
#ifndef SLATE_GENERATED_SCALES_H
#define SLATE_GENERATED_SCALES_H
#include <cstdint>
namespace slate {{
/* Root-relative pitch-class mask by `pitch.scale` choice index; bit n is n semitones above the root. */
constexpr uint8_t scale_count = {len(scales)};
inline constexpr uint16_t scale_pitch_class_masks[scale_count] = {{
{rows}
}};
}}
#endif
'''
    return licensed_artifacts({HEADER: source.encode()})
