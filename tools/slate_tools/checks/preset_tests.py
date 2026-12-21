# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Independent preset wire vectors and codec checks."""

from copy import deepcopy
from hashlib import sha256
from itertools import product
import json
import math
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
from zlib import crc32

from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT
from slate_tools.common import preset_files
from slate_tools.generation import parameters
from slate_tools.generation.parameter_rendering import DIRECTORY, render
from slate_tools.generation.parameter_validation import ENGINE_SELECTOR, ParameterError, validate
from slate_tools.generation.wavetable_format import FORMAT
from slate_tools.images import project_files, wavetable_bank
from slate_tools.images.preset_oracle import (
    ACID_PATTERN, BAD_CRC, BAD_FRAME, BAD_PAYLOAD, BANKS, CONFIG, ENGINES,
    EUCLIDEAN_PATTERN, LINEAR_PATTERN, PROJECT, PORTABLE_HEADER_BYTES, PROGRAM, SELECTOR, SHARED, UNSUPPORTED, Oracle, Record, compatible_engines,
    check_semantics, drive, frame, longest_choices, read,
)

from slate_tools.checks.preset_fixtures import (
    LOCAL_SYNTHETIC, MAX_SLOT, PORTABLE_SYNTHETIC, PROJECT_MAX, PROJECT_SLOT, SLOTS,
)


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + '\n', encoding='utf-8', newline='\n')


