# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Independent preset record model, codec oracle and preset_host protocol driver."""

from dataclasses import dataclass, field
import json
import struct
import subprocess
from zlib import crc32

from slate_tools.common import preset_files
from slate_tools.generation.fm_algorithms import OPERATORS as FM_OPERATOR_COUNT
from slate_tools.generation.parameter_validation import ENGINE_NAMES as ENGINES, compatible_engines
from slate_tools.generation.preset_bindings import EUCLIDEAN_RHYTHM

_LIMITS = preset_files.local_limits()
_RECORD_KINDS = _LIMITS['record_kinds']
_SCALAR_CODECS = _LIMITS['scalar_codecs']
PROGRAM = _RECORD_KINDS['program']
PROJECT = _RECORD_KINDS['project']
CONFIG = _RECORD_KINDS['config']
ACID_PATTERN = _RECORD_KINDS['acid_pattern']
LINEAR_PATTERN = _RECORD_KINDS['linear_pattern']
EUCLIDEAN_PATTERN = _RECORD_KINDS['euclidean_pattern']
ACID_POSITIONS = _LIMITS['acid_pitch_positions']
ACID_WORKING_SLOTS = _LIMITS['acid_working_slot_count']
COMPLETE, BAD_FRAME, BAD_CRC, UNSUPPORTED, BAD_PAYLOAD = 2, 3, 4, 5, 6
SHARED = 2
PORTABLE_HEADER_BYTES = struct.calcsize('<4sHBBII')
CONTEXT = {'sub': 'sub.neutral', 'acid': 'acid.initial', 'wavetable': 'wavetable.neutral', 'fm': 'fm.neutral',
           'kick': 'kick.neutral'}
SELECTOR = 'engine.selector.engine'
BANKS = ('engine.wt.osc1.bank', 'engine.wt.osc2.bank')
SLOTS = range(1, _LIMITS['slot_max'] + 1)
WT_BANK_FIELDS = {oscillator: (f'engine.wt.osc{oscillator}.bank', f'engine.wt.osc{oscillator}.frame')
                  for oscillator in (1, 2)}


def bank_lanes(engine, values):
    """Yield (label, bank field, frame field) of every oscillator or operator that plays a wavetable bank."""
    if engine == 'wavetable':
        for oscillator, fields in WT_BANK_FIELDS.items():
            yield f'OSC{oscillator}', *fields
    elif engine == 'fm':
        for index in range(1, FM_OPERATOR_COUNT + 1):
            if values[f'engine.fm.op{index}.waveform'] == 'wt':
                yield f'OP{index}', f'engine.fm.op{index}.bank', f'engine.fm.op{index}.frame'


def frame(kind, payload, slot, *, portable=False, version=1, label="INIT", category=0):
    if kind == PROGRAM:
        width = preset_files.local_limits()['program_name_bytes']
        if not (0 < len(label) <= width and label[0] != ' ' and label.isascii() and label.isprintable()):
            raise ValueError('invalid Program name')
        payload = label.encode('ascii').ljust(width, b'\0') + bytes([category]) + payload
    if kind in (ACID_PATTERN, LINEAR_PATTERN, EUCLIDEAN_PATTERN) and not portable:
        width = preset_files.local_limits()['pattern_name_bytes']
        if not (0 < len(label) <= width and label[0] != ' ' and label.isascii() and label.isprintable()):
            raise ValueError('invalid Pattern name')
        payload = label.encode('ascii').ljust(width, b'\0') + payload
    if portable:
        prefix = struct.pack('<4sHBBI', b'SLPO', version, kind, 0, len(payload))
    else:
        prefix = struct.pack('<4sHBBHHI', b'SLTR', version, kind, 0, slot, 0, len(payload))
    return prefix + struct.pack('<I', crc32(prefix + payload)) + payload


@dataclass
class Record:
    kind: int
    engines: tuple = ()
    edits: dict = field(default_factory=dict)
    phrases: tuple = ((), ())
    label: str = 'INIT'
    category: int = 0
    acid_working: tuple = ()
    pattern_payload: bytes = b''
    # Euclidean COND codes and velocities per target; empty means every step keeps the default.
    conditions: tuple = ()
    velocities: tuple = ()


