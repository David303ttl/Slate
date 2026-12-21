# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Authored melodic and rhythm libraries encoded with the current preset contracts."""

from dataclasses import dataclass
from pathlib import Path
import re
from tempfile import TemporaryDirectory

from slate_tools.build import host, toolchain
from slate_tools.common import preset_files
from slate_tools.common.files import read_json
from slate_tools.common.paths import ROOT
from slate_tools.generation import parameters
from slate_tools.images.preset_oracle import Oracle, Record, check_semantics, drive, read

CATALOG = ROOT / 'definitions/presets/patterns.json'
ROOT_KEY = 48  # C3 in Slate's panel octave notation.
SEMITONES_PER_OCTAVE = 12
ACID_CAPACITY = preset_files.local_limits()['acid_pitch_positions']
ACID_RANGE = (ROOT_KEY - SEMITONES_PER_OCTAVE, ROOT_KEY + 2 * SEMITONES_PER_OCTAVE)
LINEAR_RANGE = (ROOT_KEY - 2 * SEMITONES_PER_OCTAVE, ROOT_KEY + 3 * SEMITONES_PER_OCTAVE)
NOTE_NAMES = {'C': 0, 'D': 2, 'E': 4, 'F': 5, 'G': 7, 'A': 9, 'B': 11}
NOTE = re.compile(r'([A-G])([#b]?)([1-6])([!.]?)(~?)(?:@(\d:\d|\d{1,2}%))?')
GHOST_VELOCITY, PLAIN_VELOCITY, ACCENT_VELOCITY = 52, 88, 118


@dataclass(frozen=True)
class Step:
    kind: str
    key: int = ROOT_KEY
    accent: bool = False
    slide: bool = False
    ghost: bool = False
    condition: str = ''


def _require(condition, message):
    if not condition:
        raise ValueError(f'{CATALOG.name}: {message}')


def _integer(value, minimum, maximum, name):
    _require(type(value) is int and minimum <= value <= maximum, f'invalid {name}: {value!r}')
    return value


def _name(value):
    _require(isinstance(value, str) and preset_files.valid_name(
        value, preset_files.local_limits()['pattern_name_bytes']), f'invalid name: {value!r}')
    return value


def _condition_name(text):
    """The generated COND choice named by A:B or P%, empty when unconditional."""
    if not text:
        return ''
    if text.endswith('%'):
        return f'chance_{text[:-1]}'
    loop, total = text.split(':')
    return f'loop_{loop}_of_{total}'


def _choice(oracle, field, token):
    choices = [value['name'] for value in oracle.fields[field]['choices']]
    _require(token in choices, f'invalid {field}: {token!r}')
    return choices.index(token)


def parse_steps(text, transpose=0, *, linear=False):
    """Read panel-octave notes, - REST and _ TIE; ! Accent and ~ outgoing Slide (ACID).

    LINEAR notes take ! Accent or . Ghost. A note of either kind takes an optional @A:B or @P% COND.
    """
    _require(isinstance(text, str), 'steps must be text')
    low, high = LINEAR_RANGE if linear else ACID_RANGE
    result = []
    for token in text.split():
        if token in ('-', '_'):
            kind = 'rest' if token == '-' else 'tie'
            _require(kind != 'tie' or (result and result[-1].kind != 'rest'), 'TIE after silence')
            _require(kind != 'tie' or not result[-1].condition, 'TIE after conditional note')
            result.append(Step(kind))
            continue
        match = NOTE.fullmatch(token)
        _require(match is not None, f'invalid note: {token!r}')
        letter, accidental, octave, mark, slide, condition = match.groups()
        _require(not (slide and linear), f'Slide is ACID only: {token!r}')
        _require(not (mark == '.' and not linear), f'Ghost is LINEAR only: {token!r}')
        key = ((int(octave) + 1) * SEMITONES_PER_OCTAVE + NOTE_NAMES[letter] +
               {'': 0, '#': 1, 'b': -1}[accidental] + transpose)
        _require(low <= key <= high, f'note outside the {"LINEAR" if linear else "ACID"} range: {token!r}')
        result.append(Step('note', key, mark == '!', bool(slide), mark == '.', _condition_name(condition)))
    _require(1 <= len(result) <= ACID_CAPACITY, 'phrase length outside 1..64')
    _require(any(step.kind == 'note' for step in result), 'playable phrase needs a NOTE')
    return tuple(result)


