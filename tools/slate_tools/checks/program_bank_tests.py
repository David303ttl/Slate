# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise custom Program authoring and the official verification boundary."""

from copy import deepcopy
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import patch

from slate_tools.build import host
from slate_tools.common import preset_files
from slate_tools.common.files import read_json, write_json
from slate_tools.generation.parameter_validation import ENGINE_NAMES
from slate_tools.images import official_banks, program_bank, wavetable_author, wavetable_bank


def _reject(call, message):
    try:
        call()
    except ValueError as error:
        assert message in str(error), error
    else:
        raise AssertionError(f'expected rejection containing {message!r}')


def _inventory(root):
    manifest = root / 'official.json'
    directory = root / 'SLATE'
    directory.mkdir()
    definition = {'bank': 0, 'title': 'Starter', 'source': 'starter.json', 'wavetables': False}
    write_json(root / 'patterns.json', {'acid': {}, 'linear': {}, 'banks': []})

    def sheet(*programs, project=0):
        write_json(manifest, {'project': project, 'patterns': 'patterns.json', 'programs': list(programs)})

    with patch.object(official_banks, 'CATALOG', manifest), patch.object(official_banks, 'BANK_DIRECTORY', directory):
        last = preset_files.BANK_COUNT - 1
        other = definition | {'source': 'other.json', 'title': 'Other'}
        for programs, message in (
                ((definition, other), 'duplicate Program bank 0'),
                ((definition, definition | {'bank': 1, 'title': 'Other'}),
                 "duplicate Program bank 1 or source 'starter.json'"),
                ((definition | {'bank': 1},), 'Program bank 0 is required'),
                ((definition, other | {'bank': last + 1}), 'invalid Program bank number'),
                ((definition, other | {'bank': 1, 'title': 'Starter'}), 'invalid or duplicate title'),
                ((definition | {'title': 'x' * 21},), 'invalid or duplicate title')):
            sheet(*programs)
            _reject(official_banks.catalog, message)
        sheet(definition, project=preset_files.PROJECT_COUNT)
        _reject(official_banks.catalog, 'invalid project number')
        sheet(definition, definition | {'bank': last, 'source': 'extra.json', 'title': 'Extra'})
        official = official_banks.catalog()
        assert set(official.programs) == {0, last}
        assert official.programs[last].path == directory / 'PROJ/P000/G07/B127/PROGRAM.SLT'
        assert official.project_path == directory / 'PROJ/P000/PROJECT.SLT'
        for entry in official.programs.values():
            write_json(entry.source, {})
        _reject(official_banks.run, 'missing factory files')
        extra = directory / 'PROJ' / 'P000' / 'PROGRAM.SLT'
        extra.parent.mkdir(parents=True)
        extra.touch()
        _reject(lambda: official_banks.run(generate=True), 'unlisted factory files')
        extra.unlink()

        def fake_build(source, destination, **_):
            destination.parent.mkdir(parents=True, exist_ok=True)
            preset_files.SlotFile.empty(destination.name).save(destination)
            engine = next(engine_sequence)
            measurements = tuple(SimpleNamespace(slot=slot, engine=engine) for slot in fingerprints)
            return SimpleNamespace(uses_wavetables=False, fingerprints=fingerprints, measurements=measurements)

        fingerprints = {0: [1.0, 0.0]}
        engine_sequence = iter(())

        with patch.object(host, 'build_targets'), patch.object(official_banks.toolchain, 'run') as fat32, \
                patch.object(program_bank, 'build', side_effect=fake_build):
            for key in ('project', 'bank'):
                write_json(official.programs[0].source, {key: 0})
                _reject(lambda: official_banks.run(generate=True), 'take their address from')
            write_json(official.programs[0].source, {})
            engine_sequence = iter(('fm', 'fm'))
            _reject(lambda: official_banks.run(generate=True), 'are too close')
            engine_sequence = iter(('kick', 'fm'))
            fat32.reset_mock()
            official_banks.run(generate=True)
            assert [call.args[0][-1].name for call in fat32.call_args_list] == ['PROGRAM.SLT', 'PROGRAM.SLT']
            assert official.project_path.is_file()
            paths = [entry.path for entry in official.programs.values()]
            stamp = [path.stat().st_mtime_ns for path in paths]
            engine_sequence = iter(('kick', 'fm'))
            official_banks.run()
            engine_sequence = iter(('kick', 'fm'))
            official_banks.run(generate=True)
            assert [path.stat().st_mtime_ns for path in paths] == stamp
            paths[1].write_bytes(b'stale')
            engine_sequence = iter(('kick', 'fm'))
            _reject(official_banks.run, 'PROJ/P000/G07/B127/PROGRAM.SLT is stale')
            assert paths[1].read_bytes() == b'stale' and paths[0].stat().st_mtime_ns == stamp[0]


SHORT_SINGLE_BANK = 199