def vectors(oracle, directory):
    writes, reads, expected, exact = [], [], {}, {}
    expected_maxima = {}

    def add(name, record, slot, portable=False):
        payload = oracle.payload(record)
        source = f'{name}.reference'
        encoded = f'{name}.encoded'
        wire = frame(record.kind, payload, slot, portable=portable, label=record.label, category=record.category)
        (directory / source).write_bytes(wire)
        writes.extend(oracle.write(encoded, record, slot, portable))
        reads.append(read(source, record.kind, slot, portable=portable))
        expected[source] = oracle.semantic(record, portable)
        exact[encoded] = wire
        key = (record.kind, portable, record.engines)
        expected_maxima[key] = max(expected_maxima.get(key, 0), len(wire))

    for engine in ENGINES:
        record = Record(PROGRAM, (engine,), category=1)
        record.edits.update({(0, k): v for k, v in longest_choices(oracle, oracle.sound(record, 0))})
        record.edits[0, 'output.timbre_level'] = -11.3
        for portable in (False, True):
            add(f'{engine}-{int(portable)}', record, 0 if portable else SLOTS[-1], portable)
    for mode in ('NOTE', 'HZ', 'KEYS'):
        kick = Record(PROGRAM, ('kick',), {
            (0, 'engine.kick.tuning_mode'): mode, (0, 'engine.kick.tune_note'): 47,
            (0, 'engine.kick.tune_frequency'): 98.75, (0, 'engine.kick.transpose'): -17,
            (0, 'engine.kick.body.level'): 0.125, (0, 'engine.kick.punch.level'): 0.375,
            (0, 'engine.kick.click.level'): 0.625, (0, 'engine.kick.click.tone'): 12000.0,
            (0, 'engine.kick.sweep.depth'): 96.0, (0, 'engine.kick.sweep.settle'): 1.0,
            (0, 'engine.kick.punch.decay'): 4.0, (0, 'engine.kick.body.decay'): 10.0})
        add(f'kick-{mode}', kick, MAX_SLOT)
        add(f'kick-{mode}-portable', kick, 0, True)
    trio = Record(PROGRAM, ('fm',), {(0, 'engine.fm.algorithm'): 'trio_drive',
                                     (0, 'engine.fm.route_3_1'): -12.0,
                                     (0, 'engine.fm.route_3_2'): 12.0,
                                     (0, 'mod.route.01.source'): 'L1',
                                     (0, 'mod.route.01.destination'): 'FM_R31',
                                     (0, 'mod.route.01.depth'): 0.5})
    add('trio-drive', trio, MAX_SLOT)
    add('trio-drive-portable', trio, 0, True)
    # Every byte is a bank number; W000 is distinct from an inactive FM reference only through the waveform.
    operator_banks = {(0, f'engine.fm.op{index}.bank'): bank for index, bank in enumerate((0, 127, 128, 255), 1)}
    for portable in (False, True):
        for first, second in ((0, 255), (127, 128)):
            add(f'banks-{first}-{second}-{int(portable)}', Record(PROGRAM, ('wavetable',), {
                (0, BANKS[0]): first, (0, BANKS[1]): second, (0, 'engine.wt.osc1.frame'): 32}),
                0 if portable else first + 1, portable)
        add(f'operator-banks-{int(portable)}', Record(PROGRAM, ('fm',), {
            **operator_banks, (0, 'engine.fm.op2.waveform'): 'wt', (0, 'engine.fm.op2.frame'): 32}),
            0 if portable else 2, portable)
    add('project-banks', Record(PROJECT, ('acid', 'fm'), {(1, name): bank for (_, name), bank in operator_banks.items()}),
        PROJECT_SLOT)
    routed = Record(PROJECT, ('wavetable', 'sub'), edits={
        (0, 'mod.route.01.source'): 'L1',
        (0, 'mod.route.01.destination'): 'WT1_POS',
        (0, 'mod.route.01.depth'): -0.23,
        (0, 'mod.route.08.source'): 'SEQ',
        (0, 'mod.route.08.destination'): 'WT2_POS',
        (0, 'mod.route.08.depth'): 0.31,
        (0, 'mod.sequence.length'): 16,
        (0, 'mod.sequence.step.01'): -0.64,
        (0, 'mod.sequence.step.16'): 0.72,
        (1, 'mod.route.08.source'): 'VEL',
        (1, 'mod.route.08.destination'): 'SUB_PW',
        (1, 'mod.route.08.depth'): 0.18,
        (1, 'mod.sequence.step.16'): -0.48,
    })
    add('routed-0', routed, PROJECT_SLOT)
    full = (tuple(('note', i - 31, i + 30) for i in range(64)),
            tuple(('note', 32 - i, 127 - i) for i in range(64)))
    mixed = (('note', -12, 100), ('tie', 13, 77), ('rest', -8, 21), ('note', 8, 96))
    for engines, phrases, portable in product(product(ENGINES, repeat=2),
                                               (((), ()), full, (mixed, ())), (False,)):
        if not compatible_engines(*engines):
            continue
        working = tuple(tuple(Oracle.acid_pattern_vector(target, slot) for slot in range(16))
                        for target in range(2)) if phrases == full else ()
        record = Record(PROJECT, engines, phrases=phrases, acid_working=working)
        shared, *performance_targets = oracle.lists(record)
        record.edits.update({(SHARED, k): v for k, v in longest_choices(oracle, shared)})
        for target in (0, 1):
            record.edits.update({(target, k): v for k, v in longest_choices(oracle, oracle.sound(record, target))})
            record.edits.update({(target, k): v for k, v in longest_choices(oracle, performance_targets[target])})
            record.edits[target, 'linear.playback_root'] = 60 + target
        record.edits[SHARED, 'transport.internal_tempo'] = 167
        label = '-'.join(engines) + f'-{len(phrases[0])}-{int(portable)}'
        add(label, record, PROJECT_SLOT, portable)
    for portable in (False, True):
        pattern = Record(ACID_PATTERN, label='Pattern Max 15!',
                         pattern_payload=Oracle.acid_pattern_vector(0, 13))
        add(f'pattern-{int(portable)}', pattern, 0 if portable else 1, portable)
    linear_limits = preset_files.pattern_kinds()[LINEAR_PATTERN]['local_max_bytes']
    linear_steps = (linear_limits - preset_files.local_limits()['local_header_bytes'] -
                    preset_files.local_limits()['pattern_name_bytes'] - 1) // 3
    longest = tuple(('note' if index % 3 else 'tie', (index % 25) - 12, 1 + index) for index in range(linear_steps))
    division = max((c['name'] for c in oracle.fields['euclidean.source_division']['choices']), key=len)
    condition_count = len(oracle.fields['euclidean.step_condition']['choices'])
    euclid_steps = preset_files.local_limits()['euclidean_cell_count']
    velocity_span = oracle.fields['euclidean.step_velocity']['native']
    conditioned = tuple(tuple(('note' if index % 2 else 'rest', index % 12, 60 + index,
                               (index + target) % condition_count if index % 2 else 0)
                              for index in range(condition_count)) for target in range(2))
    add('project-conditions', Record(
        PROJECT, ('acid', 'sub'), phrases=conditioned,
        conditions=tuple(tuple((index * 3 + target) % condition_count for index in range(euclid_steps))
                         for target in range(2)),
        velocities=tuple(tuple(velocity_span['min'] + (index * 5 + target) % (velocity_span['max'] - velocity_span['min'] + 1)
                               for index in range(euclid_steps)) for target in range(2)),
        acid_working=tuple(tuple(Oracle.acid_pattern_vector(target, slot, condition_codes=condition_count)
                                 for slot in range(16)) for target in range(2))), PROJECT_SLOT, False)
    for portable in (False, True):
        suffix = '-portable' if portable else ''
        slot = lambda local: 0 if portable else local
        add(f'linear-max{suffix}', Record(LINEAR_PATTERN, label='Linear Max 15!!', phrases=(longest, ())),
            slot(MAX_SLOT), portable)
        add(f'linear-one{suffix}', Record(LINEAR_PATTERN, label='One', phrases=((('rest', 0, 90),), ())),
            slot(1), portable)
        add(f'linear-conditions{suffix}', Record(LINEAR_PATTERN, label='Conditions', phrases=(tuple(
            ('note', index % 12, 60 + index, index % condition_count) for index in range(condition_count)), ())),
            slot(2), portable)
        add(f'euclid-conditions{suffix}', Record(EUCLIDEAN_PATTERN, label='Conditions', conditions=(tuple(
            (index * 5) % condition_count for index in range(euclid_steps)),),
            velocities=(tuple(velocity_span['max'] - index for index in range(euclid_steps)),)), slot(2), portable)
        add(f'pattern-conditions-{int(portable)}', Record(ACID_PATTERN, label='Conditions', pattern_payload=
            Oracle.acid_pattern_vector(1, 5, condition_codes=condition_count)), slot(3), portable)
        add(f'euclid-default{suffix}', Record(EUCLIDEAN_PATTERN, label='Even'), slot(1), portable)
        add(f'euclid-max{suffix}', Record(EUCLIDEAN_PATTERN, label='Euclid Max 15!!', edits={
            (0, 'euclidean.steps'): 64, (0, 'euclidean.pulses'): 37, (0, 'euclidean.rotation'): 63,
            (0, 'euclidean.source_division'): division,
            (0, 'euclidean.velocity_random'): oracle.fields['euclidean.velocity_random']['native']['max']}),
            slot(MAX_SLOT), portable)
    local_pattern = exact['pattern-0.encoded']
    portable_pattern = exact['pattern-1.encoded']
    name_bytes = preset_files.local_limits()['pattern_name_bytes']
    local_pattern_payload = local_pattern[preset_files.local_limits()['local_header_bytes'] + name_bytes:]
    portable_pattern_payload = portable_pattern[PORTABLE_HEADER_BYTES:]
    assert local_pattern_payload == portable_pattern_payload
    renamed_pattern = frame(ACID_PATTERN, portable_pattern_payload, 1, label='Renamed')
    assert renamed_pattern[preset_files.local_limits()['local_header_bytes'] + name_bytes:] == local_pattern_payload
    assert renamed_pattern[16:20] != local_pattern[16:20]
    config = Record(CONFIG, edits={
        (SHARED, 'preset.startup_project'): PROJECT_MAX, (SHARED, 'midi.din.rx'): 0,
        (SHARED, 'midi.din.rx.groups'): 4097, (SHARED, 'midi.usb.rx.groups'): 0,
        (SHARED, 'midi.din.tx.groups'): 2048, (SHARED, 'midi.usb.tx.groups'): 1024,
        (SHARED, 'midi.din.tx.thru_source'): 'usb', (SHARED, 'midi.usb.tx.thru_source'): 'din',
        (0, 'midi.receive_channel'): 16, (1, 'midi.receive_channel'): 1,
        (0, 'midi.program_receive'): 0, (0, 'midi.pattern_receive'): 1,
    })
    for name, value in longest_choices(oracle, oracle.lists(config)[0]):
        config.edits.setdefault((SHARED, name), value)
    add('config-max', config, 0)
    add('config-default', Record(CONFIG), 0)

    def reject(name, wire, result, kind=PROGRAM, slot=MAX_SLOT, portable=False):
        file = f'{name}.bad'
        (directory / file).write_bytes(wire)
        reads.append(read(file, kind, slot, portable=portable, result=result))

    assert frame(PROGRAM, b'\x80\x00\xff', 128) == LOCAL_SYNTHETIC
    assert frame(PROGRAM, b'\x80\x00\xff', 0, portable=True) == PORTABLE_SYNTHETIC
    reject('synthetic-local', LOCAL_SYNTHETIC, BAD_PAYLOAD)
    reject('synthetic-portable', PORTABLE_SYNTHETIC, BAD_PAYLOAD, slot=0, portable=True)
    # Give the same framing vectors a future version to test CRC independently of semantics.
    reject('future-local', frame(PROGRAM, b'\x80\x00\xff', 128, version=2), UNSUPPORTED)
    reject('future-portable', frame(PROGRAM, b'\x80\x00\xff', 0, portable=True, version=2),
           UNSUPPORTED, slot=0, portable=True)
    acid_wire = exact['acid-0.encoded']
    acid_payload = acid_wire[20 + preset_files.local_limits()['program_metadata_bytes']:]
    name_start = preset_files.local_limits()['local_header_bytes']
    for tag, pos, value in [('empty-name', 0, 0), ('control-in-name', 0, 31), ('name-padding', 7, ord('X'))]:
        wire = bytearray(acid_wire)
        wire[name_start + pos] = value
        wire[16:20] = struct.pack('<I', crc32(wire[:16] + wire[name_start:]))
        reject(tag, wire, BAD_PAYLOAD)
    reject('invalid-category', frame(PROGRAM, acid_payload, MAX_SLOT, category=255), BAD_PAYLOAD)
    reject('wrong-slot', acid_wire, BAD_FRAME, slot=MAX_SLOT - 1)
    reject('wrong-kind', acid_wire, BAD_FRAME, kind=PROJECT)
    reject('portable-config', exact['config-max.encoded'], BAD_FRAME, kind=CONFIG, slot=0, portable=True)
    for name, offset in (('magic', 0), ('reserved-byte', 7), ('reserved-word', 10), ('declared-length', 12), ('crc', 16)):
        damaged = bytearray(acid_wire)
        damaged[offset] ^= 1
        reject(name, damaged, BAD_CRC if name == 'crc' else BAD_FRAME)
    pattern_wire = exact['pattern-0.encoded']
    damaged_pattern = bytearray(pattern_wire)
    damaged_pattern[16] ^= 1
    reject('pattern-crc', damaged_pattern, BAD_CRC, kind=ACID_PATTERN, slot=1)
    reject('pattern-wrong-slot', pattern_wire, BAD_FRAME, kind=ACID_PATTERN, slot=2)
    linear_wire = exact['linear-one.encoded']
    reject('linear-as-acid', linear_wire, BAD_FRAME, kind=ACID_PATTERN, slot=1)
    euclid = Record(EUCLIDEAN_PATTERN, label='Bad')
    rhythm = oracle.rhythm(euclid)
    cells = oracle.cells(euclid, 0)
    velocity_limits = oracle.fields['euclidean.step_velocity']['native']
    default_velocity = oracle.fields['euclidean.step_velocity']['defaults']['a']
    invalid_condition = len(oracle.fields['euclidean.step_condition']['choices'])
    reject('euclid-condition-code', frame(EUCLIDEAN_PATTERN, oracle.scalar_list(rhythm) + cells[:-2] +
                                          bytes([invalid_condition, default_velocity]), 1, label='Bad'), BAD_PAYLOAD,
           kind=EUCLIDEAN_PATTERN, slot=1)
    for name, invalid in (('low', velocity_limits['min'] - 1), ('high', velocity_limits['max'] + 1)):
        reject(f'euclid-velocity-{name}', frame(EUCLIDEAN_PATTERN, oracle.scalar_list(rhythm) + cells[:-1] +
                                                bytes([invalid]), 1, label='Bad'), BAD_PAYLOAD,
               kind=EUCLIDEAN_PATTERN, slot=1)
    reject('euclid-velocity-random-range', frame(EUCLIDEAN_PATTERN, oracle.scalar_list(
        {**rhythm, 'euclidean.velocity_random': oracle.fields['euclidean.velocity_random']['native']['max'] + 1}) +
        cells, 1, label='Bad'), BAD_PAYLOAD, kind=EUCLIDEAN_PATTERN, slot=1)
    reject('euclid-condition-short', frame(EUCLIDEAN_PATTERN, oracle.scalar_list(rhythm) + cells[:-1], 1,
                                           label='Bad'), BAD_PAYLOAD, kind=EUCLIDEAN_PATTERN, slot=1)
    reject('euclid-pulses-over-steps', frame(EUCLIDEAN_PATTERN, oracle.scalar_list(
        {**rhythm, 'euclidean.steps': 4, 'euclidean.pulses': 5}) + cells, 1, label='Bad'), BAD_PAYLOAD,
        kind=EUCLIDEAN_PATTERN, slot=1)
    reject('euclid-missing-field', frame(EUCLIDEAN_PATTERN, oracle.scalar_list(
        {k: v for k, v in rhythm.items() if k != 'euclidean.rotation'}) + cells, 1, label='Bad'), BAD_PAYLOAD,
        kind=EUCLIDEAN_PATTERN, slot=1)
    reject('euclid-as-linear', exact['euclid-default.encoded'], BAD_FRAME, kind=LINEAR_PATTERN, slot=1)
    # A well-formed record of a kind byte outside the generated table.
    unknown_kind = max(preset_files.pattern_kinds()) + 1
    reject('unknown-pattern-kind', frame(unknown_kind, oracle.default_acid_pattern(), 1), BAD_FRAME,
           kind=unknown_kind, slot=1)
    reject('euclid-portable-as-linear', exact['euclid-default-portable.encoded'], BAD_FRAME, kind=LINEAR_PATTERN,
           slot=0, portable=True)
    reject('euclid-portable-pulses-over-steps', frame(EUCLIDEAN_PATTERN, oracle.scalar_list(
        {**rhythm, 'euclidean.steps': 4, 'euclidean.pulses': 5}) + cells, 0, portable=True), BAD_PAYLOAD,
        kind=EUCLIDEAN_PATTERN, slot=0, portable=True)
    reject('acid-as-linear', pattern_wire, BAD_FRAME, kind=LINEAR_PATTERN, slot=1)
    reject('linear-empty', frame(LINEAR_PATTERN, b'\x00', 1, label='Empty'), BAD_PAYLOAD, kind=LINEAR_PATTERN, slot=1)
    reject('linear-step-code', frame(LINEAR_PATTERN, b'\x01\x03\x00\x40', 1, label='Code'), BAD_PAYLOAD,
           kind=LINEAR_PATTERN, slot=1)
    reject('linear-trailing', frame(LINEAR_PATTERN, oracle.phrase((('rest', 0, 90),)) + b'\x00', 1, label='Tail'),
           BAD_PAYLOAD, kind=LINEAR_PATTERN, slot=1)
    reject('linear-portable-empty', frame(LINEAR_PATTERN, b'\x00', 0, portable=True), BAD_PAYLOAD,
           kind=LINEAR_PATTERN, slot=0, portable=True)
    reject('linear-portable-slot', exact['linear-one-portable.encoded'], BAD_FRAME, kind=LINEAR_PATTERN, slot=1,
           portable=True)
    reject('zero-version', frame(PROGRAM, acid_payload, 128, version=0), BAD_FRAME)
    unknown = bytearray(frame(PROGRAM, acid_payload, 128, version=2))
    unknown[-1] ^= 1
    reject('incompatible-bad-crc', unknown, BAD_CRC)
    limits = preset_files.local_limits()
    reject('oversize', frame(PROGRAM, bytes(limits['project_local_max_bytes']), 128), BAD_FRAME)
    reject('scope-oversize', frame(PROGRAM, bytes(limits['program_local_max_bytes']), 128), BAD_FRAME)
    reject('trailing-file', acid_wire + b'\x00', BAD_FRAME)
    reject('trailing-payload', frame(PROGRAM, acid_payload + b'\x00', 128), BAD_PAYLOAD)
    reject('unknown-engine', frame(PROGRAM, oracle.scalar(SELECTOR, 'unknown') + acid_payload[8:], 128), BAD_PAYLOAD)

    def bad_payload(name, payload, kind=PROGRAM, slot=None):
        slot = PROJECT_SLOT if kind == PROJECT else MAX_SLOT if slot is None else slot
        reject(name, frame(kind, payload, slot), BAD_PAYLOAD, kind=kind, slot=slot)

    incomplete = oracle.sound(trio, 0)
    del incomplete['engine.fm.route_3_1']
    bad_payload('fm-missing-return', oracle.scalar(SELECTOR, 'fm') + oracle.scalar_list(incomplete))
    incomplete['engine.fm.route_3_1'] = 12.01
    bad_payload('fm-return-range', oracle.scalar(SELECTOR, 'fm') + oracle.scalar_list(incomplete))

    def without_last_field(payload, offset, values, parameter):
        fields = oracle.scalar_list(values)
        field = oracle.scalar(parameter, values[parameter])
        assert fields.endswith(field)
        reduced = struct.pack('<H', len(values) - 1) + fields[2:-len(field)]
        return payload[:offset] + reduced + payload[offset + len(fields):]

    config_record = Record(CONFIG)
    config_payload = oracle.payload(config_record)
    config_common, _, _ = oracle.lists(config_record)
    incomplete_config = without_last_field(config_payload, 0, config_common,
                                           max(config_common, key=oracle.ids.__getitem__))
    bad_payload('config-missing-last-field', incomplete_config, CONFIG, 0)

    performance_record = Record(PROJECT, ('acid', 'sub'))
    performance_payload = oracle.payload(performance_record)
    performance_common, performance_a, _ = oracle.lists(performance_record)
    performance_a_start = len(oracle.scalar_list(performance_common)) + 2 + len(oracle.program(performance_record, 0))
    incomplete_performance = without_last_field(performance_payload, performance_a_start,
                                                performance_a, max(performance_a, key=oracle.ids.__getitem__))
    bad_payload('performance-missing-timbre-field', incomplete_performance, PROJECT)

    cursor = 4 + len('acid') + 2
    edges = [4, cursor - 2, cursor]
    while cursor < len(acid_payload):
        cursor += 4
        edges.append(cursor)
        cursor += acid_payload[cursor - 1]
        if cursor < len(acid_payload):
            edges.append(cursor)
    for i, boundary in enumerate(edges):
        reject(f'physical-truncation-{i}', acid_wire[:len(acid_wire) - len(acid_payload) + boundary], BAD_FRAME)
        bad_payload(f'field-truncation-{i}', acid_payload[:boundary])
    first = 4 + len('acid') + 2
    second = first + 4 + acid_payload[first + 3]
    bad_payload('duplicate', acid_payload[:second] + acid_payload[first:first + 2] + acid_payload[second + 2:])
    bad_payload('unknown-field', acid_payload[:first] + b'\xff\xff' + acid_payload[first + 2:])
    bad_payload('wrong-tag', acid_payload[:first + 2] + b'\x02' + acid_payload[first + 3:])
    bad_payload('wrong-length', acid_payload[:first + 3] + b'\x03' + acid_payload[first + 4:])
    for name, bits in (('nan', 0x7fc00000), ('infinity', 0x7f800000), ('out-of-range', 0x40000000)):
        bad_payload(name, acid_payload[:first + 4] + struct.pack('<I', bits) + acid_payload[first + 8:])
    bad_payload('invalid-enum', acid_payload.replace(b'square', b'SQUARE', 1))
    bad_payload('coupled', oracle.payload(Record(PROGRAM, ('sub',), {
        (0, 'filter.utility.base'): 1.0, (0, 'filter.utility.width'): 1.0})))
    wt = Record(PROGRAM, ('wavetable',), {(0, BANKS[0]): 15, (0, BANKS[1]): 2})
    wt_payload = oracle.payload(wt)
    for bank, value in ((BANKS[0], 15), (BANKS[1], 2)):
        bank_field = oracle.scalar(bank, value)
        for label, field in (
            ('tag', bank_field[:2] + bytes([2]) + bank_field[3:]),
            ('length', bank_field[:3] + bytes([4]) + bank_field[4:] + bytes(3)),
            ('empty', bank_field[:3] + bytes(1)),
            ('revision', bank_field[:3] + bytes([36]) + struct.pack('<i', value) + sha256(b'bank').digest()),
        ):
            assert wt_payload.count(bank_field) == 1
            bad_payload(f'{bank}-'+label, wt_payload.replace(bank_field, field))
    wt.edits[0, 'filter.utility.base'] = wt.edits[0, 'filter.utility.width'] = 1.0
    bad_payload('wt-coupled', oracle.payload(wt))
    bad_payload('two-wavetables', oracle.payload(Record(PROJECT, ('wavetable', 'wavetable'))), PROJECT)
    bad_payload('two-fm', oracle.payload(Record(PROJECT, ('fm', 'fm'))), PROJECT)
    malformed_config = deepcopy(config)
    malformed_config.edits[SHARED, 'midi.din.rx.groups'] = 8192
    bad_payload('invalid-group-bit', oracle.payload(malformed_config), CONFIG, 0)
    malformed_config.edits[SHARED, 'midi.din.rx.groups'] = 0
    malformed_config.edits[0, 'midi.program_receive'] = 2
    bad_payload('invalid-program-receive', oracle.payload(malformed_config), CONFIG, 0)
    malformed_config.edits[0, 'midi.program_receive'] = 1
    malformed_config.edits[1, 'midi.pattern_receive'] = 2
    bad_payload('invalid-pattern-receive', oracle.payload(malformed_config), CONFIG, 0)
    malformed_config.edits[1, 'midi.pattern_receive'] = 0
    malformed_config.edits[SHARED, 'preset.startup_project'] = PROJECT_MAX + 1
    bad_payload('invalid-startup', oracle.payload(malformed_config), CONFIG, 0)

    perf = Record(PROJECT, ('acid', 'sub'), phrases=(mixed, ()))
    perf_payload = oracle.payload(perf)
    common, first_part, _ = oracle.lists(perf)
    embedded = len(oracle.scalar_list(common))
    condition_start = embedded + 2 + len(oracle.program(perf, 0)) + len(oracle.scalar_list(first_part))
    note = condition_start + len(oracle.cells(perf, 0)) + 1
    for name, position, invalid in (('step-kind', note, 3), ('step-offset', note + 1, 128),
                                    ('step-velocity', note + 2, 0), ('phrase-count', note - 1, 65),
                                    ('step-condition', note, invalid_condition << 2),
                                    ('euclid-step-condition', condition_start, invalid_condition),
                                    ('euclid-step-velocity', condition_start + 1, 0)):
        bad_payload(name, perf_payload[:position] + bytes([invalid]) + perf_payload[position + 1:], PROJECT)
    embedded_count, = struct.unpack_from('<H', perf_payload, embedded)
    for name, count in (('embedded-short', embedded_count - 1), ('embedded-long', embedded_count + 1)):
        bad_payload(name, perf_payload[:embedded] + struct.pack('<H', count) + perf_payload[embedded + 2:],
                    PROJECT)
    bad_payload('trailing-byte', perf_payload + bytes(1), PROJECT)
    bad_payload('truncated-working-slot', perf_payload[:-1], PROJECT)
    invalid_root = deepcopy(perf)
    invalid_root.edits[0, 'linear.playback_root'] = 128
    bad_payload('invalid-root', oracle.payload(invalid_root), PROJECT)
    for name, edits in (
        ('euclidean-pulses-over-steps', {'euclidean.steps': 8, 'euclidean.pulses': 9}),
        ('euclidean-rotation-outside-steps', {'euclidean.steps': 8, 'euclidean.rotation': 8}),
        ('euclidean-reference-ratio-invalid',
         {'euclidean.reference_steps': 8, 'euclidean.reference_pulses': 9}),
    ):
        malformed = deepcopy(perf)
        for parameter, value in edits.items():
            malformed.edits[0, parameter] = value
        bad_payload(name, oracle.payload(malformed), PROJECT)

    legal_pattern = Oracle.acid_pattern_vector(0, 7)
    pattern_offsets = {
        'acid-note-code': (0, 0x0d),
        'acid-time-code': (64, 3),
        'acid-time-condition': (64, invalid_condition << 2),
        'acid-length': (128, 0),
        'acid-meter': (129, 2),
        'acid-grid': (130, 2),
    }
    for name, (position, value) in pattern_offsets.items():
        invalid = bytearray(legal_pattern)
        invalid[position] = value
        bad_payload(name, bytes(invalid), ACID_PATTERN)
    return writes, reads, expected, exact, expected_maxima


