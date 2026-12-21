# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Envelope segment shape catalog and its generated binary32 progress tables."""

import math
from pathlib import Path
import re

from slate_tools.common.files import read_json
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import ROOT

DEFINITION = Path('definitions/dsp/envelope_shapes.json')
DIRECTORY = Path('firmware/generated/dsp')
SCHEMA_VERSION = 1
MAXIMUM_SHAPES = 32
MAXIMUM_LABEL_CHARACTERS = 4
MINIMUM_SEGMENTS = 2
MAXIMUM_SEGMENTS = 256
ENDPOINT_TOLERANCE = 1e-12
NAME = re.compile(r'[a-z][a-z0-9_]*\Z')
RATE_KINDS = {'exponential', 'logarithmic', 'power', 'inverse_power'}
FIXED_KINDS = {'linear', 'smooth', 'step', 'bounce'}
BOUNCE_SCALE = 7.5625
BOUNCE_DIVISOR = 2.75
BOUNCE_BREAKS = ((1.0, 0.0, 0.0), (2.0, 1.5, 0.75), (2.5, 2.25, 0.9375), (None, 2.625, 0.984375))


def _bounce(progress):
    for limit, centre, floor in BOUNCE_BREAKS:
        if limit is None or progress < limit / BOUNCE_DIVISOR:
            offset = progress - centre / BOUNCE_DIVISOR
            return BOUNCE_SCALE * offset * offset + floor


def _value(shape, progress):
    kind = shape['kind']
    rate = shape.get('rate')
    if kind == 'linear':
        return progress
    if kind == 'exponential':
        return (1.0 - math.exp(-rate * progress)) / (1.0 - math.exp(-rate))
    if kind == 'logarithmic':
        return (math.exp(rate * progress) - 1.0) / (math.exp(rate) - 1.0)
    if kind == 'power':
        return progress ** rate
    if kind == 'inverse_power':
        return 1.0 - (1.0 - progress) ** rate
    if kind == 'smooth':
        return progress * progress * progress * (progress * (progress * 6.0 - 15.0) + 10.0)
    if kind == 'step':
        return 1.0 if progress >= 1.0 else 0.0
    return _bounce(progress)


def load(root=ROOT):
    data = read_json(root / DEFINITION)
    if set(data) != {'schema_version', 'segments', 'shapes'} or data['schema_version'] != SCHEMA_VERSION:
        raise ValueError('envelope shapes: schema fields')
    segments = data['segments']
    if type(segments) is not int or not MINIMUM_SEGMENTS <= segments <= MAXIMUM_SEGMENTS or \
            segments & (segments - 1):
        raise ValueError('envelope shapes: segment count must be a bounded power of two')
    shapes = data['shapes']
    if type(shapes) is not list or not 0 < len(shapes) <= MAXIMUM_SHAPES or shapes[0].get('kind') != 'linear':
        raise ValueError('envelope shapes: catalog must start with the linear shape')
    names, labels = set(), set()
    for shape in shapes:
        kind = shape.get('kind')
        expected = {'name', 'label', 'kind'} | ({'rate'} if kind in RATE_KINDS else set())
        if kind not in RATE_KINDS | FIXED_KINDS or set(shape) != expected:
            raise ValueError(f"envelope shapes: invalid fields for {shape.get('name')}")
        if kind in RATE_KINDS and not (type(shape['rate']) in (int, float) and shape['rate'] > 0):
            raise ValueError(f"envelope shapes: {shape['name']} rate")
        if NAME.fullmatch(shape['name']) is None or shape['name'] in names:
            raise ValueError('envelope shapes: invalid or duplicate name')
        if not 0 < len(shape['label']) <= MAXIMUM_LABEL_CHARACTERS or not shape['label'].isascii() or \
                shape['label'] in labels:
            raise ValueError('envelope shapes: invalid or duplicate label')
        names.add(shape['name'])
        labels.add(shape['label'])
        if abs(_value(shape, 0.0)) > ENDPOINT_TOLERANCE or abs(_value(shape, 1.0) - 1.0) > ENDPOINT_TOLERANCE:
            raise ValueError(f"envelope shapes: {shape['name']} must run from 0 to 1")
    return data


def choices(root=ROOT):
    """Parameter choice catalog owned by the shape definition."""
    return [{'name': shape['name'], 'label': shape['label'], 'nrpn_code': index}
            for index, shape in enumerate(load(root)['shapes'])]


def render(data):
    segments = data['segments']
    rows = []
    for shape in data['shapes']:
        values = [_value(shape, index / segments) for index in range(segments + 1)]
        rows.append('    {' + ', '.join(f'{value:.9g}f' if '.' in f'{value:.9g}' or 'e' in f'{value:.9g}'
                                         else f'{value:.9g}.0f' for value in values) + '},')
    source = f'''/* Generated from {DEFINITION.as_posix()}. Do not edit. */
#ifndef SLATE_GENERATED_ENVELOPE_SHAPES_H
#define SLATE_GENERATED_ENVELOPE_SHAPES_H
#include <cstdint>
namespace slate {{
constexpr uint8_t envelope_shape_count = {len(data['shapes'])};
constexpr uint16_t envelope_shape_segments = {segments};
/* Shape progress at each of the segment boundaries; row 0 is linear. */
inline constexpr float envelope_shape_tables[envelope_shape_count][envelope_shape_segments + 1] = {{
{chr(10).join(rows)}
}};
}}
#endif
'''
    return licensed_artifacts({DIRECTORY / 'envelope_shapes.h': source.encode()})
