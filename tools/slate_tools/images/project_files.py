# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Project folders of a SLATE directory: lifecycle, slot transfer and references to shared wavetable banks."""

from dataclasses import dataclass
from pathlib import Path
import shutil
import struct
from tempfile import TemporaryDirectory

from slate_tools.common import preset_files
from slate_tools.common.preset_files import BANK_NAME, BANK_NAME_SLOT, PROGRAM, PROJECT, SlotFile
from slate_tools.images.preset_oracle import Record, bank_lanes
from slate_tools.images.preset_reader import COUNT, LINEAR_STEP, catalog, scalar_list, sound

PROJECT_SLOT = 1  # A Project file holds its one record in slot one.
ACID_WORKING_PATTERNS = preset_files.local_limits()['acid_working_slot_count']


@dataclass(frozen=True)
class BankReference:
    """One oscillator or operator of a stored sound that plays a shared bank."""

    project: int
    program_bank: int | None  # None, like the slot, in a Project snapshot.
    slot: int | None
    label: str
    part: str
    fm: bool
    bank: int
    frame: int


def project_path(slate, project):
    return Path(slate) / preset_files.project_folder(project)


def exists(slate, project):
    return project_path(slate, project).is_dir()


def file_path(slate, kind, project, bank=0):
    """Absolute path of a kind's file in one project and, for a banked kind, bank."""
    return Path(slate) / preset_files.file_name(kind, project, bank)


def banks(slate, project):
    """Bank numbers whose folder exists in the project, ascending."""
    return [bank for bank in range(preset_files.BANK_COUNT)
            if (Path(slate) / preset_files.bank_folder(project, bank)).is_dir()]


def _check(condition, message):
    if not condition:
        raise ValueError(message)


def bank_name(slate, project, bank):
    """The name of one bank folder; None when it is unnamed or its record cannot be read."""
    try:
        return SlotFile.load(file_path(slate, BANK_NAME, project, bank)).name(BANK_NAME_SLOT)
    except (OSError, ValueError):
        return None


def rename_bank(slate, project, bank, name):
    """Write one bank folder's name, creating the folder."""
    path = file_path(slate, BANK_NAME, project, bank)
    file = SlotFile.empty(path.name)
    file.put(BANK_NAME_SLOT, preset_files.name_payload(BANK_NAME, name))
    path.parent.mkdir(parents=True, exist_ok=True)
    file.save(path)
    return path


def init_project():
    """Payload of the INIT state: two SUB timbres and no sequencer content."""
    return catalog().payload(Record(PROJECT, ('sub', 'sub')))


def write_init_project(path):
    file = SlotFile.empty(Path(path).name)
    file.put(PROJECT_SLOT, init_project())
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    file.save(Path(path))
    return Path(path)


def summary(slate, project):
    """Present files, project-relative; None when the project is absent."""
    if not exists(slate, project):
        return None
    folder = project_path(slate, project)
    return {'files': sorted(entry.relative_to(folder).as_posix() for entry in folder.rglob('*') if entry.is_file())}


def new(slate, project):
    _check(not exists(slate, project), f'project {project} already exists')
    write_init_project(project_path(slate, project) / preset_files.kind_file(PROJECT))


def duplicate(slate, source, target):
    _check(exists(slate, source), f'project {source} does not exist')
    _check(not exists(slate, target), f'project {target} already exists')
    destination = project_path(slate, target)
    with TemporaryDirectory(dir=destination.parent) as scratch:
        staged = Path(scratch) / destination.name
        shutil.copytree(project_path(slate, source), staged)
        staged.rename(destination)


def delete(slate, project):
    _check(exists(slate, project), f'project {project} does not exist')
    shutil.rmtree(project_path(slate, project))


def move(slate, source, target):
    _check(exists(slate, source), f'project {source} does not exist')
    _check(not exists(slate, target), f'project {target} already exists')
    project_path(slate, source).rename(project_path(slate, target))


def swap(slate, first, second):
    _check(first != second and exists(slate, first) and exists(slate, second),
           'swap needs two different existing projects')
    left, right = project_path(slate, first), project_path(slate, second)
    parked = left.with_suffix('.swap')
    _check(not parked.exists(), f'Inspect {parked} before swapping. It may contain a Project.')
    left.rename(parked)
    moved = False
    try:
        right.rename(left)
        moved = True
        parked.rename(right)
    except OSError as error:
        try:
            if moved:
                left.rename(right)
            parked.rename(left)
        except OSError as failure:
            raise OSError(f'{error}. Swap recovery failed. Inspect {parked}, {left} and {right}: {failure}') from error
        raise