def reordered_build(definition, ledger, directory):
    changed = deepcopy(definition)
    for field in changed['parameters']:
        if field['type'] == 'enum' and field['name'] != ENGINE_SELECTOR:
            field['choices'].reverse()
        field['ui'].reverse()
    changed['parameters'].reverse()
    changed['pages'].reverse()
    bindings = [binding for field in changed['parameters'] for binding in field['ui']
                if binding['page'] == 'sound.sub.mix']
    bindings[0]['slot'], bindings[1]['slot'] = bindings[1]['slot'], bindings[0]['slot']
    source = directory / 'reordered'
    source.mkdir(exist_ok=True)
    for path, data in render(changed, validate(changed, ledger)).items():
        if path.parent == DIRECTORY:
            output = source / path.name
            if not output.is_file() or output.read_bytes() != data:
                output.write_bytes(data)
    build = source / 'host'
    cmake = toolchain.tool('SLATE_CMAKE')
    if not (build / 'CMakeCache.txt').is_file():
        toolchain.run([cmake, '--preset', 'host-tests', '-B', build, f'-DSLATE_HOST_PARAMETER_DIR={source}'])
    toolchain.run([cmake, '--build', build, '--target', 'preset_host', '--parallel'])
    return build / ('preset_host' + toolchain.host_executable_suffix())


