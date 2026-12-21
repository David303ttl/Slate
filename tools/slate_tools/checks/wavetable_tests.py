# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Independent USB wavetable bank byte vectors and writer validation."""

from dataclasses import replace
from hashlib import sha256
from pathlib import Path
import struct
from tempfile import TemporaryDirectory

from slate_tools.build import toolchain
from slate_tools.build.host import build_targets
from slate_tools.checks.wavetable_author_tests import check_authoring
from slate_tools.common.paths import ROOT
from slate_tools.generation.wavetable_format import FORMAT
from slate_tools.images import wavetable_author, wavetable_bank
from slate_tools.images.wavetable_mips import mip_rows, single_pcm

HEADER = struct.Struct("<8sIIBBHBB2sII16s16s32s32s")
ROW_SAMPLES = tuple(row["samples"] for row in FORMAT["rows"])
MORPH = wavetable_bank.MORPH
SINGLE = wavetable_bank.SINGLE
HEADER_BYTES = 128
FRAME_DIGEST_BYTES = 32
GOLDEN_BANK_SHA256 = {
    "MORPH-000": "53f9f01276b2f8cd446805962b8fa9413cb718833cd35f639672e11488db9ae8",
    "SINGLE-255": "ea6672a4649ff3b8d525d682089730f6405a907279805b05aa9dac8536b45a5f",
}


def _sample(frame, row, sample):
    return ((frame * 7919 + row * 1237 + sample * 31337 + 32768) % 65536) - 32768


def _pcm(kind, frames, start):
    """Independent fixture layout, row-major MORPH and frame-major SINGLE."""
    if kind == MORPH:
        order = ((frame, row) for row in range(start, len(ROW_SAMPLES)) for frame in range(frames))
    else:
        order = ((frame, row) for frame in range(frames) for row in range(start, len(ROW_SAMPLES)))
    values = []
    for frame, row in order:
        values.extend(_sample(frame, row, sample) for sample in range(ROW_SAMPLES[row]))
    return struct.pack(f"<{len(values)}h", *values)


def _bank(kind, name, frames, start):
    return wavetable_bank.Bank(name, kind, frames, start, _pcm(kind, frames, start))


def valid_vectors():
    """Return boundary-number fixture banks and their independent encoded bytes."""
    return tuple((number, bank, _oracle_encode(bank)) for number, bank in (
        (0, _bank(MORPH, "MORPH-000", 16, 1)),
        (127, _bank(SINGLE, "SINGLE-127", 1, 6)),
        (128, _bank(SINGLE, "SINGLE-128", 1, 6)),
        (255, _bank(SINGLE, "SINGLE-255", 32, 0)),
    ))


def _oracle_encode(bank):
    """Encode from the byte contract without calling the production writer."""
    frame_bytes = 2 * sum(ROW_SAMPLES[bank.start:])
    pcm_offset = HEADER_BYTES if bank.kind == MORPH else HEADER_BYTES + FRAME_DIGEST_BYTES * bank.frames
    if bank.kind == MORPH:
        directory = b""
        content = sha256(bank.pcm).digest()
    else:
        directory = b"".join(sha256(bank.pcm[index * frame_bytes:(index + 1) * frame_bytes]).digest()
                             for index in range(bank.frames))
        content = sha256(directory).digest()
    length = pcm_offset + len(bank.pcm)
    values = (b"SLATEWT1", 1, length, bank.kind, bank.frames, 128 if bank.kind == MORPH else 256,
              bank.start, len(ROW_SAMPLES) - bank.start, bytes(2), pcm_offset, len(bank.pcm),
              bank.name.encode("ascii").ljust(16, bytes(1)), bytes(16), content, bytes(32))
    header = bytearray(HEADER.pack(*values))
    header[96:128] = sha256(header[:96]).digest()
    return bytes(header) + directory + bank.pcm


def _reseal_header(data):
    data = bytearray(data)
    data[96:128] = sha256(data[:96]).digest()
    return bytes(data)


