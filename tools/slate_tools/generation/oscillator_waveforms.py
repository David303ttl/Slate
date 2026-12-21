# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Built-in band-limited saw rows: increment bounds, harmonic ceilings and PCM16 cycles."""

import math
from pathlib import Path

from slate_tools.common.files import read_json
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.paths import ROOT

DEFINITION = Path('definitions/dsp/oscillator_waveforms.json')
HEADER = Path('firmware/generated/dsp/builtin_saw_rows.h')
SCHEMA_VERSION = 1
FIELDS = {'schema_version', 'increment_limit_percent', 'harmonic_numerator', 'pcm_unit_codes',
          'builtin_saw_row_samples'}
PHASE_PERIOD = 1 << 32
HALF_STEPS_PER_OCTAVE = 2
FIRST_ROW_EXPONENT = 22
PCM16_MINIMUM = -(1 << 15)
PCM16_MAXIMUM = (1 << 15) - 1
MINIMUM_ROW_SAMPLES = 4
VALUES_PER_LINE = 16
PACKED_VALUES_PER_LINE = 8


def load(root=ROOT):
    data = read_json(root / DEFINITION)
    if set(data) != FIELDS or data['schema_version'] != SCHEMA_VERSION:
        raise ValueError('oscillator waveforms: schema fields')
    percent, numerator, unit = (data[key] for key in ('increment_limit_percent', 'harmonic_numerator', 'pcm_unit_codes'))
    samples = data['builtin_saw_row_samples']
    if not (type(percent) is int and 0 < percent < 50 and type(numerator) is int and 0 < numerator < PHASE_PERIOD // 2
            and type(unit) is int and 0 < unit <= PCM16_MAXIMUM):
        raise ValueError('oscillator waveforms: limit, ceiling numerator or PCM unit out of range')
    if type(samples) is not list or len(samples) < 2 or any(
            type(length) is not int or length < MINIMUM_ROW_SAMPLES or length & (length - 1) for length in samples) \
            or samples != sorted(samples, reverse=True):
        raise ValueError('oscillator waveforms: row lengths must be descending powers of two')
    return data


def increment_limit(definition):
    return PHASE_PERIOD * definition['increment_limit_percent'] // 100


def harmonic_ceiling(definition, samples, upper):
    return min(samples // 2 - 1, definition['harmonic_numerator'] // upper)


def rows(definition):
    """Logical rows as (inclusive upper increment, samples, harmonics); all but the last end at 2^(22+i/2)."""
    lengths = definition['builtin_saw_row_samples']
    uppers = [math.isqrt(1 << (2 * FIRST_ROW_EXPONENT + index)) for index in range(len(lengths) - 1)]
    uppers.append(increment_limit(definition))
    result = [(upper, samples, harmonic_ceiling(definition, samples, upper)) for upper, samples in zip(uppers, lengths)]
    if uppers != sorted(set(uppers)) or any(harmonics < 1 for _, _, harmonics in result):
        raise ValueError('oscillator waveforms: row bounds must ascend and keep a fundamental')
    return result


def coalesce(logical):
    """Adjacent rows of identical geometry and ceiling share one physical lookup ending at the last bound."""
    merged = []
    for upper, samples, harmonics in logical:
        if merged and merged[-1][1:] == (samples, harmonics):
            merged[-1] = (upper, samples, harmonics)
        else:
            merged.append((upper, samples, harmonics))
    return merged


def saw_codes(definition, samples, harmonics):
    """Fejér-weighted Fourier cycle of the rising saw 2p-1 in PCM16 codes, nearest with ties away from zero."""
    sines = [math.sin(2 * math.pi * index / samples) for index in range(samples)]
    amplitudes = [-2 / (math.pi * k) * (1 - k / (harmonics + 1)) for k in range(1, harmonics + 1)]
    codes = []
    for index in range(samples):
        value = definition['pcm_unit_codes'] * sum(
            amplitude * sines[k * index % samples] for k, amplitude in enumerate(amplitudes, 1))
        codes.append(int(math.copysign(math.floor(abs(value) + 0.5), value)))
    return codes


def _lines(values, indent='    ', per_line=VALUES_PER_LINE):
    return ',\n'.join(indent + ', '.join(map(str, values[start:start + per_line]))
                      for start in range(0, len(values), per_line))


def pack_saw_cycle(codes):
    """Pack each sample and signed wrap difference into uint32 (low int16 sample, high int16 diff)."""
    length = len(codes)
    packed = []
    for index, sample in enumerate(codes):
        diff = codes[(index + 1) % length] - sample
        if not (PCM16_MINIMUM <= diff <= PCM16_MAXIMUM):
            raise ValueError(f'oscillator waveforms: saw difference {diff} exceeds int16')
        packed.append((sample & 0xFFFF) | ((diff & 0xFFFF) << 16))
    return packed


def render(definition):
    physical = coalesce(rows(definition))
    offsets, packed = [], []
    for _, samples, harmonics in physical:
        offsets.append(len(packed))
        codes = saw_codes(definition, samples, harmonics)
        if max(map(abs, codes)) > PCM16_MAXIMUM:
            raise ValueError('oscillator waveforms: saw row exceeds PCM16')
        packed.extend(pack_saw_cycle(codes))
    columns = (('uint32_t', 'upper_increment', [row[0] for row in physical]),
               ('uint16_t', 'samples', [row[1] for row in physical]),
               ('uint16_t', 'harmonics', [row[2] for row in physical]),
               ('uint32_t', 'pcm_offset', offsets))
    tables = '\n'.join(f'inline constexpr {kind} builtin_saw_row_{name}[builtin_saw_row_count] = {{\n'
                       f'{_lines(values)}\n}};' for kind, name, values in columns)
    packed_hex = [f'UINT32_C(0x{word:08x})' for word in packed]
    source = f'''/* Generated from {DEFINITION.as_posix()}. Do not edit. */
#ifndef SLATE_GENERATED_BUILTIN_SAW_ROWS_H
#define SLATE_GENERATED_BUILTIN_SAW_ROWS_H
#include <cstdint>
#include "memory_placement.h"
namespace slate {{
/* Physical built-in saw rows, richest first: inclusive upper phase increment, cycle length, highest harmonic. */
constexpr uint8_t builtin_saw_row_count = {len(physical)};
constexpr uint32_t builtin_saw_pcm_samples = {len(packed)};
constexpr int32_t builtin_saw_unit_codes = {definition['pcm_unit_codes']};
{tables}
/* Packed sample/difference words: low int16 is sample[i], high int16 is sample[(i + 1) & mask] - sample[i]. */
SLATE_CPU_TABLE inline constexpr uint32_t builtin_saw_packed[builtin_saw_pcm_samples] = {{
{_lines(packed_hex, per_line=PACKED_VALUES_PER_LINE)}
}};
}}
#endif
'''
    return licensed_artifacts({HEADER: source.encode()})
