# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Catalog, generate and verify the factory Project, its Program banks and Pattern banks."""

from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory

from slate_tools.build import host, toolchain
from slate_tools.common import preset_files
from slate_tools.common.files import read_json
from slate_tools.common.paths import PROGRAM_BANK_PACKAGE, ROOT
from slate_tools.images import pattern_bank, program_bank, project_files, wavetable_author, wavetable_bank

CATALOG = ROOT / 'definitions/presets/official_banks.json'
BANK_DIRECTORY = PROGRAM_BANK_PACKAGE / 'SLATE'
CUSTOM_DIRECTORY = ROOT / 'build/program-banks'


@dataclass(frozen=True)
class OfficialBank:
    bank: int
    source: Path
    wavetables: bool
    title: str
    path: Path


@dataclass(frozen=True)
class OfficialCatalog:
    project: int
    project_path: Path
    pattern_source: Path
    programs: dict  # Program banks by number.
    wave_paths: dict  # Shared bank files by number; empty when no Program plays wavetables.


def _source(name, label):
    if (not isinstance(name, str) or Path(name).name != name or Path(name).suffix != '.json'
            or name == CATALOG.name):
        raise ValueError(f'{CATALOG}: invalid {label} source {name!r}')
    return CATALOG.with_name(name)


def _number(value, count, label):
    if type(value) is not int or not 0 <= value < count:
        raise ValueError(f'{CATALOG}: invalid {label} number {value!r}')
    return value


def catalog():
    """The factory Project with its Program banks and Pattern source. The shared banks ship when any Program plays
    them."""
    sheet = read_json(CATALOG)
    if (not isinstance(sheet, dict) or set(sheet) != {'project', 'patterns', 'programs'}
            or not isinstance(sheet['programs'], list)):
        raise ValueError(f'{CATALOG}: expected project, patterns and programs')
    project = _number(sheet['project'], preset_files.PROJECT_COUNT, 'project')
    entries, sources, titles = {}, set(), set()
    for row in sheet['programs']:
        if not isinstance(row, dict) or set(row) != {'bank', 'title', 'source', 'wavetables'}:
            raise ValueError(f'{CATALOG}: invalid Program bank entry {row!r}')
        number = _number(row['bank'], preset_files.BANK_COUNT, 'Program bank')
        if number in entries or row['source'] in sources:
            raise ValueError(f'{CATALOG}: duplicate Program bank {number} or source {row["source"]!r}')
        if type(row['wavetables']) is not bool:
            raise ValueError(f'{CATALOG}: invalid wavetable dependency for Program bank {number}')
        title = row['title']
        if (not isinstance(title, str) or title in titles
                or not preset_files.valid_name(title, preset_files.name_bytes(preset_files.PROGRAM))):
            raise ValueError(f'{CATALOG}: invalid or duplicate title for Program bank {number}')
        titles.add(title)
        entries[number] = OfficialBank(
            number, _source(row['source'], 'Program'), row['wavetables'], title,
            BANK_DIRECTORY / preset_files.file_name(preset_files.PROGRAM, project, number))
        sources.add(row['source'])
    if 0 not in entries:
        raise ValueError(f'{CATALOG}: Program bank 0 is required')
    numbers = ([row['number'] for row in read_json(wavetable_author.FACTORY)['banks']]
               if any(entry.wavetables for entry in entries.values()) else ())
    return OfficialCatalog(project, BANK_DIRECTORY / preset_files.file_name(preset_files.PROJECT, project),
                           _source(sheet['patterns'], 'Pattern'), dict(sorted(entries.items())),
                           {number: wavetable_bank.bank_path(BANK_DIRECTORY, number) for number in numbers})


def _bank_name_path(official, entry):
    return BANK_DIRECTORY / preset_files.file_name(preset_files.BANK_NAME, official.project, entry.bank)


def record_paths(official):
    """Every factory Project, Program, bank name and Pattern file."""
    return [official.project_path, *(entry.path for entry in official.programs.values()),
            *(_bank_name_path(official, entry) for entry in official.programs.values()),
            *(BANK_DIRECTORY / path for path in pattern_bank.output_paths(official.project, official.pattern_source))]


def _check_inventory(official, *, generate):
    expected = {*record_paths(official), *official.wave_paths.values()}
    actual = {path for path in BANK_DIRECTORY.rglob('*') if path.is_file()} if BANK_DIRECTORY.is_dir() else set()
    if extra := actual - expected:
        raise ValueError(f'unlisted factory files in {BANK_DIRECTORY}: '
                         f'{", ".join(sorted(path.relative_to(BANK_DIRECTORY).as_posix() for path in extra))}')
    if not generate and (missing := expected - actual):
        raise ValueError(f'missing factory files: '
                         f'{", ".join(sorted(path.relative_to(BANK_DIRECTORY).as_posix() for path in missing))}; '
                         'run generate-banks')