def longest_choices(oracle, values):
    for name, value in values.items():
        if isinstance(value, str):
            yield name, max((choice['name'] for choice in oracle.fields[name]['choices']), key=len)


class Oracle:
    """Encode records from generated descriptors."""

    def __init__(self, definition, ledger):
        self.fields = {p['name']: p for p in definition['parameters']}
        issued = [e['name'] for e in ledger['events']
                  if e['space'] == 'persistence' and e['action'] == 'allocate']
        self.ids = {name: identity for identity, name in enumerate(issued)}

    def values(self, scope, owner, context, record, target, engine=None):
        return {name: record.edits.get((target, name), p['defaults'][context])
                for name, p in self.fields.items()
                if p['persistence']['scope'] == scope and p['owner'] == owner
                and (engine is None or (engine in p['engines'] and name != SELECTOR))}

    def sound(self, record, target):
        engine = record.engines[target]
        return self.values('timbre_sound', 'timbre', CONTEXT[engine], record, target, engine)

    def rhythm(self, record):
        project = self.values('project', 'performance', 'a', record, 0)
        return {name: project[name] for name in EUCLIDEAN_RHYTHM}

    def default_condition(self, name='euclidean.step_condition'):
        parameter = self.fields[name]
        return next(index for index, choice in enumerate(parameter['choices'])
                    if choice['name'] == parameter['defaults']['a'])

    def condition_codes(self, record, target):
        """One COND code per Euclidean step; unset steps take the generated default."""
        count = preset_files.local_limits()['euclidean_cell_count']
        codes = record.conditions[target] if record.conditions else ()
        return tuple(codes) + (self.default_condition(),) * (count - len(codes))

    def velocity_codes(self, record, target):
        """One velocity per Euclidean step; unset steps take the generated default."""
        count = preset_files.local_limits()['euclidean_cell_count']
        velocities = record.velocities[target] if record.velocities else ()
        return tuple(velocities) + (self.fields['euclidean.step_velocity']['defaults']['a'],) * (count - len(velocities))

    def cells(self, record, target):
        """Each Euclidean step's COND code, then its velocity."""
        return bytes(byte for cell in zip(self.condition_codes(record, target), self.velocity_codes(record, target))
                     for byte in cell)

    def lists(self, record):
        if record.kind == PROJECT:
            scope, owner = 'project', 'performance'
        else:
            scope, owner = 'system_config', 'system'
        return (self.values(scope, 'global', 'startup', record, SHARED),
                *(self.values(scope, owner, context, record, i) for i, context in enumerate(('a', 'b'))))

    def scalar(self, name, value):
        codec = self.fields[name]['persistence']['codec']
        tag = _SCALAR_CODECS[codec]
        if codec == 'float32':
            data = struct.pack('<f', value)
        elif codec == 'int32':
            data = struct.pack('<i', value)
        elif codec == 'asset_ref':
            data = struct.pack('<B', value)
        else:
            assert codec == 'enum_token'
            data = value.encode('ascii')
        return struct.pack('<HBB', self.ids[name], tag, len(data)) + data

    def scalar_list(self, values):
        return struct.pack('<H', len(values)) + b''.join(
            self.scalar(name, values[name])
            for name in sorted(values, key=self.ids.__getitem__))

    def program(self, record, target):
        return self.scalar(SELECTOR, record.engines[target]) + self.scalar_list(self.sound(record, target))

    def default_acid_pattern(self):
        values = []
        for name in ('acid.pitch_note', 'acid.pitch_octave', 'acid.pitch_accent',
                     'acid.pitch_slide', 'acid.time_kind', 'acid.length', 'acid.meter', 'acid.grid'):
            parameter = self.fields[name]
            value = parameter['defaults']['a']
            if parameter['type'] == 'enum':
                value = next(index for index, choice in enumerate(parameter['choices']) if choice['name'] == value)
            values.append(value)
        note, octave, accent, slide, timing, length, meter, grid = values
        pitch = bytes([preset_files.pack_acid_pitch(note, octave, accent, slide)]) * ACID_POSITIONS
        return pitch + bytes([timing]) * ACID_POSITIONS + bytes((length, meter, grid))

    @staticmethod
    def acid_pattern_vector(target, slot, active=False, condition_codes=1):
        """A varied pattern; its NOTE steps cycle through `condition_codes` COND codes above the kind bits."""
        pitches = bytes(preset_files.pack_acid_pitch(
                            (position + slot + target + int(active)) % 13,
                            (position * 3 + slot + target) % 4,
                            (position + slot) % 2,
                            (position * 5 + target) % 2)
                        for position in range(ACID_POSITIONS))
        timing = bytes(preset_files.pack_step_code((position + slot + target + int(active)) % 3,
                                                   (position * 5 + slot + target) % condition_codes)
                       for position in range(ACID_POSITIONS))
        return pitches + timing + bytes((ACID_POSITIONS, 1, 1))

    def acid_working(self, record, target):
        if record.acid_working:
            return record.acid_working[target]
        return tuple(self.default_acid_pattern() for _ in range(ACID_WORKING_SLOTS))

    def payload(self, record):
        if record.kind == PROGRAM:
            return self.program(record, 0)
        if record.kind == ACID_PATTERN:
            return record.pattern_payload or self.default_acid_pattern()
        if record.kind == LINEAR_PATTERN:
            return self.phrase(record.phrases[0])
        if record.kind == EUCLIDEAN_PATTERN:
            return self.scalar_list(self.rhythm(record)) + self.cells(record, 0)
        common, *parts = self.lists(record)
        result = self.scalar_list(common)
        for target, values in enumerate(parts):
            if record.kind == CONFIG:
                result += self.scalar_list(values)
                continue
            sound = self.program(record, target)
            phrase = record.phrases[target]
            result += (struct.pack('<H', len(sound)) + sound + self.scalar_list(values) +
                       self.cells(record, target) + self.phrase(phrase))
            for pattern in self.acid_working(record, target):
                result += pattern
        return result

    def step_condition(self, step):
        """The COND code of a (kind, offset, velocity[, COND]) step."""
        return step[3] if len(step) > 3 else self.default_condition('linear.step_condition')

    def phrase(self, steps):
        """Wire steps: kind in the low bits, COND above them."""
        result = bytes([len(steps)])
        for step in steps:
            kind, offset, velocity = step[:3]
            result += bytes([preset_files.pack_step_code({'note': 0, 'rest': 1, 'tie': 2}[kind],
                                                         self.step_condition(step))])
            result += struct.pack('<bB', offset, velocity)
        return result

    def step_line(self, target, step):
        return f'S {target} {" ".join(map(str, (*step[:3], self.step_condition(step))))}'

    def condition_line(self, record, target):
        return f'K {target} {" ".join(map(str, self.condition_codes(record, target)))}'

    def velocity_line(self, record, target):
        return f'U {target} {" ".join(map(str, self.velocity_codes(record, target)))}'

    def text_value(self, name, value):
        if self.fields[name]['type'] == 'continuous':
            return str(struct.unpack('<I', struct.pack('<f', value))[0])
        return str(value)

    def semantic(self, record, portable=False):
        lines = {f'E {i} {engine}' for i, engine in enumerate(record.engines)}
        if record.kind == ACID_PATTERN:
            lines.add(f'N {"Untitled" if portable else record.label}')
            lines.add(f'P {(record.pattern_payload or self.default_acid_pattern()).hex()}')
            return lines, []
        if record.kind == EUCLIDEAN_PATTERN:
            lines.add(f'N {"Untitled" if portable else record.label}')
            lines.update(f'V 0 {name} {self.text_value(name, value)}' for name, value in self.rhythm(record).items())
            lines.add(self.condition_line(record, 0))
            lines.add(self.velocity_line(record, 0))
            return lines, []
        if record.kind == LINEAR_PATTERN:
            lines.add(f'N {"Untitled" if portable else record.label}')
            lines.add(f'L 0 {len(record.phrases[0])}')
            return lines, [self.step_line(0, step) for step in record.phrases[0]]
        lists = [(i, self.sound(record, i)) for i, _ in enumerate(record.engines)]
        if record.kind != PROGRAM:
            common, a, b = self.lists(record)
            lists.extend(((SHARED, common), (0, a), (1, b)))
        for target, values in lists:
            lines.update(f'V {target} {name} {self.text_value(name, value)}' for name, value in values.items())
        steps = []
        if record.kind == PROJECT:
            for target, steps in enumerate(record.phrases):
                lines.add(f'L {target} {len(steps)}')
            steps = [self.step_line(target, step) for target, phrase in enumerate(record.phrases) for step in phrase]
            lines.update(self.condition_line(record, target) for target in range(2))
            lines.update(self.velocity_line(record, target) for target in range(2))
            for target in range(2):
                lines.update(f'Q {target} {slot} {pattern.hex()}'
                             for slot, pattern in enumerate(self.acid_working(record, target)))
        return lines, steps

    def write(self, name, record, slot, portable=False):
        a, b = (*record.engines, *ENGINES)[:2]
        lengths = [len(p) for p in record.phrases]
        yield f'W {name} {record.kind} {int(portable)} {slot} {a} {b} {len(record.edits)} {lengths[0]} {lengths[1]} {json.dumps(record.label)} {record.category}'
        yield from (f'{target} {parameter} {self.text_value(parameter, value)}'
                    for (target, parameter), value in record.edits.items())
        for target in range(2 if record.kind == PROJECT else int(record.kind == EUCLIDEAN_PATTERN)):
            yield ' '.join(map(str, self.condition_codes(record, target)))
            yield ' '.join(map(str, self.velocity_codes(record, target)))
        yield from (' '.join(map(str, (*step[:3], self.step_condition(step))))
                    for phrase in record.phrases for step in phrase)
        if record.kind == PROJECT:
            for target in range(2):
                yield from (pattern.hex() for pattern in self.acid_working(record, target))
        elif record.kind == ACID_PATTERN:
            yield (record.pattern_payload or self.default_acid_pattern()).hex()