def check_playback(executable, oracle, directory):
    """Render Programs through writer-made bank files; an FM operator without a file stays silent."""
    waves = directory / 'waves'
    for number, kind, frames, start in ((0, wavetable_bank.MORPH, 16, 1), (255, wavetable_bank.SINGLE, 32, 0)):
        rows = [row['samples'] for row in FORMAT['rows'][start:]]
        cycle = [round(9000 * math.sin(math.tau * i / size)) for size in rows for i in range(size)]
        if kind == wavetable_bank.MORPH:
            cycle = [round(9000 * math.sin(math.tau * i / size)) for size in rows for _ in range(frames) for i in range(size)]
        else:
            cycle *= frames
        wavetable_bank.write_bank(wavetable_bank.Bank('SINE', kind, frames, start, struct.pack(f'<{len(cycle)}h', *cycle)),
                                  waves / f'W{number:03}.BIN')
    quiet = {(0, f'engine.fm.op{index}.level'): 0 for index in range(1, 5)}
    operator = {(0, 'engine.fm.op4.waveform'): 'wt', (0, 'engine.fm.op4.level'): 0.5}
    cases = {
        'play-kick': Record(PROGRAM, ('kick',)),
        'play-wt': Record(PROGRAM, ('wavetable',), {(0, BANKS[0]): 0, (0, BANKS[1]): 255, (0, 'engine.wt.osc2.frame'): 32}),
        'play-fm': Record(PROGRAM, ('fm',), {**quiet, **operator, (0, 'engine.fm.op4.bank'): 255}),
        'play-fm-missing': Record(PROGRAM, ('fm',), {**quiet, **operator, (0, 'engine.fm.op4.bank'): 9}),
    }
    commands = []
    for slot, (name, record) in enumerate(cases.items(), 1):
        commands.extend(oracle.write(name, record, slot))
        commands.append(read(name, PROGRAM, slot, key=60, velocity=100))
    failures = {}
    played, _ = drive(executable, directory, commands, ('--waves', waves.name), allow_repeat=True, failures=failures)
    assert set(played) == {'play-wt', 'play-fm', 'play-kick'}, (sorted(played), failures)
    assert list(failures) == ['play-fm-missing'] and any('silent' in reason for reason in failures['play-fm-missing']), failures