def malformed_cases(bank=None):
    """Return named corrupt files derived from current writer output for host reader tests."""
    bank = bank or _bank(SINGLE, "SINGLE", 3, 0)
    original = wavetable_bank.encode(bank)
    fields = HEADER.unpack(original[:HEADER_BYTES])
    cases = []

    def mutate(offset, value, label, reseal=True):
        changed = bytearray(original)
        changed[offset:offset + len(value)] = value
        if reseal:
            changed = bytearray(_reseal_header(changed))
        cases.append((label, bytes(changed)))

    bad_frames = b"\x0f" if bank.kind == MORPH else b"\x00"
    bad_cycle = struct.pack("<H", 256 if bank.kind == MORPH else 128)
    bad_start = b"\x00" if bank.kind == MORPH else b"\x07"
    for offset, value, label in (
        (0, b"INVALID!", "bad magic"), (8, struct.pack("<I", 2), "bad format"),
        (12, struct.pack("<I", len(original) - 1), "bad length"), (16, b"\x03", "bad kind"),
        (17, bad_frames, "bad frame count"), (18, bad_cycle, "bad cycle geometry"),
        (20, bad_start, "bad first row"), (21, b"\x01", "bad row count"),
        (22, b"\x01", "reserved header"), (24, struct.pack("<I", HEADER_BYTES + 1), "bad PCM offset"),
        (28, struct.pack("<I", fields[10] - 2), "bad PCM byte count"), (32, bytes(16), "empty name"),
        (32, b"A\0B" + bytes(13), "nonzero name padding"),
        (48, b"\x01" + bytes(15), "reserved name"), (64, b"x" * 32, "bad content digest"),
    ):
        mutate(offset, value, label)
    mutate(96, b"x" * 32, "bad header digest", reseal=False)
    for changed, label in ((original[:127], "short header"), (original[:-1], "truncated payload"),
                           (original + bytes(1), "trailing byte")):
        cases.append((label, changed))

    pcm_offset = fields[9]
    changed = bytearray(original)
    changed[pcm_offset] ^= 1
    cases.append(("altered selected frame", bytes(changed)))

    if bank.kind == SINGLE:
        directory_end = pcm_offset
        changed = bytearray(original)
        changed[HEADER_BYTES] ^= 1
        changed = bytearray(_reseal_header(changed))
        cases.append(("altered directory", bytes(changed)))

        if bank.frames > 1:
            changed = bytearray(original)
            changed[HEADER_BYTES + FRAME_DIGEST_BYTES] ^= 1
            changed = bytearray(_reseal_header(changed))
            changed[64:96] = sha256(changed[HEADER_BYTES:directory_end]).digest()
            cases.append(("altered non-selected frame digest", _reseal_header(changed)))
    return tuple(cases)


def _reject(call, label):
    try:
        call()
    except ValueError:
        return
    raise AssertionError(f"accepted invalid bank: {label}")


def _assert_same(expected, actual):
    assert (actual.name, actual.kind, actual.frames, actual.start, actual.pcm) == (
        expected.name, expected.kind, expected.frames, expected.start, expected.pcm)


