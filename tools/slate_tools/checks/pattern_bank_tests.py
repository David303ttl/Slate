# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Factory library coverage, nibble vectors, source validation and current codec parity."""

from copy import deepcopy
from pathlib import Path
from tempfile import TemporaryDirectory

from slate_tools.common import preset_files
from slate_tools.common.files import read_json, write_json
from slate_tools.common.paths import PROGRAM_BANK_PACKAGE, ROOT
from slate_tools.generation import parameters
from slate_tools.images import pattern_bank
from slate_tools.images.preset_oracle import Oracle

BOUNDARIES = ROOT / 'tests/fixtures/presets/pattern_boundaries.json'


def _reject(call, message):
    try:
        call()
    except ValueError as error:
        assert message in str(error), error
    else:
        raise AssertionError(f'accepted invalid library: {message}')


def _vectors():
    _reject(lambda: pattern_bank.parse_steps('_ C3'), 'TIE after silence')
    _reject(lambda: pattern_bank.parse_steps('C3 - _'), 'TIE after silence')
    _reject(lambda: pattern_bank.parse_steps('C3~~'), 'invalid note')
    _reject(lambda: pattern_bank.parse_steps('C1'), 'outside the ACID range')
    _reject(lambda: pattern_bank.parse_steps('C5', 1), 'outside the ACID range')
    _reject(lambda: pattern_bank.parse_steps('C3.'), 'Ghost is LINEAR only')
    _reject(lambda: pattern_bank.parse_steps('C3~', linear=True), 'Slide is ACID only')
    _reject(lambda: pattern_bank.parse_steps('C7', linear=True), 'invalid note')
    _reject(lambda: pattern_bank.parse_steps('C6', 1, linear=True), 'outside the LINEAR range')
    ghost = pattern_bank.parse_steps('C1. C6! _ -', linear=True)
    oracle = Oracle(*parameters.inputs())
    assert [pattern_bank.linear_steps(ghost, oracle)[i][1:] for i in (0, 1)] == [(-24, 52, 0), (36, 118, 0)]
    conditional = pattern_bank.parse_steps('C3!@2:2 C3.@25% C3@4:4', linear=True)
    assert [step[2:] for step in pattern_bank.linear_steps(conditional, oracle)] == [(118, 2), (52, 37), (88, 9)]
    for text in ('C3@3:2', 'C3@20%'):
        _reject(lambda: pattern_bank.linear_steps(pattern_bank.parse_steps(text, linear=True), oracle),
                'invalid linear.step_condition')
    acid_timing = pattern_bank.acid_payload(pattern_bank.parse_steps('C3 C3!~@2:2 - C3'), oracle)[64:68]
    assert acid_timing == bytes((0, 2 << 2, 1, 0))
    _reject(lambda: pattern_bank.acid_payload(pattern_bank.parse_steps('C3@3:2'), oracle),
            'invalid acid.time_condition')
    _reject(lambda: pattern_bank.parse_steps('C3 -@1:2', linear=True), 'invalid note')
    _reject(lambda: pattern_bank.parse_steps('C3@1:2 _', linear=True), 'TIE after conditional note')
    _reject(lambda: pattern_bank.parse_steps('- -'), 'needs a NOTE')
    _reject(lambda: pattern_bank.parse_steps('C3 ' * 65), 'phrase length')
    acid = preset_files.ACID_PATTERN
    assert preset_files.file_name(acid, 0, 15) == 'PROJ/P000/G00/B015/ACID.SLT'
    assert preset_files.file_name(acid, 0, 16) == 'PROJ/P000/G01/B016/ACID.SLT'
    assert preset_files.file_name(acid, 127, 127) == 'PROJ/P127/G07/B127/ACID.SLT'
    assert preset_files.file_name(preset_files.PROGRAM, 127, 16) == 'PROJ/P127/G01/B016/PROGRAM.SLT'
    assert preset_files.file_name(preset_files.PROJECT, 0) == 'PROJ/P000/PROJECT.SLT'
    _reject(lambda: preset_files.file_name(acid, 0, 128), 'outside')
    _reject(lambda: preset_files.file_name(acid, 128), 'outside')
    _reject(lambda: preset_files.file_name(preset_files.PROJECT, 0, 1), 'unbanked')