def check_project_files(oracle, directory):
    """A same-key Program copy keeps its bank numbers and touches no other file."""
    with TemporaryDirectory(dir=directory) as temporary:
        slate = Path(temporary)
        project_files.new(slate, 0)
        project_files.new(slate, 1)
        payload = oracle.payload(Record(PROGRAM, ('wavetable',), {(0, BANKS[0]): 0, (0, BANKS[1]): 255}))
        source = preset_files.SlotFile.empty(preset_files.kind_file(PROGRAM))
        source.put(3, b'COPY'.ljust(preset_files.local_limits()['program_metadata_bytes'], b'\0') + payload)
        source_path = project_files.file_path(slate, PROGRAM, 0)
        source_path.parent.mkdir(parents=True)
        source.save(source_path)
        untouched = {path: path.read_bytes() for path in slate.rglob('*') if path.is_file()}
        project_files.copy_slot(slate, PROGRAM, 0, 3, 1, 128)
        copied = preset_files.SlotFile.load(project_files.file_path(slate, PROGRAM, 1))
        assert copied.payload(128) == source.payload(3)
        assert all(path.read_bytes() == data for path, data in untouched.items())
        assert project_files.summary(slate, 1) == {'files': ['G00/B000/PROGRAM.SLT', 'PROJECT.SLT']}