def run(*, generate=False):
    official = catalog()
    _check_inventory(official, generate=generate)
    host.build_targets('program_bank_reader')
    executable = ROOT / 'build/host-tests' / ('program_bank_reader' + toolchain.host_executable_suffix())
    with TemporaryDirectory(prefix='slate-official-banks-') as temporary:
        work = Path(temporary)
        previous, heard, staged, references = [], {}, {}, {}
        if official.wave_paths:
            wavetable_bank.write_library(wavetable_author.load_manifest(wavetable_author.FACTORY), work)
            staged = {path: wavetable_bank.bank_path(work, number) for number, path in official.wave_paths.items()}
        waves = wavetable_bank.bank_path(work, 0).parent
        for entry in official.programs.values():
            if any(number is not None for number in _authored_address(entry.source)):
                raise ValueError(f'{entry.source}: official sources take their address from {CATALOG.name}')
            destination = work / entry.path.relative_to(BANK_DIRECTORY)
            summary = program_bank.build(entry.source, destination,
                                         waves=waves if entry.wavetables else None,
                                         checks_override={'require_full_bank': True}, compare_against=previous,
                                         references=references)
            if summary.uses_wavetables != entry.wavetables:
                raise ValueError(f'Program bank {entry.bank:03}: authored wavetable dependency does not match '
                                 f'{CATALOG.name}')
            rendered = {item.slot: (item.engine, summary.fingerprints[item.slot])
                        for item in summary.measurements if item.slot in summary.fingerprints}
            program_bank.check_bank_spacing(entry.bank, rendered, heard)
            heard[entry.bank] = rendered
            toolchain.run([executable, destination])
            staged[entry.path] = destination
            staged[_bank_name_path(official, entry)] = project_files.rename_bank(
                work, official.project, entry.bank, entry.title)
            previous.append(entry.source)
        staged[official.project_path] = project_files.write_init_project(
            work / official.project_path.relative_to(BANK_DIRECTORY))
        relative_staged = {path.relative_to(BANK_DIRECTORY).as_posix(): value for path, value in staged.items()}
        pattern_bank.stage(official.project, relative_staged, work, official.pattern_source)
        staged = {BANK_DIRECTORY / path: value for path, value in relative_staged.items()}
        pattern_bank.verify_native_files(official.project, relative_staged, official.pattern_source)
        for path, staged_path in staged.items():
            if path.is_file() and path.read_bytes() == staged_path.read_bytes():
                continue
            if not generate:
                raise ValueError(f'{path.relative_to(BANK_DIRECTORY).as_posix()} is stale; run generate-banks and '
                                 'review the changes')
        if generate:
            for path, staged_path in staged.items():
                if path.is_file() and path.read_bytes() == staged_path.read_bytes():
                    continue
                path.parent.mkdir(parents=True, exist_ok=True)
                if path.suffix.upper() == '.SLT':
                    preset_files.SlotFile.load(staged_path).save(path)
                else:
                    path.write_bytes(staged_path.read_bytes())
    print(f'PASS factory Project {official.project}: {len(official.programs)} Program '
          f'bank{"" if len(official.programs) == 1 else "s"} {"generated" if generate else "up to date"}')


def _authored_address(source):
    """The optional project and bank numbers of an authored Program bank."""
    sheet = read_json(source)
    if not isinstance(sheet, dict):
        raise ValueError(f'{source}: expected an authored Program bank object')
    return program_bank.authored_address(source, sheet)


def prepare(source, *, project=None, bank=None, output=None, waves=None, min_distance=None,
            compare_against=(), replace=False):
    """Resolve one custom destination before allowing the builder to write it."""
    source = Path(source)
    authored_project, authored_bank = _authored_address(source)
    destination = program_bank.resolve_output(CUSTOM_DIRECTORY if output is None else Path(output),
                                              project if project is not None else authored_project,
                                              bank if bank is not None else authored_bank or 0)
    if (destination.absolute().is_relative_to(BANK_DIRECTORY.absolute())
            or destination.resolve().is_relative_to(BANK_DIRECTORY.resolve())):
        raise ValueError('the official bank directory is managed by generate-banks; choose another output')
    if destination.exists() and not replace:
        raise ValueError(f'{destination} already exists; choose another output or pass --replace')
    return program_bank.build(source, destination, waves=waves,
                              checks_override={'min_distance': min_distance} if min_distance is not None else None,
                              compare_against=compare_against)
