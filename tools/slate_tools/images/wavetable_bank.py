# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Read and write one integrity-checked shared USB wavetable bank."""

from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path
import struct

from slate_tools.common.files import write_bytes
from slate_tools.common.text import ASCII_PRINTABLE_MAXIMUM_CODEPOINT, ASCII_PRINTABLE_MINIMUM_CODEPOINT
from slate_tools.common.preset_files import local_limits
from slate_tools.generation.wavetable_format import (
    FORMAT, FRAME_DIGEST_BYTES, HEADER, HEADER_BYTES, MAX_BANK_FILE_BYTES, PCM_BYTES, stored_samples,
)

MORPH = FORMAT["morph"]["kind"]
SINGLE = FORMAT["single"]["kind"]
NAME_MAX_CHARACTERS = struct.calcsize("<" + FORMAT["header"]["name"])
_HEADER_FIELDS = tuple(FORMAT["header"])
_ROWS = tuple(row["samples"] for row in FORMAT["rows"])
_PATH_LIMITS = local_limits()


def _geometry(kind, frames, start):
    if kind == MORPH:
        shape = FORMAT["morph"]
        if frames != shape["frames"] or start < shape["minimum_first_row"]:
            raise ValueError("MORPH bank geometry")
    elif kind == SINGLE:
        shape = FORMAT["single"]
        if not shape["min_frames"] <= frames <= shape["max_frames"]:
            raise ValueError("SINGLE frame count")
        if start < shape["minimum_first_row"]:
            raise ValueError("SINGLE first stored row")
    else:
        raise ValueError("unsupported wavetable bank kind")
    if type(start) is not int or start >= len(_ROWS):
        raise ValueError("wavetable first stored row")
    return shape


def valid_name(name):
    """Return whether name fits the fixed printable ASCII bank field."""
    return (isinstance(name, str) and 0 < len(name) <= NAME_MAX_CHARACTERS
            and all(ASCII_PRINTABLE_MINIMUM_CODEPOINT <= ord(character) <= ASCII_PRINTABLE_MAXIMUM_CODEPOINT
                    for character in name))


@dataclass(frozen=True)
class Bank:
    """Bank metadata and PCM bytes in their on-disk row/frame order."""

    name: str
    kind: int
    frames: int
    start: int
    pcm: bytes

    def __post_init__(self):
        if not valid_name(self.name):
            raise ValueError("bank name must be printable ASCII and fit the header")
        if any(type(value) is not int for value in (self.kind, self.frames, self.start)):
            raise ValueError("bank kind and geometry must be integers")
        _geometry(self.kind, self.frames, self.start)
        if type(self.pcm) is not bytes:
            raise ValueError("bank PCM must be immutable bytes")
        expected = self.frames * PCM_BYTES * stored_samples(self.start)
        if len(self.pcm) != expected:
            raise ValueError("bank PCM length does not match its geometry")

    @property
    def cycle_samples(self):
        """Base cycle length selected by the bank kind."""
        return FORMAT["morph"]["cycle_samples"] if self.kind == MORPH else FORMAT["single"]["cycle_samples"]

    def row_frames(self, row=None):
        """Return every stored frame at row, as signed PCM16 sample lists."""
        row = self.start if row is None else row
        if type(row) is not int or not self.start <= row < len(_ROWS):
            raise ValueError("requested mip row is not stored")
        length = _ROWS[row]
        if self.kind == MORPH:
            row_offset = PCM_BYTES * self.frames * stored_samples(self.start, row)
            offsets = (row_offset + frame * length * PCM_BYTES for frame in range(self.frames))
        else:
            frame_bytes = PCM_BYTES * stored_samples(self.start)
            row_offset = PCM_BYTES * stored_samples(self.start, row)
            offsets = (frame * frame_bytes + row_offset for frame in range(self.frames))
        return [list(struct.unpack_from(f"<{length}h", self.pcm, offset)) for offset in offsets]


def _pcm_offset(kind, frames):
    return HEADER_BYTES if kind == MORPH else HEADER_BYTES + FRAME_DIGEST_BYTES * frames


def _directory(bank):
    if bank.kind == MORPH:
        return b""
    stride = PCM_BYTES * stored_samples(bank.start)
    return b"".join(sha256(bank.pcm[i:i + stride]).digest() for i in range(0, len(bank.pcm), stride))


def encode(bank):
    """Encode a validated Bank with complete header and frame integrity data."""
    if not isinstance(bank, Bank):
        raise ValueError("expected a wavetable Bank")
    pcm_bytes = len(bank.pcm)
    pcm_offset = _pcm_offset(bank.kind, bank.frames)
    file_length = pcm_offset + pcm_bytes
    if file_length > MAX_BANK_FILE_BYTES:
        raise ValueError("wavetable bank exceeds the generated file bound")

    directory = _directory(bank)
    fields = {
        "magic": FORMAT["magic"].encode("ascii"),
        "format": FORMAT["version"],
        "file_length": file_length,
        "kind": bank.kind,
        "frame_count": bank.frames,
        "cycle_samples": bank.cycle_samples,
        "first_row": bank.start,
        "row_count": len(_ROWS) - bank.start,
        "reserved_a": bytes(struct.calcsize("<" + FORMAT["header"]["reserved_a"])),
        "pcm_offset": pcm_offset,
        "pcm_bytes": pcm_bytes,
        "name": bank.name.encode("ascii"),
        "reserved_b": bytes(struct.calcsize("<" + FORMAT["header"]["reserved_b"])),
        "content_sha256": sha256(directory or bank.pcm).digest(),
        "header_sha256": bytes(FRAME_DIGEST_BYTES),
    }
    prefix = HEADER.pack(*(fields[name] for name in _HEADER_FIELDS))[:-FRAME_DIGEST_BYTES]
    return prefix + sha256(prefix).digest() + directory + bank.pcm


