# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Validate, calibrate, audition and package authored Program banks."""

from array import array
import cmath
from dataclasses import dataclass
from hashlib import sha256
from itertools import combinations
import math
import os
from pathlib import Path
import struct
from tempfile import TemporaryDirectory

from slate_tools.build import parallel, toolchain
from slate_tools.build.host import build_targets
from slate_tools.common import preset_files
from slate_tools.common.files import read_json
from slate_tools.common.paths import ROOT
from slate_tools.generation import parameters
from slate_tools.images import preset_oracle as presets
from slate_tools.images import wavetable_author, wavetable_bank

RENDER_BATCH_SIZE = 8
LEVEL = 'output.timbre_level'
FM_OPERATOR_COUNT = presets.FM_OPERATOR_COUNT
FM_WAVEFORM_FIELDS = tuple(f'engine.fm.op{index}.waveform' for index in range(1, FM_OPERATOR_COUNT + 1))
# Measure below the target so attack and modulation transients stay clear of the output ceiling.
MEASUREMENT_LEVEL_DB = -24.0
TARGET_PEAK = 10 ** (-6 / 20)
AUDITION_PEAK_LIMIT = 0.85
# Nominal pre-safety peak band around the -6 dBFS target: -12 dBFS to -3 dBFS.
FACTORY_PEAK_MINIMUM = 10 ** (-12 / 20)
FACTORY_PEAK_MAXIMUM = 10 ** (-3 / 20)
FFT_SIZE = 1024
MINIMUM_DISTANCE = 0.21
DEFAULT_VELOCITY = 100
# Window offsets in native audio frames cover attack, sustain, wheel movement and release.
PROBES = {'short': (0, 512, 1500, 3000, 4200, 6800),
          'held': (0, 640, 2500, 6000, 14500, 29000, 44500, 69500, 76500, 80500)}
