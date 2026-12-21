# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Measure factory Program peaks and set Timbre Level to a peak target or a reference filter type, within the factory peak band."""
import argparse
import json
import math
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from slate_tools.environment import validate_environment

LEVEL = 'output.timbre_level'
FILTER_TYPE = 'filter.synthesis.lowpass.type'
LEVEL_DECIMALS = 1
# Timbre Level is linear and follows the VCA, so peaks measured with this headroom scale back exactly.
MEASUREMENT_HEADROOM_DB = 24.0
SOURCE = Path(__file__).resolve().parent.parent / 'definitions/presets/programs.json'
MIDI_MAP = Path(__file__).resolve().parent.parent / 'firmware/generated/parameters/midi_map.json'


def level_maximum_db():
    mapping = json.loads(MIDI_MAP.read_text(encoding='utf-8'))
    entry = next(row for row in mapping['nrpn'] if row['parameter'] == LEVEL)
    return float(entry['domain']['native']['max'])


def default_level(engine):
    """The schema Timbre Level default for the engine's neutral or initial context."""
    from slate_tools.generation import parameters
    definition, *_ = parameters.inputs()
    defaults = next(row for row in definition['parameters'] if row['name'] == LEVEL)['defaults']
    return next(value for context, value in defaults.items() if context.split('.')[0] == engine)


def measured_sheet(authored, engine, choice=None):
    """Lower the selected engine's levels by the measurement headroom and optionally force the filter type."""
    default_engine = authored.get('engine', 'fm')
    programs = []
    for program in authored['programs']:
        if program.get('engine', default_engine) != engine:
            programs.append(program)
            continue
        settings = dict(program['settings'])
        settings[LEVEL] = settings.get(LEVEL, default_level(engine)) - MEASUREMENT_HEADROOM_DB
        if choice is not None:
            settings[FILTER_TYPE] = choice
        programs.append({**program, 'settings': settings})
    return {**authored, 'programs': programs}


def rewrite_levels(path, engine, levels):
    """Replace only the Timbre Level settings of the selected engine's Programs."""
    authored = json.loads(path.read_text(encoding='utf-8'))
    default_engine = authored.get('engine', 'fm')
    for program in authored['programs']:
        if program.get('engine', default_engine) == engine and program['slot'] in levels:
            program['settings'][LEVEL] = levels[program['slot']]
    path.write_text(json.dumps(authored, indent=2, ensure_ascii=False) + '\n', encoding='utf-8', newline='')


def run(arguments):
    validate_environment(task='test')
    from slate_tools.images import program_bank

    source = SOURCE
    authored = json.loads(source.read_text(encoding='utf-8'))
    default_engine = authored.get('engine', 'fm')
    slots = {program['slot']: program for program in authored['programs']
             if program.get('engine', default_engine) == arguments.engine}
    if not slots:
        raise SystemExit(f'unknown engine sheet: {arguments.engine}')

    def measure_sheet(choice=None):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'programs.json'
            path.write_text(json.dumps(measured_sheet(authored, arguments.engine, choice)), encoding='utf-8')
            scale = 10 ** (MEASUREMENT_HEADROOM_DB / 20)
            measurements = program_bank.measure(path)
            return {slot: (measurement.nominal * scale, measurement.nominal_rms * scale,
                           measurement.stress_fraction * scale)
                    for slot, measurement in measurements.items() if slot in slots}

    current = measure_sheet()
    reference = measure_sheet(arguments.reference_type) if arguments.reference_type else None
    levels, rows = {}, []
    maximum_level_db = level_maximum_db()
    for slot, program in sorted(slots.items()):
        peak, rms, stress = current[slot]
        if not (math.isfinite(peak) and peak > 0 and math.isfinite(rms) and rms > 0 and
                math.isfinite(stress) and stress > 0):
            raise SystemExit(f'Program {slot} produced an invalid measurement: peak={peak!r} rms={rms!r} stress={stress!r}')
        level = program['settings'].get(LEVEL, default_level(arguments.engine))
        target = level
        wanted = None
        if reference is not None:
            reference_peak = reference[slot][0]
            if not (math.isfinite(reference_peak) and reference_peak > 0):
                raise SystemExit(f'Program {slot} reference produced an invalid peak: {reference_peak!r}')
            wanted = min(max(reference_peak, program_bank.FACTORY_PEAK_MINIMUM),
                         program_bank.FACTORY_PEAK_MAXIMUM)
        elif arguments.target_peak_dbfs is not None:
            wanted = 10 ** (arguments.target_peak_dbfs / 20)
        if wanted is not None:
            target = level + 20 * math.log10(wanted / peak)
            # Keep the held register-stress notes within their limit and the level in range.
            target = min(target, level - 20 * math.log10(stress), maximum_level_db)
            target = math.floor(target * 10 ** LEVEL_DECIMALS) / 10 ** LEVEL_DECIMALS + 0.0
            levels[slot] = target
        gain = 10 ** ((target - level) / 20)
        projected, projected_rms, projected_stress = peak * gain, rms * gain, stress * gain
        in_band = (program_bank.FACTORY_PEAK_MINIMUM <= projected <= program_bank.FACTORY_PEAK_MAXIMUM and
                   projected_stress <= 1)
        rows.append(dict(slot=slot, name=program['name'], level_db=level, peak=round(peak, 6),
                         rms_dbfs=round(20 * math.log10(projected_rms), 2),
                         reference_peak=None if reference is None else round(reference[slot][0], 6),
                         target_level_db=target, projected_peak=round(projected, 6),
                         register_stress=round(projected_stress, 4), in_band=in_band))
    for row in rows:
        print(json.dumps(row, ensure_ascii=False))
    if arguments.apply:
        if not levels:
            raise SystemExit('--apply requires --reference-type or --target-peak-dbfs')
        if not all(row['in_band'] for row in rows):
            raise SystemExit('refusing to apply levels outside the factory peak band')
        rewrite_levels(source, arguments.engine, levels)
        print(f'updated {len(levels)} {arguments.engine} Timbre Levels in {source}')
    return 0 if all(row['in_band'] for row in rows) else 1


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--engine', required=True, help='factory engine sheet')
    parser.add_argument('--reference-type', help='filter type whose loudness each Program keeps, e.g. CLEAN12')
    parser.add_argument('--target-peak-dbfs', type=float, help='nominal peak target for every Program, e.g. -6')
    parser.add_argument('--apply', action='store_true', help='write the calculated Timbre Levels')
    arguments = parser.parse_args()
    if arguments.reference_type and arguments.target_peak_dbfs is not None:
        parser.error('choose --reference-type or --target-peak-dbfs')
    raise SystemExit(run(arguments))