def _custom(root):
    source = root / 'mixed.json'
    starter = official_banks.catalog().programs[0].source
    rows = read_json(starter)['programs']
    sheet = {'project': 7, 'programs': [next(row for row in rows if row['engine'] == engine)
                                     for engine in ENGINE_NAMES if any(row['engine'] == engine for row in rows)]}
    write_json(source, sheet)
    official = root / 'SLATE'
    default = root / 'custom'
    banks = wavetable_author.load_manifest(wavetable_author.FACTORY)
    banks[SHORT_SINGLE_BANK] = wavetable_author.prepare_single('Short', [[0, 9000, 0, -9000], [0, 9000, 9000, 0]])
    wavetable_bank.write_library(banks, root)
    waves = wavetable_bank.bank_path(root, 0).parent
    with patch.object(official_banks, 'BANK_DIRECTORY', official), \
            patch.object(official_banks, 'CUSTOM_DIRECTORY', default), \
            patch.object(program_bank, 'spectral_energy', side_effect=AssertionError('unexpected FFT')):
        _reject(lambda: official_banks.prepare(source, output=official), 'managed by generate-banks')
        _reject(lambda: official_banks.prepare(source, output=root / 'BANK008.SLT'), 'must be PROGRAM.SLT')
        _reject(lambda: official_banks.prepare(source, project=preset_files.PROJECT_COUNT), 'outside')
        _reject(lambda: official_banks.prepare(source, bank=preset_files.BANK_COUNT), 'outside')
        summary = official_banks.prepare(source, project=8, bank=3, min_distance=0, waves=waves)
        assert summary.output == default / preset_files.file_name(preset_files.PROGRAM, 8, 3) and summary.pairs == 0
        assert set(summary.engines) == {row['engine'] for row in sheet['programs']}
        loaded = preset_files.SlotFile.load(summary.output)
        assert [loaded.name(row['slot']) for row in sheet['programs']] == [row['name'] for row in sheet['programs']]
        _reject(lambda: official_banks.prepare(source, project=8, bank=3), 'already exists')
        with patch.object(program_bank, 'build') as build:
            official_banks.prepare(source, output=summary.output, project=8, replace=True)
            assert build.call_args.args[1] == summary.output
            official_banks.prepare(source, min_distance=0)
            assert build.call_args.args[1] == default / preset_files.file_name(preset_files.PROGRAM, 7)

    output = root / 'invalid'
    _reject(lambda: official_banks.prepare(source, output=output, compare_against=[starter]), 'duplicate program names')
    for category in (None, 'UNKNOWN'):
        invalid = deepcopy(sheet)
        if category is None:
            del invalid['programs'][0]['category']
        else:
            invalid['programs'][0]['category'] = category
        write_json(source, invalid)
        _reject(lambda: official_banks.prepare(source, output=output), 'missing or unknown category')
    renamed = deepcopy(sheet)
    for row in renamed['programs']:
        row['name'] = f'Probe {row["engine"]}'
    write_json(source, renamed)
    _reject(lambda: official_banks.prepare(source, output=output, compare_against=[starter]), 'duplicate program sounds')
    for document, message in ((None, 'authored Program bank object'),
                              (sheet | {'project': True}, 'project must be an integer'),
                              (sheet | {'bank': preset_files.BANK_COUNT}, 'bank must be an integer'),
                              (sheet | {'checks': {'min_distance': True}}, 'min_distance'),
                              (sheet | {'checks': {'min_distance': float('inf')}}, 'min_distance')):
        write_json(source, document)
        _reject(lambda: official_banks.prepare(source, output=output), message)

    fm = next(row for row in sheet['programs'] if row['engine'] == 'fm')
    write_json(source, {'programs': [fm | {'settings': {'engine.fm.op1.level': .5},
                                          'operators': [{'level': .2}, {}, {}, {}]}]})
    _reject(lambda: official_banks.prepare(source, project=7, output=output), 'duplicates settings')
    write_json(source, {'programs': [fm | {'operators': [{'envelope': []}, {}, {}, {}]}]})
    _reject(lambda: official_banks.prepare(source, project=7, output=output), 'unknown envelope')
    morph = next(number for number, bank in banks.items() if bank.kind == wavetable_bank.MORPH)
    single = SHORT_SINGLE_BANK
    frames = banks[single].frames
    for lane, message in (({'bank': 200}, 'bank 200 is not in the wavetable library'),
                          ({'bank': morph}, 'FM operators play SINGLE banks'),
                          ({'bank': single, 'frame': frames + 1}, f'has {frames} frames')):
        write_json(source, {'programs': [fm | {'settings': {},
                                              'operators': [{'waveform': 'wt'} | lane, {}, {}, {}]}]})
        _reject(lambda: official_banks.prepare(source, project=7, output=output, waves=waves), message)
    empty = root / 'empty'
    empty.mkdir()
    _reject(lambda: official_banks.prepare(source, project=7, output=output, waves=empty), 'no wavetable banks')
    write_json(source, {'programs': [
        fm | {'slot': slot, 'name': f'Probe {slot}',
              'operators': [fm['operators'][0] | {'level': level}, *fm['operators'][1:]]}
        for slot, level in enumerate((0.5, 0.5000000001), 1)]})
    _reject(lambda: official_banks.prepare(source, project=7, output=output), 'duplicates another program sound')
    assert not output.exists()

    # Host verdicts from separate render batches are reported together.
    operators = lambda change: [operator | change for operator in fm['operators']]
    write_json(source, {'programs': [
        fm | {'slot': 1, 'name': 'Probe Silent', 'operators': operators({'level': 0.0})},
        fm | {'slot': 2, 'name': 'Probe Drone', 'operators': operators({'env.release.level': 0.5})}]})
    with patch.object(program_bank, 'RENDER_BATCH_SIZE', 1):
        try:
            official_banks.prepare(source, project=7, output=output, min_distance=0)
        except ValueError as error:
            report = str(error)
        else:
            raise AssertionError('accepted Programs that fail rendering')
    assert report.startswith('2 preset(s) failed rendering') and 'slot 001 (Probe Silent): silent during' in report \
        and 'slot 002 (Probe Drone): key' in report and 'after note-off' in report, report
    assert not output.exists()


def run():
    with TemporaryDirectory(prefix='slate-bank-tests-') as temporary:
        root = Path(temporary)
        _inventory(root)
        _custom(root)
    print('PASS Program banks: inventory and check-only writes, safe custom output, explicit levels and collisions')