HANN = tuple(0.5 - 0.5 * math.cos(math.tau * i / FFT_SIZE) for i in range(FFT_SIZE))
BIN_ORDER = tuple(int(f'{i:0{FFT_SIZE.bit_length() - 1}b}'[::-1], 2) for i in range(FFT_SIZE))
TWIDDLES = tuple(cmath.exp(-1j * math.tau * i / FFT_SIZE) for i in range(FFT_SIZE // 2))
EDGES = sorted({1, FFT_SIZE // 2 + 1, *(round(2 ** (i / 3)) for i in range(28))})

TOP_LEVEL_KEYS = frozenset({'project', 'bank', 'engine', 'checks', 'envelopes', 'programs'})
CHECK_KEYS = frozenset({'require_full_bank', 'min_distance'})
PROGRAM_KEYS = frozenset({'slot', 'name', 'category', 'engine', 'key', 'velocity', 'settings', 'operators'})


@dataclass(frozen=True)
class AuthoredProgram:
    slot: int
    record: presets.Record
    key: int
    velocity: int
    auto_level: bool
    identity: tuple


@dataclass(frozen=True)
class AuthoredBank:
    programs: dict[int, AuthoredProgram]
    checks: dict


@dataclass(frozen=True)
class ProgramMeasurement:
    slot: int
    label: str
    engine: str
    level_db: float
    nominal: float
    nominal_rms: float
    audition_peak: float
    stress_peak: int
    stress_limit: int

    @property
    def stress_fraction(self):
        return self.stress_peak / self.stress_limit


@dataclass(frozen=True)
class BuildSummary:
    output: Path
    bank_name: str
    program_count: int
    engines: tuple[str, ...]
    pairs: int
    closest: tuple[tuple[float, int, int], ...]
    min_nominal_db: float
    max_nominal_db: float
    sha256: str
    measurements: tuple[ProgramMeasurement, ...]
    uses_wavetables: bool
    fingerprints: dict

    @property
    def minimum_peak_headroom_db(self):
        return 20 * math.log10(FACTORY_PEAK_MAXIMUM) - self.max_nominal_db

    @property
    def maximum_register_stress(self):
        return max((measurement.stress_fraction for measurement in self.measurements), default=0.0)


def _check(condition, message):
    if not condition:
        raise ValueError(message)


def _number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def _finite_positive(value):
    return _number(value) and math.isfinite(value) and value > 0


def _float32(value):
    return struct.unpack('<f', struct.pack('<f', value))[0]


def spectral_energy(samples, offset):
    """Hann-windowed FFT energy in third-octave bands, excluding DC."""
    spectrum = [complex(samples[offset + i] * HANN[i]) if offset + i < len(samples) else 0j
                for i in BIN_ORDER]
    width = 2
    while width <= FFT_SIZE:
        half = width // 2
        for start in range(0, FFT_SIZE, width):
            for i in range(half):
                left = start + i
                a = spectrum[left]
                b = spectrum[left + half] * TWIDDLES[i * (FFT_SIZE // width)]
                spectrum[left], spectrum[left + half] = a + b, a - b
        width *= 2
    return [sum(abs(value) ** 2 for value in spectrum[a:b]) for a, b in zip(EDGES, EDGES[1:])]


def audition(directory, name):
    fingerprint = []
    for gesture, offsets in PROBES.items():
        samples = array('f')
        samples.frombytes((directory / f'{name}.{gesture}.f32').read_bytes())
        energy = [value for offset in offsets for value in spectral_energy(samples, offset)]
        total = sum(energy)
        _check(total > 0, f'{name} ({gesture}): silent audition render')
        fingerprint.extend(math.sqrt(value / total) for value in energy)
    return fingerprint


def plays_banks(record):
    engine = record.engines[0]
    if engine == 'wavetable':
        return True
    if engine == 'fm':
        return any(record.edits.get((0, field), 'sine') == 'wt' for field in FM_WAVEFORM_FIELDS)
    return False


def _validate_settings(source, context, edits, defaults, oracle):
    unknown = sorted(set(edits) - set(defaults))
    _check(not unknown, f'{source}: {context} unknown fields {unknown}')
    for field, value in list(edits.items()):
        descriptor = oracle.fields[field]
        kind = descriptor['type']
        bounds = descriptor['native']
        if kind == 'enum':
            choices = {choice['name'] for choice in descriptor['choices']}
            _check(isinstance(value, str) and value in choices,
                   f'{source}: {context} invalid enum {field}={value!r}')
        elif kind == 'bool':
            _check(type(value) is bool or (type(value) is int and value in (0, 1)),
                   f'{source}: {context} invalid boolean {field}={value!r}')
            edits[field] = int(value)
        elif kind == 'discrete':
            _check(type(value) is int and bounds['min'] <= value <= bounds['max'],
                   f'{source}: {context} out-of-range {field}={value!r}')
        elif kind == 'continuous':
            _check(_number(value) and bounds['min'] <= value <= bounds['max'],
                   f'{source}: {context} out-of-range {field}={value!r}')
            if descriptor['persistence']['codec'] == 'float32':
                value = _float32(value)
                _check(math.isfinite(value),
                       f'{source}: {context} {field} is not representable as binary32')
                edits[field] = value
        else:
            raise ValueError(f'{source}: {context} unsupported field type {kind!r}')


def _validate_banks(programs, oracle, banks):
    """Every played lane names a supplied bank of a kind its engine accepts and an existing frame."""
    for program in programs.values():
        record = program.record
        values = oracle.sound(record, 0)
        for _, bank_field, frame_field in presets.bank_lanes(record.engines[0], values):
            number, frame = values[bank_field], values[frame_field]
            context = f'slot {program.slot:03} ({record.label}): {bank_field} {number}'
            _check(number in banks, f'{context} is not in the wavetable library')
            bank = banks[number]
            if bank.kind == wavetable_bank.SINGLE:
                _check(frame <= bank.frames, f'{context} has {bank.frames} frames, not {frame}')
            else:
                _check(record.engines[0] != 'fm', f'{context} is MORPH; FM operators play SINGLE banks')


def load_authored(source, oracle, *, checks_override=None):
    source = Path(source)
    sheet = read_json(source)
    _check(isinstance(sheet, dict) and 'programs' in sheet and sheet.keys() <= TOP_LEVEL_KEYS,
           f'{source}: unexpected top-level keys')
    authored_address(source, sheet)
    default_engine = sheet.get('engine', 'fm')
    _check(default_engine in presets.ENGINES, f'{source}: unknown default engine {default_engine!r}')
    envelopes = sheet.get('envelopes', {})
    _check(isinstance(envelopes, dict)
           and all(isinstance(name, str) for name in envelopes)
           and all(isinstance(values, dict) and all(isinstance(field, str) for field in values)
                   for values in envelopes.values()),
           f'{source}: envelopes must map names to field mappings')
    raw_checks = sheet.get('checks', {})
    _check(isinstance(raw_checks, dict) and raw_checks.keys() <= CHECK_KEYS,
           f'{source}: unexpected checks keys')
    checks = {
        'require_full_bank': False,
        'min_distance': MINIMUM_DISTANCE,
        **raw_checks,
        **(checks_override or {}),
    }
    _check(type(checks['require_full_bank']) is bool, f'{source}: require_full_bank must be a bool')
    _check(_number(checks['min_distance']) and 0 <= checks['min_distance'] <= 1,
           f'{source}: min_distance must be a number in 0..1')

    rows = sheet['programs']
    _check(isinstance(rows, list) and len(rows) > 0, f'{source}: programs must be a nonempty list')
    name_width = preset_files.name_bytes(presets.PROGRAM)
    defaults_by_engine = {engine: oracle.sound(presets.Record(presets.PROGRAM, (engine,)), 0)
                          for engine in presets.ENGINES}
    envelope_prefix = 'engine.fm.op1.'
    for envelope_name, envelope in envelopes.items():
        prefixed = {f'{envelope_prefix}{field}': value for field, value in envelope.items()}
        _validate_settings(source, f'envelope {envelope_name!r}', prefixed, defaults_by_engine['fm'], oracle)
        envelopes[envelope_name] = {field[len(envelope_prefix):]: value for field, value in prefixed.items()}
    programs, names, identities = {}, set(), set()
    for row in rows:
        _check(isinstance(row, dict) and row.keys() <= PROGRAM_KEYS, f'{source}: unexpected program keys {row!r}')
        _check('slot' in row and 'name' in row and 'settings' in row,
               f'{source}: program requires slot, name and settings')
        slot = row['slot']
        label = row['name']
        categories = preset_files.local_limits()['program_categories']
        _check(row.get('category') in categories, f'{source}: missing or unknown category for {label}')
        engine = row.get('engine', default_engine)
        key = row.get('key', 60)
        velocity = row.get('velocity', DEFAULT_VELOCITY)
        settings = row['settings']
        _check(type(slot) is int and slot in presets.SLOTS and slot not in programs,
               f'{source}: invalid or duplicate slot {slot!r}')
        _check(isinstance(label, str) and preset_files.valid_name(label, name_width) and label not in names,
               f'{source}: invalid or duplicate program name {label!r}')
        _check(engine in presets.ENGINES, f'{source}: slot {slot} unknown engine {engine!r}')
        _check(type(key) is int and 0 <= key <= 127, f'{source}: slot {slot} invalid key {key!r}')
        _check(type(velocity) is int and 1 <= velocity <= 127, f'{source}: slot {slot} invalid velocity {velocity!r}')
        _check(isinstance(settings, dict) and all(isinstance(field, str) for field in settings),
               f'{source}: slot {slot} settings must be a mapping of field names')

        edits = dict(settings)
        if 'operators' in row:
            _check(engine == 'fm', f'{source}: slot {slot} operators are only valid for fm programs')
            operators = row['operators']
            _check(isinstance(operators, list) and len(operators) == FM_OPERATOR_COUNT,
                   f'{source}: slot {slot} requires {FM_OPERATOR_COUNT} FM operators')
            for index, operator in enumerate(operators, 1):
                _check(isinstance(operator, dict) and all(isinstance(field, str) for field in operator),
                       f'{source}: slot {slot} operator {index} must be a mapping')
                values = {}
                if 'envelope' in operator:
                    env_name = operator['envelope']
                    _check(isinstance(env_name, str) and env_name in envelopes,
                           f'{source}: slot {slot} unknown envelope {env_name!r}')
                    values.update(envelopes[env_name])
                values.update({field: value for field, value in operator.items() if field != 'envelope'})
                operator_edits = {f'engine.fm.op{index}.{field}': value for field, value in values.items()}
                overlap = sorted(edits.keys() & operator_edits.keys())
                _check(not overlap, f'{source}: slot {slot} operator {index} duplicates settings {overlap}')
                edits.update(operator_edits)

        defaults = defaults_by_engine[engine]
        _validate_settings(source, f'slot {slot} ({label})', edits, defaults, oracle)
        auto_level = LEVEL not in edits
        resolved = defaults | edits
        identity = (engine, tuple(sorted((field, value) for field, value in resolved.items() if field != LEVEL)))
        _check(identity not in identities, f'{source}: slot {slot} ({label}) duplicates another program sound')
        identities.add(identity)
        names.add(label)
        record = presets.Record(presets.PROGRAM, (engine,), {(0, field): value for field, value in edits.items()},
                                label=label, category=categories.index(row['category']))
        programs[slot] = AuthoredProgram(slot, record, key, velocity, auto_level, identity)

    if checks['require_full_bank']:
        _check(sorted(programs) == list(presets.SLOTS), f'{source}: expected all {len(presets.SLOTS)} slots')
    return AuthoredBank(programs, checks)


def _reference(reference, oracle):
    """Names and sound identities of one authored bank."""
    other = load_authored(reference, oracle, checks_override={'require_full_bank': False, 'min_distance': 0})
    return ({program.record.label for program in other.programs.values()},
            {program.identity for program in other.programs.values()})


def _check_against_references(authored, references, oracle, loaded):
    """`loaded` keeps reference summaries across the banks of one run."""
    bank_names = {program.record.label for program in authored.programs.values()}
    seen_paths = set()
    for reference in references:
        path = Path(reference)
        resolved = path.resolve()
        _check(resolved not in seen_paths, f'duplicate compare_against reference: {path}')
        seen_paths.add(resolved)
        if resolved not in loaded:
            loaded[resolved] = _reference(reference, oracle)
        names, identities = loaded[resolved]
        duplicate_names = sorted(bank_names & names)
        _check(not duplicate_names, f'duplicate program names against {reference}: {duplicate_names[:5]}')
        collisions = [program.record.label for program in authored.programs.values() if program.identity in identities]
        _check(not collisions, f'duplicate program sounds against {reference}: {collisions[:5]}')


def _prepare_waves(authored, waves, directory, oracle):
    """Return the directory of Wnnn.BIN files for the renders, or None when no Program plays a bank."""
    if not any(plays_banks(program.record) for program in authored.programs.values()):
        return None
    if waves is None:
        waves = directory / 'WAVES'
        banks = wavetable_author.load_manifest(wavetable_author.FACTORY)
        wavetable_bank.write_library(banks, directory)
    else:
        waves = Path(waves)
        banks = {wavetable_bank.bank_number(path): wavetable_bank.verify(path) for path in sorted(waves.glob('W*.BIN'))}
        _check(banks, f'{waves}: no wavetable banks')
    _validate_banks(authored.programs, oracle, banks)
    return waves.resolve()


def _case_readings(case, name):
    gains = next(tuple(map(float, line.split()[1:]))
                 for line in case if line.startswith('G '))
    nominal = gains[-2]
    nominal_rms = gains[-1]
    stress, limit = map(int, next(line for line in case if line.startswith('H ')).split()[1:3])
    return nominal, nominal_rms, stress, limit


def _case_peak(case, name):
    metric = [line for line in case if line.startswith('Q ') and len(line.split()) == 2]
    _check(len(metric) == 1, f'{name}: host did not report one audition peak')
    peak = float(metric[0].split()[1])
    _check(math.isfinite(peak) and peak >= 0, f'{name}: host reported an invalid audition peak')
    return peak


def _render_batch(executable, directory, programs, slots, oracle, arguments, failures, *, peak_only):
    """Yields the rendered slots; slots with host verdicts go to `failures` instead."""
    writes, reads, labels = [], [], {}
    for slot in slots:
        program = programs[slot]
        name = f'{slot:03}.bin'
        labels[name] = f'slot {slot:03} ({program.record.label})'
        writes.extend(oracle.write(name, program.record, slot))
        reads.append(presets.read(name, presets.PROGRAM, slot, key=program.key, velocity=program.velocity,
                                  target=slot % 2, audition=not peak_only, peak=peak_only))
    cases, _ = presets.drive(executable, directory, writes + reads, arguments, allow_repeat=True,
                             labels=labels, failures=failures)
    for slot in slots:
        name = f'{slot:03}.bin'
        if name in cases:
            yield slot, name, cases[name]


def _level_from_measurement(program, nominal, stress, limit, peak, oracle):
    label = program.record.label
    _check(_finite_positive(nominal), f'slot {program.slot:03} ({label}): measured nominal peak {nominal!r} is invalid')
    _check(_finite_positive(stress), f'slot {program.slot:03} ({label}): measured register stress {stress!r} is invalid')
    _check(limit > 1, f'slot {program.slot:03} ({label}): register limit {limit!r} is invalid')
    _check(_finite_positive(peak), f'slot {program.slot:03} ({label}): measured audition peak {peak!r} is invalid')
    gain = min(TARGET_PEAK / nominal, (limit - 1) / stress, AUDITION_PEAK_LIMIT / peak)
    bounds = oracle.fields[LEVEL]['native']
    maximum_gain = 10 ** ((bounds['max'] - MEASUREMENT_LEVEL_DB) / 20)
    minimum_gain = 10 ** ((bounds['min'] - MEASUREMENT_LEVEL_DB) / 20)
    gain = min(max(gain, minimum_gain), maximum_gain)
    _check(math.isfinite(gain) and gain > 0,
           f'slot {program.slot:03} ({label}): calibration gain {gain!r} is outside the bounded range')
    level = MEASUREMENT_LEVEL_DB + 20 * math.log10(gain)
    level = math.floor(level * 10) / 10 + 0.0
    return min(max(level, bounds['min']), bounds['max'])


def distance(first, second):
    """Root mean square of the Hellinger distances for the level-normalized gestures."""
    return math.dist(first, second) / math.sqrt(2 * len(PROBES))


def check_spacing(fingerprints, minimum_distance):
    if len(fingerprints) < 2 or minimum_distance <= 0:
        return 0, ()
    distances = sorted((distance(fingerprints[a], fingerprints[b]), a, b)
                       for a, b in combinations(fingerprints, 2))
    minimum, first, second = distances[0]
    closest = tuple(distances[:5])
    print(f'Closest rendered Programs: {list(closest)}', flush=True)
    _check(minimum >= minimum_distance,
           f'Programs {first:03} and {second:03} are too close ({minimum:.4f} < {minimum_distance})')
    return len(distances), closest


def check_bank_spacing(bank, rendered, references, minimum_distance=MINIMUM_DISTANCE):
    """Reject rendered Programs closer than minimum_distance to same-engine Programs in reference banks."""
    if not rendered or not references:
        return
    pairs = ((distance(fingerprint, theirs), slot, other, other_slot)
             for slot, (engine, fingerprint) in rendered.items()
             for other, library in references.items()
             for other_slot, (other_engine, theirs) in library.items()
             if engine == other_engine)
    nearest = min(pairs, default=None)
    if nearest is None:
        return
    value, slot, other, other_slot = nearest
    _check(value >= minimum_distance, f'bank {bank:03} Program {slot:03} and bank {other:03} Program '
                                      f'{other_slot:03} are too close ({value:.4f} < {minimum_distance})')


def authored_address(source, sheet):
    """Validate and return the optional project and bank numbers of an authored sheet."""
    numbers = sheet.get('project'), sheet.get('bank')
    for number, label, count in zip(numbers, ('project', 'bank'), (preset_files.PROJECT_COUNT, preset_files.BANK_COUNT)):
        _check(number is None or type(number) is int and 0 <= number < count,
               f'{source}: {label} must be an integer in 0..{count - 1}')
    return numbers


def resolve_output(destination, project, bank):
    """A destination file must be a Program bank file; a directory receives the project's bank."""
    if destination.suffix.lower() == '.slt':
        _check(destination.name.upper() == preset_files.kind_file(preset_files.PROGRAM),
               f'Program bank filename must be {preset_files.kind_file(preset_files.PROGRAM)}: {destination.name}')
        return destination
    _check(project is not None, 'supply --project or declare a project number in the source')
    return destination / preset_files.file_name(preset_files.PROGRAM, project, bank)


def _waves_arguments(waves, directory):
    if waves is None:
        return ()
    path = os.path.relpath(waves, directory.resolve()) if waves.drive == directory.drive else str(waves)
    return ('--waves', path)


def _render_measurements(executable, directory, authored, oracle, waves):
    measurements, failures = {}, {}
    slots, arguments = list(authored.programs), _waves_arguments(waves, directory)
    for start in range(0, len(slots), RENDER_BATCH_SIZE):
        batch = slots[start:start + RENDER_BATCH_SIZE]
        for slot, _, case in _render_batch(executable, directory, authored.programs, batch, oracle,
                                           arguments, failures, peak_only=True):
            program = authored.programs[slot]
            nominal, nominal_rms, stress, limit = _case_readings(case, f'{slot:03}.bin')
            peak = _case_peak(case, f'{slot:03}.bin')
            measurements[slot] = ProgramMeasurement(
                slot, program.record.label, program.record.engines[0],
                float(program.record.edits.get((0, LEVEL), oracle.fields[LEVEL]['defaults'][presets.CONTEXT[
                    program.record.engines[0]]])),
                nominal, nominal_rms, peak, stress, limit)
    _check(not failures, presets.render_failure_report(failures))
    return measurements


def measure(source, *, waves=None, checks_override=None, compare_against=()):
    """Render authored Programs once without changing their levels or writing a bank."""
    source = Path(source)
    oracle = presets.Oracle(*parameters.inputs())
    authored = load_authored(source, oracle, checks_override=checks_override)
    _check_against_references(authored, compare_against, oracle, {})
    build_targets('preset_host')
    executable = ROOT / 'build/host-tests' / ('preset_host' + toolchain.host_executable_suffix())
    with TemporaryDirectory(prefix='slate-bank-measure-') as temporary:
        directory = Path(temporary)
        waves = _prepare_waves(authored, waves, directory, oracle)
        for program in authored.programs.values():
            if program.auto_level:
                program.record.edits[0, LEVEL] = MEASUREMENT_LEVEL_DB
        return _render_measurements(executable, directory, authored, oracle, waves)


def _calibrate_batch(task):
    """Set automatic levels, then render, check and fingerprint one batch of Programs."""
    executable, directory, programs, oracle, arguments, fingerprinted = task
    failures, rows = {}, []
    auto_slots = [slot for slot, program in programs.items() if program.auto_level]
    for slot in auto_slots:
        programs[slot].record.edits[0, LEVEL] = MEASUREMENT_LEVEL_DB
    if auto_slots:
        for slot, name, case in _render_batch(executable, directory, programs, auto_slots, oracle, arguments, failures,
                                              peak_only=True):
            nominal, _, stress, limit = _case_readings(case, name)
            programs[slot].record.edits[0, LEVEL] = _level_from_measurement(
                programs[slot], nominal, stress, limit, _case_peak(case, name), oracle)
    for slot, name, case in _render_batch(executable, directory, programs, list(programs), oracle, arguments, failures,
                                          peak_only=not fingerprinted):
        record = programs[slot].record
        wire = (directory / name).read_bytes()
        _check(wire == presets.frame(presets.PROGRAM, oracle.payload(record), slot, label=record.label, category=record.category),
               f'slot {slot:03} ({record.label}): encoded record mismatch')
        presets.check_semantics(case, oracle.semantic(record), name)
        nominal, nominal_rms, stress, limit = _case_readings(case, name)
        peak = _case_peak(case, name)
        fingerprint = audition(directory, name) if fingerprinted else None
        _check(FACTORY_PEAK_MINIMUM <= nominal <= FACTORY_PEAK_MAXIMUM,
               f'slot {slot:03} ({record.label}): nominal peak {nominal:.4f} outside factory band')
        _check(stress <= limit and peak <= AUDITION_PEAK_LIMIT + 0.0001,
               f'slot {slot:03} ({record.label}): stress {stress}/{limit} or audition peak {peak:.4f} too high')
        level = record.edits.get((0, LEVEL))
        measurement = ProgramMeasurement(
            slot, record.label, record.engines[0],
            float(oracle.fields[LEVEL]['defaults'][presets.CONTEXT[record.engines[0]]] if level is None else level),
            nominal, nominal_rms, peak, stress, limit)
        rows.append((slot, level, wire, fingerprint, measurement))
    return rows, failures


def build(source, output, *, waves=None, checks_override=None,
          compare_against=(), references=None):
    """Validate, calibrate, audition and write one sector-aligned Program bank."""
    source = Path(source)
    output = Path(output)
    oracle = presets.Oracle(*parameters.inputs())
    authored = load_authored(source, oracle, checks_override=checks_override)
    _check_against_references(authored, compare_against, oracle, {} if references is None else references)

    bank_file = preset_files.kind_file(preset_files.PROGRAM)
    build_targets('preset_host')

    executable = ROOT / 'build/host-tests' / ('preset_host' + toolchain.host_executable_suffix())
    assembled = preset_files.SlotFile.empty(bank_file)
    fingerprints, peaks, measurements, failures = {}, [], {}, {}
    with TemporaryDirectory(prefix='slate-bank-') as temporary:
        directory = Path(temporary)
        waves = _prepare_waves(authored, waves, directory, oracle)
        slots, arguments = list(authored.programs), _waves_arguments(waves, directory)
        tasks = [(executable, directory, {slot: authored.programs[slot] for slot in slots[start:start + RENDER_BATCH_SIZE]},
                  oracle, arguments, authored.checks['min_distance'] > 0)
                 for start in range(0, len(slots), RENDER_BATCH_SIZE)]
        for rows, batch_failures in parallel.map_ordered(_calibrate_batch, tasks):
            failures.update(batch_failures)
            for slot, level, wire, fingerprint, measurement in rows:
                if level is not None:
                    authored.programs[slot].record.edits[0, LEVEL] = level
                assembled.import_record(slot, wire)
                if fingerprint is not None:
                    fingerprints[slot] = fingerprint
                peaks.append(measurement.nominal)
                measurements[slot] = measurement

    _check(not failures, presets.render_failure_report(failures))
    pairs, closest = check_spacing(fingerprints, authored.checks['min_distance'])
    output.parent.mkdir(parents=True, exist_ok=True)
    assembled.save(output)
    _check(preset_files.SlotFile.load(output).records == assembled.records,
           f'{output}: reopened bank differs from saved records')
    digest = sha256(output.read_bytes()).hexdigest()
    engines = tuple(sorted({program.record.engines[0] for program in authored.programs.values()}))
    summary = BuildSummary(output, bank_file, len(authored.programs), engines, pairs, closest,
                           20 * math.log10(min(peaks)), 20 * math.log10(max(peaks)), digest,
                           tuple(measurements[slot] for slot in sorted(measurements)), waves is not None,
                           fingerprints)
    print(f'PASS {summary.bank_name}: {summary.program_count} Programs ({", ".join(summary.engines)}), '
          f'{summary.pairs} audio pairs, nominal {summary.min_nominal_db:.2f} to {summary.max_nominal_db:.2f} dBFS, '
          f'SHA-256 {summary.sha256}', flush=True)
    return summary