@dataclass
class SlotDocument:
    """Keep edits bound to the exact file and contents opened by the operator."""

    path: Path
    file: SlotFile
    original: bytes | None

    @classmethod
    def open(cls, path, *, create=False):
        path = Path(path).absolute()
        try:
            data = SlotFile.read_wire(path)
        except FileNotFoundError:
            if not create:
                raise
            return cls(path, SlotFile.empty(path.name), None)
        return cls(path, SlotFile.decode(path.name, data), data)

    def check_current(self):
        try:
            data = SlotFile.read_wire(self.path)
        except FileNotFoundError:
            data = None
        _check(data == self.original, f'{self.path} changed on disk. Reopen it before writing.')

    def save(self):
        self.check_current()
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.original = self.file.save(self.path)


def copy_slot(slate, kind, source_project, slot, target_project, target_slot, *, source_bank=0, target_bank=0,
              confirm=None):
    """Copy one Program or Pattern slot into another project or bank on the same key. A Program keeps its global wavetable bank numbers, and no shared bank file changes."""
    _check(kind in preset_files.SLOT_KINDS, 'only Program and Pattern slots are copied between projects')
    _check(exists(slate, target_project), f'project {target_project} does not exist')
    source_file = file_path(slate, kind, source_project, source_bank)
    _check(source_file.is_file(), f'project {source_project} has no {preset_files.kind_label(kind)} file')
    source = SlotFile.load(source_file)
    target_path = file_path(slate, kind, target_project, target_bank)
    payload = source.payload(slot)
    _check(payload is not None, f'slot {slot} is empty')
    target = SlotDocument.open(target_path, create=True)
    if target.file.record(target_slot) is not None:
        _check(confirm is not None, f'{target_path} slot {target_slot} is occupied')
        if not confirm(target_path, target_slot):
            return False
    target.file.put(target_slot, payload)
    target.save()
    return True


def _sound_banks(payload, position):
    """Yield (part, FM, bank, frame) of every lane of one sound that plays a bank."""
    engine, values = sound(payload, position)
    for part, bank, frame in bank_lanes(engine, values):
        yield part, engine == 'fm', values[bank], values[frame]


def program_dependencies(payload):
    """Map shared numbers to whether the Program requires SINGLE for FM."""
    return {bank: fm for _, fm, bank, _ in _sound_banks(payload, preset_files.local_limits()['program_metadata_bytes'])}


def _snapshot_banks(payload):
    _, position = scalar_list(payload, 0)
    pattern_bytes = len(catalog().default_acid_pattern())
    for timbre in 'AB':
        size, = COUNT.unpack_from(payload, position)
        position += COUNT.size
        for part, *reference in _sound_banks(payload[position:position + size], 0):
            yield f'{timbre} {part}', *reference
        _, position = scalar_list(payload, position + size)
        limits = preset_files.local_limits()
        position += limits['euclidean_cell_count'] * limits['euclidean_cell_bytes']
        position += 1 + LINEAR_STEP.size * payload[position] + ACID_WORKING_PATTERNS * pattern_bytes


def bank_references(slate):
    """Scan every Project snapshot and occupied Program slot of a key.

    Returns the references and the files that could not be read completely; their references are unknown."""
    references, incomplete = [], []
    for project in range(preset_files.PROJECT_COUNT):
        try:
            project_path(slate, project).stat()
        except FileNotFoundError:
            continue
        except OSError as error:
            incomplete.append(f'{preset_files.project_folder(project)}: {error}')
            continue
        for kind, bank in ((PROJECT, 0), *((PROGRAM, bank) for bank in range(preset_files.BANK_COUNT))):
            path = file_path(slate, kind, project, bank)
            name = preset_files.file_name(kind, project, bank)
            try:
                wire = SlotFile.read_wire(path)
            except FileNotFoundError:
                continue
            except OSError as error:
                incomplete.append(f'{name}: {error}')
                continue
            file = SlotFile.empty(path.name)
            for slot in file.slots:
                try:
                    record = file.read_slot(wire, slot)
                    if record is None:
                        continue
                    payload = record[preset_files.LOCAL_HEADER.size:]
                    if kind == PROJECT:
                        found = [BankReference(project, None, None, 'snapshot', *lane) for lane in _snapshot_banks(payload)]
                    else:
                        width = preset_files.name_bytes(PROGRAM)
                        label = payload[:width].rstrip(b'\0').decode('ascii')
                        found = [BankReference(project, bank, slot, label, *lane)
                                 for lane in _sound_banks(payload, preset_files.local_limits()['program_metadata_bytes'])]
                    references.extend(found)
                except (ValueError, KeyError, IndexError, struct.error) as error:
                    incomplete.append(f'{name}, slot {slot}: {error}')
                    if len(wire) != len(file.slots) * file.span:
                        break
    return references, incomplete