def decode(data):
    """Decode and fully verify a bank file, including every SINGLE frame digest."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise ValueError("wavetable bank data must be bytes")
    if not HEADER_BYTES <= memoryview(data).nbytes <= MAX_BANK_FILE_BYTES:
        raise ValueError("wavetable bank file length")
    data = bytes(data)
    fields = dict(zip(_HEADER_FIELDS, HEADER.unpack_from(data), strict=True))
    if fields["magic"] != FORMAT["magic"].encode("ascii") or fields["format"] != FORMAT["version"]:
        raise ValueError("unsupported wavetable bank format")
    if any(fields["reserved_a"]) or any(fields["reserved_b"]):
        raise ValueError("wavetable bank reserved bytes must be zero")
    name = fields["name"].rstrip(b"\0").decode("ascii")
    kind, frames, start = fields["kind"], fields["frame_count"], fields["first_row"]
    shape = _geometry(kind, frames, start)
    if fields["cycle_samples"] != shape["cycle_samples"]:
        raise ValueError("wavetable base cycle geometry")
    if fields["row_count"] != len(_ROWS) - start:
        raise ValueError("wavetable mip row count")
    pcm_bytes = frames * PCM_BYTES * stored_samples(start)
    pcm_offset = _pcm_offset(kind, frames)
    if fields["pcm_bytes"] != pcm_bytes or fields["pcm_offset"] != pcm_offset:
        raise ValueError("wavetable PCM offset or byte count")
    expected_length = pcm_offset + pcm_bytes
    if fields["file_length"] != expected_length or len(data) != expected_length:
        raise ValueError("wavetable bank length or trailing bytes")
    if sha256(data[:HEADER_BYTES - FRAME_DIGEST_BYTES]).digest() != fields["header_sha256"]:
        raise ValueError("wavetable bank header digest")

    bank = Bank(name, kind, frames, start, data[pcm_offset:])
    directory = data[HEADER_BYTES:pcm_offset]
    if sha256(directory or bank.pcm).digest() != fields["content_sha256"]:
        raise ValueError("wavetable content digest")
    if directory != _directory(bank):
        raise ValueError("wavetable SINGLE frame digest")
    return bank


class DamagedBank(ValueError):
    """Retain the rejected bytes so edits can detect replacement after listing."""

    def __init__(self, error, data):
        super().__init__(str(error))
        self.data = data


def read_wire(path):
    with Path(path).open("rb") as source:
        return source.read(MAX_BANK_FILE_BYTES + 1)


def verify(path):
    """Read, decode and validate the complete bank at path."""
    try:
        data = read_wire(path)
    except OSError as error:
        raise ValueError(f"cannot read wavetable bank {path}") from error
    return decode(data)


def write_bank(bank, path):
    """Write a complete bank file to path."""
    data = encode(bank)
    output = Path(path)
    output.parent.mkdir(parents=True, exist_ok=True)
    write_bytes(output, data)


def bank_number(path):
    """Return the global number encoded by canonical Wnnn.BIN filenames."""
    filename = Path(path).name.upper()
    prefix = _PATH_LIMITS["wave_file_prefix"].upper()
    digits_count = _PATH_LIMITS["wave_file_digits"]
    suffix = "." + _PATH_LIMITS["wave_extension"].upper()
    if (not filename.startswith(prefix) or not filename.endswith(suffix)
            or len(filename) != len(prefix) + digits_count + len(suffix)):
        raise ValueError("bank filename must be W000.BIN through W255.BIN")
    digits = filename[len(prefix):-len(suffix)]
    if not all("0" <= digit <= "9" for digit in digits):
        raise ValueError("wavetable bank filename has invalid digits")
    number = int(digits)
    if number >= FORMAT["max_banks"]:
        raise ValueError("wavetable bank number outside the global range")
    return number


def bank_file(number):
    """Return the SLATE-relative path WAVES/Wnnn.BIN of a global bank number."""
    if type(number) is not int or not FORMAT["initial_bank_id"] <= number < FORMAT["max_banks"]:
        raise ValueError("wavetable bank number outside the global range")
    limits = _PATH_LIMITS
    return (f"{limits['wave_folder']}/{limits['wave_file_prefix']}{number:0{limits['wave_file_digits']}d}."
            f"{limits['wave_extension']}")


def bank_label(number):
    return Path(bank_file(number)).stem


def bank_path(slate, number):
    """Return the path of a global bank number in a SLATE directory."""
    return Path(slate) / bank_file(number)


def library(slate):
    """Return every bank file of a SLATE directory by number: a verified Bank, or the ValueError that rejects it."""
    folder = Path(slate) / _PATH_LIMITS["wave_folder"]
    banks = {}
    if not folder.is_dir():
        return banks
    for path in folder.iterdir():
        try:
            number = bank_number(path)
        except ValueError:
            continue
        if number in banks:
            raise ValueError(f"Conflicting filenames for {bank_file(number)}")

        try:
            data = read_wire(path)
        except FileNotFoundError:
            continue
        try:
            banks[number] = decode(data)
        except ValueError as error:
            banks[number] = DamagedBank(error, data)
    return dict(sorted(banks.items()))


def write_library(banks, slate):
    """Write banks keyed by global number into a SLATE directory."""
    for number, bank in banks.items():
        write_bank(bank, bank_path(slate, number))