def read(name, kind, slot, *, portable=False, result=COMPLETE, key=-1, velocity=0, target=0,
         audition=False, peak=False):
    if audition and peak:
        raise ValueError('audition and peak-only reads are mutually exclusive')
    command = 'Q' if peak else ('P' if audition else 'R')
    return f'{command} {name} {kind} {int(portable)} {slot} {result} {key} {velocity} {target}'


def render_failure_report(failures):
    return f'{len(failures)} preset(s) failed rendering:\n' + '\n'.join(
        f'  {name}: {reason}' for name, reasons in failures.items() for reason in reasons)


def drive(executable, directory, commands, arguments=(), *, allow_repeat=False, labels=None, failures=None):
    """Runs the host. F verdicts, named by `labels`, merge into `failures` or raise together."""
    result = subprocess.run([executable, *arguments], cwd=directory, input='\n'.join(commands) + '\n',
                            encoding='utf-8', capture_output=True, timeout=90)
    if result.returncode:
        raise RuntimeError(f'preset host failed ({result.returncode})\n{result.stderr}\n{result.stdout[-2048:]}')
    cases, bounds, failed = {}, {}, {}
    for line in result.stdout.splitlines():
        tag, data = line.split(' ', maxsplit=1)
        if tag in ('M', 'B'):
            bounds[tag] = list(map(int, data.split()))
        elif tag == 'C':
            if not allow_repeat:
                assert data not in cases, data
            name, case = data, cases.setdefault(data, [])
        elif tag == 'F':
            failed.setdefault(name, {})[data] = None
        else:
            case.append(line)
    named = {(labels or {}).get(name, name): reasons for name, reasons in failed.items()}
    if failures is None:
        if named:
            raise RuntimeError(render_failure_report(named))
    else:
        for name, reasons in named.items():
            failures.setdefault(name, {}).update(reasons)
        for name in failed:
            del cases[name]
    return cases, bounds


def _metric(line):
    parts = line.split()
    return parts[0] == 'Q' and len(parts) == 2


def check_semantics(actual, expected, name):
    scalars = [line for line in actual if line[0] not in ('A', 'G', 'H', 'S') and not _metric(line)]
    assert len(scalars) == len(set(scalars)), name
    fields, steps = expected
    assert set(scalars) == fields, (name, set(scalars) ^ fields)
    assert [line for line in actual if line.startswith('S ')] == steps, name