def acid_payload(steps, oracle, *, meter='four_four', grid='straight'):
    def choice(field, token):
        return _choice(oracle, field, token)

    base = choice('acid.pitch_octave', 'base')
    pitches = bytearray([preset_files.pack_acid_pitch(0, base, False, False)] * ACID_CAPACITY)
    timing = bytearray([choice('acid.time_kind', 'note')] * ACID_CAPACITY)
    pitch_index = 0
    default = oracle.fields['acid.time_condition']['defaults']['a']
    for index, step in enumerate(steps):
        timing[index] = preset_files.pack_step_code(choice('acid.time_kind', step.kind),
                                                    choice('acid.time_condition', step.condition or default))
        if step.kind == 'note':
            offset = step.key - ROOT_KEY
            octave, note = divmod(offset, SEMITONES_PER_OCTAVE)
            # Upper C belongs to the preceding octave's inclusive note range.
            if octave == 2:
                octave, note = 1, SEMITONES_PER_OCTAVE
            octave_token = {-1: 'minus_one', 0: 'base', 1: 'plus_one'}[octave]
            pitches[pitch_index] = preset_files.pack_acid_pitch(
                note, choice('acid.pitch_octave', octave_token), step.accent, step.slide)
            pitch_index += 1
    return bytes(pitches + timing) + bytes((len(steps), choice('acid.meter', meter), choice('acid.grid', grid)))


def linear_steps(steps, oracle):
    field = 'linear.step_condition'
    default = oracle.fields[field]['defaults']['a']
    return tuple((step.kind, step.key - ROOT_KEY,
                  ACCENT_VELOCITY if step.accent else GHOST_VELOCITY if step.ghost else PLAIN_VELOCITY,
                  _choice(oracle, field, step.condition or default))
                 for step in steps)


def _named_payload(kind, name, payload):
    width = preset_files.name_bytes(kind)
    return name.encode('ascii').ljust(width, b'\0') + payload


def _rows(rows, required, optional, label):
    """Validate one bank's slot rows: fields, slot range and unique slots and names."""
    seen_slots, names = set(), set()
    for row in rows:
        _require(required <= set(row) <= required | optional, f'invalid {label} fields')
        slot = _integer(row['slot'], 1, preset_files.local_limits()['slot_max'], f'{label} slot')
        name = _name(row['name'])
        _require(slot not in seen_slots and name not in names, f'duplicate {label} slot or name')
        seen_slots.add(slot)
        names.add(name)
        yield slot, name, row


def _steps(table, row, key, *, linear):
    _require(row[key] in table, f'unknown {key}: {row[key]!r}')
    steps = parse_steps(table[row[key]], _integer(row.get('transpose', 0), -12, 12, 'transpose'), linear=linear)
    steps *= _integer(row.get('repeat', 1), 1, 4, 'repeat')
    _require(len(steps) <= ACID_CAPACITY, 'repeated phrase exceeds 64 events')
    return steps


