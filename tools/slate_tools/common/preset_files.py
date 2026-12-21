# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Sector-aligned preset files, local record framing and slot editing."""

from dataclasses import dataclass
from functools import cache
from pathlib import Path, PurePosixPath
import struct
from zlib import crc32

from slate_tools.common.files import read_json, write_bytes
from slate_tools.common.paths import ROOT

SECTOR_BYTES = 512
LENGTH_OFFSET = 12
LOCAL_MAGIC = b"SLTR"
LOCAL_FORMAT_VERSION = 1
LOCAL_HEADER = struct.Struct("<4sHBBHHII")
CRC_OFFSET = LOCAL_HEADER.size - struct.calcsize("<I")
@cache
def local_limits():
    return read_json(ROOT / 'firmware/generated/parameters/preset_limits.json')


@cache
def pattern_kinds():
    """Generated pattern kinds keyed by SLTR kind byte; each keeps its slots in one file per bank folder."""
    return {entry['kind']: entry for entry in local_limits()['pattern_kinds']}


PROGRAM = local_limits()['record_kinds']['program']
PROJECT = local_limits()['record_kinds']['project']
CONFIG = local_limits()['record_kinds']['config']
BANK_NAME = local_limits()['record_kinds']['bank_name']
BANK_NAME_SLOT = 1  # A bank name file holds its one record in slot one.
RECORD_SUFFIX = '.sltr'
WAVE_SUFFIX = '.' + local_limits()['wave_extension'].lower()
ACID_NOTE_MASK = 0x0F
ACID_OCTAVE_SHIFT = 4
ACID_OCTAVE_MASK = 0x03
ACID_ACCENT_BIT = 0x40
ACID_SLIDE_BIT = 0x80
STEP_KIND_BITS = 2
STEP_KIND_MASK = (1 << STEP_KIND_BITS) - 1


def pack_acid_pitch(note, octave, accent, slide):
    return (note | (octave << ACID_OCTAVE_SHIFT) |
            (ACID_ACCENT_BIT if accent else 0) |
            (ACID_SLIDE_BIT if slide else 0))


def unpack_acid_pitch(packed):
    return (packed & ACID_NOTE_MASK, (packed >> ACID_OCTAVE_SHIFT) & ACID_OCTAVE_MASK,
            bool(packed & ACID_ACCENT_BIT), bool(packed & ACID_SLIDE_BIT))


def pack_step_code(kind, condition):
    return kind | (condition << STEP_KIND_BITS)


def unpack_step_code(code):
    return code & STEP_KIND_MASK, code >> STEP_KIND_BITS


PROJECT_COUNT = local_limits()['project_count']
BANK_COUNT = local_limits()['bank_count']
ACID_PATTERN = next(kind for kind, entry in pattern_kinds().items() if entry['key'] == 'acid_pattern')
EDITABLE_KINDS = (PROGRAM, PROJECT, *pattern_kinds())
# Record files a SlotFile reads and writes; a bank name is renamed as a whole, not edited slot by slot.
FILE_KINDS = (*EDITABLE_KINDS, BANK_NAME)
# Bank files hold slots. A Project file holds its one snapshot.
SLOT_KINDS = (PROGRAM, *pattern_kinds())


def kind_label(kind):
    return ({PROGRAM: 'Program', PROJECT: 'Project', CONFIG: 'Config', BANK_NAME: 'Bank name'}.get(kind)
            or pattern_kinds()[kind]['label'])


def project_folder(project):
    """SLATE-relative folder of one project: PROJ/P000 .. PROJ/P127."""
    if type(project) is not int or not 0 <= project < PROJECT_COUNT:
        raise ValueError(f'project {project!r} outside 0-{PROJECT_COUNT - 1}')
    limits = local_limits()
    return (f"{limits['projects_folder']}/"
            f"{limits['project_folder_prefix']}{project:0{limits['project_folder_digits']}}")


def _file(base):
    return f"{base}.{local_limits()['record_extension']}"