def check_bank_names(executable, directory):
    """The firmware codec reads the bank name the host tools write."""
    with TemporaryDirectory(dir=directory) as temporary:
        path = project_files.rename_bank(Path(temporary), 0, 0, 'Twenty Characters 20')
        file = preset_files.SlotFile.load(path)
        (directory / 'bank-name').write_bytes(file.record(preset_files.BANK_NAME_SLOT))
    cases, _ = drive(executable, directory,
                     [read('bank-name', preset_files.BANK_NAME, preset_files.BANK_NAME_SLOT)])
    assert cases['bank-name'] == ['N Twenty Characters 20'], cases
    assert project_files.bank_name(directory, 0, 1) is None


def check_generation(definition, ledger):
    field = 'output.timbre_level'
    for kind, change in (('persistence', 'remove'), ('persistence', 'retire'),
                         ('persistence', 'duplicate'), ('nrpn', 'remove')):
        broken, candidate = deepcopy(ledger), deepcopy(definition)
        if kind == 'nrpn':
            next(block for block in candidate['nrpn_layout']['blocks'] if field in block['fields'])['fields'].remove(field)
        else:
            match = next(e for e in broken['events'] if (e['space'], e['name']) == (kind, field))
            if change == 'remove':
                broken['events'].remove(match)
            elif change == 'retire':
                broken['events'].append(dict(match, action='retire'))
            else:
                broken['events'].append(match)
        try:
            validate(candidate, broken)
        except ParameterError as error:
            assert f'missing active {kind} allocation' in str(error) or 'identity reuse' in str(error)
        else:
            raise AssertionError(f'accepted {change} of required {kind} identity')