def load(project, source=CATALOG, *, records=None):
    """Validate authored banks and return their addressable SlotFiles keyed by project, bank and kind."""
    sheet = read_json(source)
    _require(isinstance(sheet, dict) and set(sheet) == {'acid', 'linear', 'banks'}, 'expected acid, linear and banks')
    _integer(project, 0, preset_files.PROJECT_COUNT - 1, 'project')
    oracle = Oracle(*parameters.inputs())
    kinds = {entry['key']: kind for kind, entry in preset_files.pattern_kinds().items()}
    for name in ('acid', 'linear'):
        _require(isinstance(sheet[name], dict), f'{name} must be an object')
        for text in sheet[name].values():
            parse_steps(text, linear=name == 'linear')
    files, seen_banks = {}, set()
    for bank in sheet['banks']:
        _require(set(bank) == {'bank', 'acid', 'linear', 'rhythms'}, 'invalid bank fields')
        number = _integer(bank['bank'], 0, preset_files.local_limits()['bank_count'] - 1, 'bank')
        _require(number not in seen_banks, f'duplicate bank {number}')
        seen_banks.add(number)
        contents = {kind: preset_files.SlotFile.empty(preset_files.kind_file(kind))
                    for kind in kinds.values()}

        def store(kind, slot, name, payload, record):
            contents[kind].put(slot, _named_payload(kind, name, payload))
            if records is not None:
                records[project, number, kind, slot] = record

        kind = kinds['acid_pattern']
        for slot, name, row in _rows(bank['acid'], {'slot', 'name', 'motif'},
                                     {'transpose', 'repeat', 'meter', 'grid'}, 'pattern'):
            acid = acid_payload(_steps(sheet['acid'], row, 'motif', linear=False), oracle,
                                meter=row.get('meter', 'four_four'), grid=row.get('grid', 'straight'))
            store(kind, slot, name, acid, Record(kind, pattern_payload=acid, label=name))
        kind = kinds['linear_pattern']
        for slot, name, row in _rows(bank['linear'], {'slot', 'name', 'phrase'}, {'transpose', 'repeat'}, 'phrase'):
            phrase = Record(kind, phrases=(linear_steps(_steps(sheet['linear'], row, 'phrase', linear=True), oracle), ()),
                            label=name)
            store(kind, slot, name, oracle.payload(phrase), phrase)
        kind = kinds['euclidean_pattern']
        for slot, name, row in _rows(bank['rhythms'], {'slot', 'name', 'steps', 'pulses', 'rotation'},
                                     {'division', 'density_lock'}, 'rhythm'):
            steps = _integer(row['steps'], 1, ACID_CAPACITY, 'rhythm steps')
            pulses = _integer(row['pulses'], 0, steps, 'rhythm pulses')
            rotation = _integer(row['rotation'], 0, steps - 1, 'rhythm rotation')
            lock = row.get('density_lock', True)
            _require(type(lock) is bool, 'density_lock must be boolean')
            division = row.get('division', 'fraction_1_16')
            _require(division in {choice['name'] for choice in oracle.fields['euclidean.source_division']['choices']},
                     f'invalid rhythm division: {division!r}')
            edits = {f'euclidean.{key}': value for key, value in {
                'steps': steps, 'pulses': pulses, 'rotation': rotation, 'density_lock': int(lock),
                'reference_steps': steps, 'reference_pulses': pulses, 'source_division': division}.items()}
            record = Record(kind, edits={(0, key): value for key, value in edits.items()}, label=name)
            store(kind, slot, name, oracle.payload(record), record)
        populated = {kind: file for kind, file in contents.items() if any(file.records)}
        _require(populated, f'empty Pattern bank {number}')
        files.update({(project, number, kind): file for kind, file in populated.items()})
    return files


def output_paths(project, source=CATALOG):
    return [preset_files.file_name(kind, owner, bank) for owner, bank, kind in load(project, source)]


def stage(project, staged, directory, source=CATALOG):
    """Write the libraries into a scratch factory tree and record their SLATE-relative paths."""
    for (owner, bank, kind), file in load(project, source).items():
        relative = preset_files.file_name(kind, owner, bank)
        path = Path(directory) / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        file.save(path)
        staged[relative] = path


def verify_native_files(project, staged, source=CATALOG):
    """Prove every native library record matches production writes and semantic readback."""
    records = {}
    load(project, source, records=records)
    if not records:
        return
    oracle = Oracle(*parameters.inputs())
    host.build_targets('preset_host')
    executable = ROOT / 'build/host-tests' / ('preset_host' + toolchain.host_executable_suffix())
    with TemporaryDirectory(prefix='slate-pattern-codec-') as temporary:
        directory = Path(temporary)
        writes, reads, expected = [], [], {}
        for (owner, bank, kind, slot), record in records.items():
            name = f'{owner}-{bank}-{kind}-{slot}.slt'
            writes.extend(oracle.write(name, record, slot))
            reads.append(read(name, kind, slot))
            relative = preset_files.file_name(kind, owner, bank)
            expected[name] = preset_files.SlotFile.load(staged[relative]).export_record(slot)
        drive(executable, directory, writes)
        cases, _ = drive(executable, directory, reads)
        for address, record in records.items():
            owner, bank, kind, slot = address
            name = f'{owner}-{bank}-{kind}-{slot}.slt'
            _require((directory / name).read_bytes() == expected[name], f'production codec differs: {name}')
            check_semantics(cases[name], oracle.semantic(record), name)
    print(f'PASS factory Pattern codec: {len(records)} exact writes and semantic readbacks')