def kind_file(kind):
    """File name of a kind inside its folder."""
    limits = local_limits()
    if kind == CONFIG:
        return _file(limits['config_file'])
    if kind == PROGRAM:
        return _file(limits['program_file'])
    if kind == PROJECT:
        return _file(limits['project_file'])
    if kind == BANK_NAME:
        return _file(limits['bank_name_file'])
    return _file(pattern_kinds()[kind]['file'])


def project_label(project):
    """Display label for one zero-based project folder index."""
    limits = local_limits()
    return f'{limits["project_folder_prefix"]}{project:0{limits["project_folder_digits"]}}'


def project_bank_label(bank):
    """Display label for one zero-based project-local bank folder index."""
    limits = local_limits()
    return f'{limits["bank_folder_prefix"]}{bank:0{limits["bank_folder_digits"]}}'


def slot_label(slot):
    """Display label for one one-based slot number sized to slot_max."""
    digits = len(str(local_limits()['slot_max']))
    return f'{slot:0{digits}}'


def bank_folder(project, bank=0):
    """SLATE-relative folder of one project-local bank, using generated group and bank geometry."""
    limits = local_limits()
    if type(bank) is not int or not 0 <= bank < BANK_COUNT:
        raise ValueError(f'bank {bank!r} outside 0-{BANK_COUNT - 1}')
    group = bank // limits['banks_per_group']
    return (f'{project_folder(project)}/'
            f'{limits["group_folder_prefix"]}{group:0{limits["group_folder_digits"]}}/'
            f'{project_bank_label(bank)}')


def file_name(kind, project=0, bank=0):
    """SLATE-relative file address; Config and Project require bank zero."""
    if kind_banked(kind):
        return f'{bank_folder(project, bank)}/{kind_file(kind)}'
    if bank != 0:
        raise ValueError(f'{kind_label(kind)} is unbanked')
    return kind_file(kind) if kind == CONFIG else f'{project_folder(project)}/{kind_file(kind)}'


def kind_banked(kind):
    """True when the kind keeps one file per bank folder."""
    return kind == BANK_NAME or kind in SLOT_KINDS


def _extent(maximum):
    return maximum, (maximum + SECTOR_BYTES - 1) // SECTOR_BYTES * SECTOR_BYTES


def layout(project=0, bank=0):
    """Yield (kind, SLATE-relative name, slots, maximum, span) for every record file of one project bank, its Project and
    Config."""
    limits = local_limits()
    numbered = range(1, limits['slot_max'] + 1)
    for kind, slots, key in (
        (PROGRAM, numbered, 'program_local_max_bytes'),
        (PROJECT, range(1, 2), 'project_local_max_bytes'),
        (CONFIG, range(1), 'config_local_max_bytes'),
    ):
        yield (kind, file_name(kind, project, bank if kind_banked(kind) else 0), slots, *_extent(limits[key]))
    for kind, entry in pattern_kinds().items():
        yield (kind, file_name(kind, project, bank), numbered, *_extent(entry['local_max_bytes']))


def records(directory, project=0, bank=0):
    header_bytes = local_limits()['local_header_bytes']
    for kind, name, slots, maximum, span in layout(project, bank):
        path = directory / name
        if not path.is_file():
            continue
        wire = path.read_bytes()
        if len(wire) != len(slots) * span:
            raise ValueError(f'{name} has an unexpected file size')
        for slot in slots:
            offset = (slot - slots.start) * span
            header = wire[offset:offset + header_bytes]
            if not any(header):
                continue
            size = header_bytes + struct.unpack_from('<I', header, LENGTH_OFFSET)[0]
            if size > maximum:
                raise ValueError(f'{name}, slot {slot} exceeds its record extent')
            yield (kind, slot), wire[offset:offset + size]


def name_bytes(kind):
    """Local name width at the start of a payload, or zero for unnamed kinds."""
    if kind in (PROGRAM, BANK_NAME):
        return local_limits()['program_name_bytes']
    return local_limits()['pattern_name_bytes'] if kind in pattern_kinds() else 0