def run_core():
    directory = ROOT / 'build/preset-qualification'
    directory.mkdir(parents=True, exist_ok=True)
    from slate_tools.checks.host_tests import build_targets
    build_targets('preset_host')
    executable = ROOT / 'build/host-tests' / ('preset_host' + toolchain.host_executable_suffix())
    definition, ledger = parameters.inputs()
    oracle = Oracle(definition, ledger)
    check_generation(definition, ledger)
    writes, reads, expected, exact, maxima = vectors(oracle, directory)
    drive(executable, directory, writes)
    independently_encoded = sha256()
    for name, wire in sorted(exact.items()):
        assert (directory / name).read_bytes() == wire, name
        independently_encoded.update(name.encode('ascii') + b'\x00' + wire)
    actual, bounds = drive(executable, directory, reads)
    reordered, moved_bounds = drive(reordered_build(definition, ledger, directory), directory, reads)
    assert bounds == moved_bounds
    for name, snapshot in expected.items():
        check_semantics(actual[name], snapshot, name)
        assert reordered[name] == actual[name], name
    check_playback(executable, oracle, directory)
    check_project_files(oracle, directory)
    check_bank_names(executable, directory)
    maximum = lambda kind, portable: max(size for (k, p, _), size in maxima.items() if (k, p) == (kind, portable))
    maximum_lengths = [*(maxima[PROGRAM, True, (engine,)] - PORTABLE_HEADER_BYTES -
                        preset_files.local_limits()['program_metadata_bytes'] for engine in ENGINES),
                       maximum(PROGRAM, False), maximum(PROGRAM, True),
                       maximum(PROJECT, False),
                       maxima[CONFIG, False, ()], maximum(ACID_PATTERN, False), maximum(ACID_PATTERN, True),
                       maximum(LINEAR_PATTERN, False), maximum(EUCLIDEAN_PATTERN, False),
                       maximum(LINEAR_PATTERN, True), maximum(EUCLIDEAN_PATTERN, True)]
    assert bounds['B'] == maximum_lengths, (bounds, maximum_lengths)
    for kind, _, _, _, span in preset_files.layout():
        assert span % preset_files.SECTOR_BYTES == 0
        assert 0 <= span - maximum(kind, False) < preset_files.SECTOR_BYTES
    candidate, codec = bounds['M']
    assert candidate <= preset_files.local_limits()['candidate_budget_bytes'] and codec <= 2048
    vector_hash = independently_encoded.hexdigest()
    write_json(directory / 'qualification.json', {
        'candidate_bytes': candidate, 'codec_bytes': codec, 'maxima_bytes': maximum_lengths,
        'valid_vectors': len(exact), 'rejected_vectors': len(reads) - len(exact),
        'vector_sha256': vector_hash,
        'host_harness_sha256': sha256((ROOT / 'tests/host/preset_host.cpp').read_bytes()).hexdigest(),
        'host_executable_sha256': sha256(executable.read_bytes()).hexdigest(),
    })
    print(f'PASS preset codec: {len(exact)} independent vectors, {len(reads) - len(exact)} rejected or incompatible, '
          f'reordered replay; candidate {candidate} B, codec {codec} B, SHA-256 {vector_hash}')
