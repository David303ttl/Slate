# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""FM operator ratio catalog: ordered musical ratios, parameter choices and the binary32 value table."""

import math
from pathlib import Path
import struct

from slate_tools.common.files import read_json
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import ROOT
from slate_tools.generation.shared_contracts import LOCKED_MIDI_DATA_BITS

DEFINITION = Path('definitions/dsp/fm_ratios.json')
HEADER = Path('firmware/generated/dsp/fm_ratios.h')
SCHEMA_VERSION = 1
MAXIMUM_RATIOS = 1 << LOCKED_MIDI_DATA_BITS
MINIMUM_RATIO = 0.125
MAXIMUM_RATIO = 16.0
MINIMUM_SPACING_CENTS = 12.0
CENTS_PER_OCTAVE = 1200.0
MAXIMUM_LABEL_CHARACTERS = 5
CONSTANTS = {
    'sqrt2': ('SQ2', math.sqrt(2.0)),
    'sqrt3': ('SQ3', math.sqrt(3.0)),
    'phi': ('PHI', (1.0 + math.sqrt(5.0)) / 2.0),
    'pi': ('PI', math.pi),
}
UNITY = '1'


def _parse(text):
    """Return (name, label, value) for one catalog entry: a reduced fraction `n:d`, an integer or a constant."""
    if type(text) is not str:
        raise ValueError('FM ratios: entries must be strings')
    if text in CONSTANTS:
        label, value = CONSTANTS[text]
        return f'ratio_{text}', label, value
    numerator_text, separator, denominator_text = text.partition(':')
    if not numerator_text.isdecimal() or (separator and not denominator_text.isdecimal()):
        raise ValueError(f'FM ratios: invalid entry {text!r}')
    numerator = int(numerator_text)
    denominator = int(denominator_text) if separator else 1
    if numerator < 1 or denominator < 1 or math.gcd(numerator, denominator) != 1 or \
            (separator and denominator == 1):
        raise ValueError(f'FM ratios: {text!r} must be a reduced ratio')
    label = f'{numerator}:{denominator}' if denominator > 1 else str(numerator)
    return f'ratio_{numerator}_{denominator}', label, numerator / denominator


def parse_catalog(entries):
    """Validate the ordered entry list and return its ratios."""
    if type(entries) is not list or not 0 < len(entries) <= MAXIMUM_RATIOS:
        raise ValueError(f'FM ratios: catalog size must be 1..{MAXIMUM_RATIOS}')
    ratios = [dict(zip(('name', 'label', 'value'), _parse(entry))) for entry in entries]
    if len({ratio['name'] for ratio in ratios}) != len(ratios):
        raise ValueError('FM ratios: duplicate entry')
    if any(len(ratio['label']) > MAXIMUM_LABEL_CHARACTERS for ratio in ratios):
        raise ValueError(f'FM ratios: labels are at most {MAXIMUM_LABEL_CHARACTERS} characters')
    if ratios[0]['value'] < MINIMUM_RATIO or ratios[-1]['value'] > MAXIMUM_RATIO:
        raise ValueError('FM ratios: catalog must stay within the operator ratio range')
    for lower, upper in zip(ratios, ratios[1:]):
        if CENTS_PER_OCTAVE * math.log2(upper['value'] / lower['value']) < MINIMUM_SPACING_CENTS:
            raise ValueError(f"FM ratios: {lower['label']} and {upper['label']} are not ascending by "
                             f'{MINIMUM_SPACING_CENTS:g} cents')
    if UNITY not in entries:
        raise ValueError('FM ratios: catalog must contain unity')
    return ratios


def load(root=ROOT):
    data = read_json(root / DEFINITION)
    if set(data) != {'schema_version', 'ratios'} or data['schema_version'] != SCHEMA_VERSION:
        raise ValueError('FM ratios: schema fields')
    return parse_catalog(data['ratios'])


def unity_name():
    return _parse(UNITY)[0]


def choices(root=ROOT):
    """Parameter choice catalog owned by the ratio definition; the choice code is the table index."""
    return [{'name': ratio['name'], 'label': ratio['label'], 'nrpn_code': index}
            for index, ratio in enumerate(load(root))]


def _binary32_literal(value):
    single = struct.unpack('<f', struct.pack('<f', value))[0]
    text = f'{single:.9g}'
    return text + ('f' if any(mark in text for mark in '.e') else '.0f')


def render(ratios):
    rows = ',\n'.join(f"    {_binary32_literal(ratio['value'])} /* {index} {ratio['label']} */"
                      for index, ratio in enumerate(ratios))
    source = f'''/* Generated from {DEFINITION.as_posix()}. Do not edit. */
#ifndef SLATE_GENERATED_FM_RATIOS_H
#define SLATE_GENERATED_FM_RATIOS_H
#include <cstdint>
namespace slate {{
/* Operator frequency ratio by `engine.fm.opN.ratio` choice index, ascending. */
constexpr uint8_t fm_ratio_count = {len(ratios)};
inline constexpr float fm_ratio_values[fm_ratio_count] = {{
{rows}
}};
}}
#endif
'''
    return licensed_artifacts({HEADER: source.encode()})