def valid_name(name, width):
    return 0 < len(name) <= width and name[0] != ' ' and name.isascii() and name.isprintable()


def name_payload(kind, name):
    """The zero-padded name field of a named kind."""
    width = name_bytes(kind)
    if not valid_name(name, width):
        raise ValueError(f'name must be 1-{width} printable ASCII characters without a leading space')
    return name.encode('ascii').ljust(width, b'\0')


def _decode_name(payload, width):
    text, _, padding = payload[:width].partition(b'\0')
    name = text.decode('ascii', 'replace')
    if any(padding) or not valid_name(name, width):
        raise ValueError('invalid local record name')
    return name


def frame_local(kind, slot, payload):
    """Encode one SLTR record; its CRC-32 covers header bytes 0-15 and the payload."""
    prefix = LOCAL_HEADER.pack(LOCAL_MAGIC, LOCAL_FORMAT_VERSION, kind, 0, slot, 0, len(payload), 0)[:CRC_OFFSET]
    return prefix + struct.pack('<I', crc32(prefix + payload)) + payload


def unframe_local(record, kind, slot, maximum):
    """Validate SLTR framing, kind, slot, extent, CRC and local name; return the payload."""
    if len(record) < LOCAL_HEADER.size:
        raise ValueError('truncated local record')
    magic, version, actual_kind, reserved, actual_slot, reserved_word, length, checksum = \
        LOCAL_HEADER.unpack_from(record)
    if magic != LOCAL_MAGIC or version != LOCAL_FORMAT_VERSION or reserved or reserved_word:
        raise ValueError('invalid local record header')
    if actual_kind != kind or actual_slot != slot:
        raise ValueError(f'record kind {actual_kind} slot {actual_slot} does not match kind {kind} slot {slot}')
    if LOCAL_HEADER.size + length != len(record) or len(record) > maximum:
        raise ValueError('local record length outside its extent')
    payload = bytes(record[LOCAL_HEADER.size:])
    if crc32(bytes(record[:CRC_OFFSET]) + payload) != checksum:
        raise ValueError('local record CRC mismatch')
    width = name_bytes(kind)
    if width:
        if len(payload) < width:
            raise ValueError('local record name truncated')
        _decode_name(payload, width)
        if kind == BANK_NAME and len(payload) != width:
            raise ValueError('invalid bank name record')
        if kind == PROGRAM and (len(payload) <= width or payload[width] >= len(local_limits()['program_categories'])):
            raise ValueError('invalid Program category')
        if kind == PROGRAM:
            offset = local_limits()['program_metadata_bytes']
            if payload[offset:offset + struct.calcsize('<H')] != struct.pack('<H', local_limits()['engine_selector_id']):
                raise ValueError('invalid Program engine selector')
    return payload


def file_geometry(file_name):
    """Return (kind, slots, maximum, span) for an editable record file; its name alone selects the kind."""
    name = PurePosixPath(file_name.replace(chr(92), '/')).name.upper()
    bank_name = (BANK_NAME, kind_file(BANK_NAME), range(BANK_NAME_SLOT, BANK_NAME_SLOT + 1),
                 *_extent(local_limits()['bank_name_local_max_bytes']))
    for kind, kind_name, slots, maximum, span in (*layout(), bank_name):
        if kind in FILE_KINDS and PurePosixPath(kind_name).name.upper() == name:
            return kind, slots, maximum, span
    raise ValueError(f'{file_name} is not an editable Program, Project or Pattern file')