def _invalid_sources(directory):
    source = directory / 'invalid.json'
    original = read_json(pattern_bank.CATALOG)
    for edit, message in (
        (lambda s: s['banks'].append(deepcopy(s['banks'][0])), 'duplicate bank'),
        (lambda s: s['banks'][0]['acid'].append(deepcopy(s['banks'][0]['acid'][0])), 'duplicate pattern'),
        (lambda s: s['banks'][0]['acid'][0].update(name=' Too Long For Name'), 'invalid name'),
        (lambda s: s['banks'][0]['acid'][0].update(motif='absent'), 'unknown motif'),
        (lambda s: s['banks'][0]['acid'][0].update(repeat=5), 'invalid repeat'),
        (lambda s: s['banks'][0]['acid'][0].update(grid='absent'), 'invalid acid.grid'),
        (lambda s: s['banks'][0]['linear'].append(deepcopy(s['banks'][0]['linear'][0])), 'duplicate phrase'),
        (lambda s: s['banks'][0]['linear'][0].update(phrase='absent'), 'unknown phrase'),
        (lambda s: s['banks'][0]['linear'][0].update(grid='straight'), 'invalid phrase fields'),
        (lambda s: s['linear'].update(bad='C3~'), 'Slide is ACID only'),
        (lambda s: s['acid'].update(bad='C3.'), 'Ghost is LINEAR only'),
        (lambda s: s['banks'][0]['rhythms'][0].update(pulses=17), 'invalid rhythm pulses'),
        (lambda s: s['banks'][0]['rhythms'][0].update(rotation=16), 'invalid rhythm rotation'),
        (lambda s: s['banks'][0]['rhythms'][0].update(density_lock=1), 'density_lock'),
        (lambda s: s['banks'][0]['rhythms'][0].update(division='absent'), 'invalid rhythm division'),
    ):
        invalid = deepcopy(original)
        edit(invalid)
        write_json(source, invalid)
        _reject(lambda: pattern_bank.load(0, source), message)


# Last occupied slot per kind: ACID, LINEAR, Euclidean and the boundary fixture all end at slot 128.
LAST_SLOT = {'acid_pattern': 128, 'linear_pattern': 128, 'euclidean_pattern': 128}


def _check_files(files, populated, last_slot=LAST_SLOT):
    """`populated` maps (bank, kind key) to the record count; kinds absent from it have no file."""
    kinds = preset_files.pattern_kinds()
    assert {(bank, kinds[kind]['key']) for _, bank, kind in files} == set(populated)
    for kind, entry in kinds.items():
        first_records, last_records = set(), set()
        for owner, bank, file_kind in files:
            if file_kind != kind:
                continue
            file = files[owner, bank, kind]
            assert sum(record is not None for record in file.records) == populated[bank, entry['key']]
            occupied = [slot for slot in file.slots if file.record(slot) is not None]
            first, last = occupied[0], occupied[-1]
            assert first == 1 and last == last_slot[entry['key']]
            slot_max = preset_files.local_limits()['slot_max']
            if populated[bank, entry['key']] < slot_max:
                assert file.record(last - 1 if last == slot_max else last + 1) is None, \
                    'known empty slot; no fabricated INIT records'
            width = preset_files.name_bytes(kind)
            first_records.add(file.payload(first)[width:])
            last_records.add(file.payload(last)[width:])
            assert preset_files.SlotFile.decode(file.file_name, file.encode()).records == file.records
        banks = sum(file_kind == kind for _, _, file_kind in files)
        assert len(first_records) == banks and len(last_records) == banks, \
            'bank selection must change musical content'


# The ACID library lives in bank 000 only; LINEAR and Euclidean fill banks 000 and 001.
FACTORY_COUNTS = {(0, 'acid_pattern'): 128, (0, 'linear_pattern'): 128, (1, 'linear_pattern'): 128,
                  (0, 'euclidean_pattern'): 16, (1, 'euclidean_pattern'): 16}


def _distinct_libraries():
    """No LINEAR phrase repeats an ACID motif's pitch sequence, and none repeats another LINEAR phrase."""
    sheet = read_json(pattern_bank.CATALOG)
    pitches = lambda text, linear: tuple((step.kind, step.key) for step in pattern_bank.parse_steps(text, linear=linear))
    acid = {pitches(text, False) for text in sheet['acid'].values()}
    linear = [pitches(text, True) for text in sheet['linear'].values()]
    assert len(acid) == len(sheet['acid']) and len(set(linear)) == len(linear)
    assert not acid & set(linear), 'ACID and LINEAR libraries share a phrase'


def run():
    _vectors()
    _distinct_libraries()
    _check_files(pattern_bank.load(0), FACTORY_COUNTS)
    # Bank-group boundaries (G00/G01/G07), 64-event phrases, meters and long rhythms stay out of the factory files.
    boundaries = pattern_bank.load(0, BOUNDARIES)
    keys = [entry['key'] for entry in preset_files.pattern_kinds().values()]
    _check_files(boundaries, {(bank, key): 4 for bank in (15, 16, 127) for key in keys},
                 dict.fromkeys(keys, preset_files.local_limits()['slot_max']))
    for owner, bank, kind in boundaries:
        assert preset_files.file_name(kind, owner, bank).startswith(f'PROJ/P000/G{bank // 16:02}/B{bank:03}/')
    with TemporaryDirectory(prefix='slate-pattern-tests-') as temporary:
        directory = Path(temporary)
        _invalid_sources(directory)
        staged = {}
        pattern_bank.stage(0, staged, directory)
        for relative in pattern_bank.output_paths(0):
            installed = PROGRAM_BANK_PACKAGE / 'SLATE' / relative
            assert installed.read_bytes() == staged[relative].read_bytes(), f'stale factory file: {relative}'
        pattern_bank.verify_native_files(0, staged)
        boundary_staged = {}
        pattern_bank.stage(0, boundary_staged, directory / 'boundaries', BOUNDARIES)
        pattern_bank.verify_native_files(0, boundary_staged, BOUNDARIES)
    print('PASS factory libraries: bank content, boundary fixture and source rejection')