def _format_vectors():
    morph = _bank(MORPH, "MORPH-000", 16, 1)
    single = _bank(SINGLE, "SINGLE-255", 32, 0)
    for bank in (morph, single, _bank(SINGLE, "SINGLE-001", 1, 6),
                 _bank(SINGLE, "X" * 16, 1, 6)):
        expected = _oracle_encode(bank)
        encoded = wavetable_bank.encode(bank)
        assert encoded == expected
        if bank.name in GOLDEN_BANK_SHA256:
            assert sha256(expected).hexdigest() == GOLDEN_BANK_SHA256[bank.name]
        assert wavetable_bank.encode(wavetable_bank.decode(encoded)) == encoded
        _assert_same(bank, wavetable_bank.decode(expected))
        assert len(expected) == HEADER.unpack_from(expected)[2]
        assert HEADER.unpack_from(expected)[0:2] == (b"SLATEWT1", 1)
        assert sha256(expected[:96]).digest() == expected[96:128]
        if bank.kind == MORPH:
            assert HEADER.unpack_from(expected)[9] == HEADER_BYTES
            assert HEADER.unpack_from(expected)[13] == sha256(bank.pcm).digest()
        else:
            pcm_offset = HEADER_BYTES + FRAME_DIGEST_BYTES * bank.frames
            assert HEADER.unpack_from(expected)[9] == pcm_offset
            assert expected[HEADER_BYTES:pcm_offset] == b"".join(
                sha256(bank.pcm[i * (len(bank.pcm) // bank.frames):
                                (i + 1) * (len(bank.pcm) // bank.frames)]).digest()
                for i in range(bank.frames))
    minimum = _oracle_encode(_bank(SINGLE, "MIN", 1, len(ROW_SAMPLES) - 1))
    maximum = _oracle_encode(single)
    assert len(minimum) == 224
    assert len(maximum) == FORMAT["single"]["max_frames"] * (FRAME_DIGEST_BYTES + 1280) + HEADER_BYTES


def _invalid_vectors():
    morph = _bank(MORPH, "MORPH", 16, 1)
    single = _bank(SINGLE, "SINGLE", 3, 0)
    for bank in (morph, single):
        for label, changed in malformed_cases(bank):
            _reject(lambda changed=changed: wavetable_bank.decode(changed), label)


def _names_and_paths(root):
    for name in ("", "X" * 17, "line\nfeed", "café", "bad\x01name"):
        assert not wavetable_bank.valid_name(name)
    assert wavetable_bank.valid_name("A") and wavetable_bank.valid_name("X" * 16)
    assert wavetable_bank.valid_name("bad/name")
    _reject(lambda: _bank(MORPH, "", 16, 1), "empty name")
    assert wavetable_bank.bank_number("W000.BIN") == 0
    assert wavetable_bank.bank_number("W255.BIN") == 255
    for filename in ("W256.BIN", "W00.BIN", "W0000.BIN", "BANK.BIN", "W-01.BIN"):
        _reject(lambda filename=filename: wavetable_bank.bank_number(filename), filename)
    assert wavetable_bank.bank_path(root, 0) == Path(root) / "WAVES" / "W000.BIN"
    assert wavetable_bank.bank_path(root, 255).name == "W255.BIN"
    for number in (-1, 256, True):
        _reject(lambda number=number: wavetable_bank.bank_path(root, number), f"bank number {number}")


def _directories(root):
    sparse = {number: bank for number, bank, _ in valid_vectors()}
    paths = []
    for number, bank in sparse.items():
        path = wavetable_bank.bank_path(root, number)
        wavetable_bank.write_bank(bank, path)
        _assert_same(bank, wavetable_bank.verify(path))
        assert path.read_bytes() == _oracle_encode(bank)
        paths.append(path)
    assert [wavetable_bank.bank_number(path) for path in sorted(paths)] == [0, 127, 128, 255]
    sparse_paths = sorted(path.name for path in (root / "WAVES").glob("W???.BIN"))
    assert sparse_paths == ["W000.BIN", "W127.BIN", "W128.BIN", "W255.BIN"]

    assert wavetable_bank.library(root) == sparse and wavetable_bank.library(root / "absent") == {}
    damaged = wavetable_bank.bank_path(root, 127)
    damaged.write_bytes(damaged.read_bytes()[:-1])
    listed = wavetable_bank.library(root)
    assert isinstance(listed[127], ValueError) and listed[128] == sparse[128]
    wavetable_bank.write_bank(sparse[127], damaged)

    old = sparse[0]
    renamed = replace(old, name="Renamed")
    old_bytes, renamed_bytes = wavetable_bank.encode(old), wavetable_bank.encode(renamed)
    assert old.pcm == renamed.pcm
    assert old_bytes[128:] == renamed_bytes[128:]
    assert old_bytes[:64] != renamed_bytes[:64]

    smallest = _bank(SINGLE, "Bank", 1, len(ROW_SAMPLES) - 1)
    for number in range(256):
        path = wavetable_bank.bank_path(root / "full", number)
        wavetable_bank.write_bank(replace(smallest, name=f"B{number:03d}"), path)
    full_paths = sorted((root / "full" / "WAVES").glob("W???.BIN"))
    assert len(full_paths) == 256
    assert [wavetable_bank.bank_number(path) for path in full_paths] == list(range(256))


def _selection_and_splitting():
    frames = [[((sample * (index + 3)) % 101) * 317 - 16000 for sample in range(256)]
              for index in range(33)]
    start, prepared = mip_rows(frames, 256)
    expected = [single_pcm(prepared, start, len(frames), index) for index in range(len(frames))]

    order = [32, 0, 19, 5]
    selected = wavetable_author.prepare_single("Selected", frames, order)
    assert selected.frames == len(order) and selected.kind == SINGLE and selected.cycle_samples == 256
    assert selected.pcm == b"".join(expected[index] for index in order)
    split = wavetable_author.split_single("Split", frames)
    assert [bank.frames for bank in split] == [32, 1]
    assert all(bank.kind == SINGLE and bank.cycle_samples == 256 for bank in split)
    assert b"".join(bank.pcm for bank in split) == b"".join(expected)
    for selection in ([], [33], [-1], [True], range(33), [0, 0]):
        _reject(lambda selection=selection: wavetable_author.prepare_single("Bad", frames, selection),
                "invalid frame selection")
    _reject(lambda: wavetable_author.prepare_single("Bad", frames), "more than 32 frames")


def _production_readers(root):
    targets = ("wavetable_assets_test", "wavetable_storage_test", "wavetable_residency_test")
    build_targets(*targets)
    for number, bank, expected in valid_vectors():
        encoded = wavetable_bank.encode(bank)
        assert encoded == expected
        (root / f"W{number:03d}.BIN").write_bytes(encoded)
        if number in (0, 255):
            for label, data in malformed_cases(bank):
                (root / f"bad{number:03d}-{label}.BIN").write_bytes(data)
    for target in targets:
        executable = ROOT / "build/host-tests" / (target + toolchain.host_executable_suffix())
        toolchain.run([executable, root])


def _rendering():
    targets = ("wavetable_source_test", "wavetable_source_portable_test", "wavetable_rows_test",
               "wavetable_flash_access_test")
    build_targets(*targets)
    for target in targets:
        toolchain.run([ROOT / "build/host-tests" / (target + toolchain.host_executable_suffix())])


def run():
    _format_vectors()
    _invalid_vectors()
    _selection_and_splitting()
    with TemporaryDirectory() as temporary:
        root = Path(temporary)
        _names_and_paths(root)
        _directories(root)
        _production_readers(root)
    _rendering()
    check_authoring()
    print("PASS independent bank bytes, integrity, sparse/full directory, residency, rendering and authoring checks")