@dataclass
class SlotFile:
    """One sector-aligned preset file held as complete local records per slot."""

    file_name: str
    kind: int
    slots: range
    maximum: int
    span: int
    records: list

    @classmethod
    def empty(cls, file_name):
        kind, slots, maximum, span = file_geometry(file_name)
        return cls(file_name.upper(), kind, slots, maximum, span, [None] * len(slots))

    def read_slot(self, wire, slot):
        """Validate one independent record without accepting its neighbours for editing."""
        if len(wire) != len(self.slots) * self.span:
            raise ValueError(f'{self.file_name} has an unexpected file size')
        offset = self._index(slot) * self.span
        header = wire[offset:offset + LOCAL_HEADER.size]
        if not any(header):
            return None
        size = LOCAL_HEADER.size + struct.unpack_from('<I', header, LENGTH_OFFSET)[0]
        if size > self.maximum:
            raise ValueError('payload exceeds its record extent')
        record = bytes(wire[offset:offset + size])
        unframe_local(record, self.kind, slot, self.maximum)
        return record

    @classmethod
    def decode(cls, file_name, wire):
        file = cls.empty(file_name)
        for index, slot in enumerate(file.slots):
            try:
                file.records[index] = file.read_slot(wire, slot)
            except ValueError as error:
                raise ValueError(f'{file_name}, slot {slot}: {error}') from error
        return file

    @classmethod
    def load(cls, path):
        path = Path(path)
        return cls.decode(path.name, cls.read_wire(path))

    @staticmethod
    def read_wire(path):
        """Bound reads to the generated file size plus one byte to detect excess data."""
        with path.open('rb') as stream:
            _, slots, _, span = file_geometry(path.name)
            return stream.read(len(slots) * span + 1)

    def encode(self):
        wire = bytearray(len(self.slots) * self.span)
        for index, record in enumerate(self.records):
            if record is not None:
                wire[index * self.span:index * self.span + len(record)] = record
        return bytes(wire)

    def save(self, path):
        """Replace the file only after the complete, re-admitted image reaches the medium."""
        path = Path(path)
        wire = self.encode()
        type(self).decode(path.name, wire)
        write_bytes(path, wire)
        return wire

    def _index(self, slot):
        if slot not in self.slots:
            raise ValueError(f'slot {slot} outside {self.slots.start}-{self.slots[-1]}')
        return slot - self.slots.start

    def record(self, slot):
        return self.records[self._index(slot)]

    def payload(self, slot):
        record = self.record(slot)
        return None if record is None else unframe_local(record, self.kind, slot, self.maximum)

    def name(self, slot):
        payload = self.payload(slot)
        width = name_bytes(self.kind)
        return None if payload is None or not width else _decode_name(payload, width)

    def put(self, slot, payload):
        """Store a payload in a slot, restamping its slot field and CRC."""
        index = self._index(slot)
        record = None if payload is None else frame_local(self.kind, slot, payload)
        if record is not None:
            unframe_local(record, self.kind, slot, self.maximum)
        self.records[index] = record

    def clear(self, slot):
        self.put(slot, None)

    def copy(self, source, destination):
        self.put(destination, self.payload(source))

    def swap(self, first, second):
        first_payload, second_payload = self.payload(first), self.payload(second)
        self.put(first, second_payload)
        self.put(second, first_payload)

    def move(self, source, destination):
        """Move one slot and shift every slot between it and the destination by one."""
        self._index(source)
        self._index(destination)
        step = 1 if destination > source else -1
        for slot in range(source, destination, step):
            self.swap(slot, slot + step)

    def rename(self, slot, name):
        payload = self.payload(slot)
        if not name_bytes(self.kind) or payload is None:
            raise ValueError('only stored Programs and Patterns carry local names')
        self.put(slot, name_payload(self.kind, name) + payload[name_bytes(self.kind):])

    def export_record(self, slot):
        record = self.record(slot)
        if record is None:
            raise ValueError(f'slot {slot} is empty')
        return record

    def import_record(self, slot, record):
        """Admit a local record of this file's kind exported from any slot."""
        if len(record) < LOCAL_HEADER.size:
            raise ValueError('truncated local record')
        _, _, kind, _, source_slot, *_ = LOCAL_HEADER.unpack_from(record)
        if kind != self.kind:
            label = kind_label(kind) if kind in (*FILE_KINDS, CONFIG) else f'kind {kind}'
            raise ValueError(f'a {label} record does not match kind {kind_label(self.kind)}')
        self._index(source_slot)
        self.put(slot, unframe_local(record, self.kind, source_slot, self.maximum))
