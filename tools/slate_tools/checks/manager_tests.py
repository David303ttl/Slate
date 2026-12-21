# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Slate Manager slot-file editing, WAV conversion and guarded ROM DFU update checks."""

from hashlib import sha256
from io import BytesIO
import json
import math
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
from unittest.mock import Mock, patch
import wave

from slate_tools.checks import preset_fixtures
from slate_tools.common import preset_files
from slate_tools.common.paths import ROOT
from slate_tools.common.preset_files import ACID_PATTERN, PROGRAM, PROJECT, SlotFile
from slate_tools.device import firmware_update, developer_flash, usb_transport
from slate_tools.images import application_format as fmt
from slate_tools.images import application_image, wav_source, wave_library, wavetable_author, wavetable_bank

SLOT_PAYLOAD_BYTES = 40
CYCLE = 256
CYCLES = 8
SAMPLE_RATE_HZ = 48_000
PCM8_MAX_CODE = 127
OPTION_BYTES = bytes([0xFF, developer_flash.RDP_UNPROTECTED]) + bytes(6) + struct.pack("<H", 0x0FFF) + bytes(6)
FLASH_DESCRIPTOR = "@Internal Flash  /0x08000000/04*016Kg,01*064Kg,07*128Kg"
OPTION_DESCRIPTOR = "@Option Bytes  /0x1FFFC000/01*016 e"
STACK_TOP = 0x2001C000
EXECUTABLE_OFFSET = fmt.EXECUTABLE_MIN_OFFSET_BYTES
EXECUTABLE_BYTES = 256
BOOTLOADER_RESET_OFFSET = 0x200
BANK_FIXTURES = ROOT / "tests" / "fixtures" / "Banks"
BANK_SOURCE_RATE_HZ = 44_100
# Source cycle samples and prepared kind of each user WAV fixture by filename prefix.
BANK_FIXTURE_KINDS = {"bank": (256, "single"), "single": (256, "single"), "morph": (128, "morph")}


def _expect_error(kind, action, text=""):
    try:
        action()
    except kind as error:
        assert text in str(error), f"unexpected error text: {error}"
        return error
    raise AssertionError(f"expected {kind.__name__}")


def _payload(name, fill, kind=PROGRAM):
    width = preset_files.name_bytes(kind)
    prefix = name.encode("ascii").ljust(width, b"\0") if width else b""
    if kind == PROGRAM:
        prefix += bytes(1) + struct.pack("<H", preset_files.local_limits()["engine_selector_id"])
    return prefix + bytes([fill]) * SLOT_PAYLOAD_BYTES


def _slot_files():
    synthetic = preset_fixtures.LOCAL_SYNTHETIC
    payload = synthetic[preset_files.LOCAL_HEADER.size:]
    slot = preset_files.LOCAL_HEADER.unpack_from(synthetic)[4]
    assert preset_files.frame_local(PROGRAM, slot, payload) == synthetic
    _expect_error(ValueError, lambda: preset_files.unframe_local(synthetic, PROGRAM, slot, len(synthetic)), "engine selector")
    for kind, slot, label in ((PROGRAM, 7, "BASS 7"), (ACID_PATTERN, 128, "PAT"), (PROJECT, 1, None)):
        body = bytes(range(SLOT_PAYLOAD_BYTES))
        sound = struct.pack("<H", preset_files.local_limits()["engine_selector_id"]) + body if kind == PROGRAM else body
        oracle = preset_fixtures.frame(kind, sound, slot, label=label) if label else preset_fixtures.frame(kind, body, slot)
        assert preset_files.frame_local(kind, slot, _payload(label or "", 0, kind)[:-SLOT_PAYLOAD_BYTES] + body) == oracle

    bank = SlotFile.empty("program.slt")
    assert (bank.file_name, bank.kind, len(bank.slots)) == ("PROGRAM.SLT", PROGRAM, len(preset_fixtures.SLOTS))
    for slot, name in ((1, "ONE"), (2, "TWO"), (3, "THREE")):
        bank.put(slot, _payload(name, slot))
    wire = bank.encode()
    assert len(wire) == len(bank.slots) * bank.span
    reopened = SlotFile.decode("PROGRAM.SLT", wire)
    assert reopened.records == bank.records and reopened.encode() == wire

    bank.swap(1, 3)
    assert [bank.name(slot) for slot in (1, 2, 3)] == ["THREE", "TWO", "ONE"]
    bank.move(1, 3)
    assert [bank.name(slot) for slot in (1, 2, 3)] == ["TWO", "ONE", "THREE"]
    bank.move(3, 1)
    assert [bank.name(slot) for slot in (1, 2, 3)] == ["THREE", "TWO", "ONE"]
    bank.copy(2, 128)
    assert bank.payload(128) == bank.payload(2) and bank.record(128)[8:10] == struct.pack("<H", 128)
    bank.rename(128, "COPY OF TWO")
    assert bank.name(128) == "COPY OF TWO" and bank.payload(128)[preset_files.name_bytes(PROGRAM):] == \
        bank.payload(2)[preset_files.name_bytes(PROGRAM):]
    for bad in ("", " LEADING", "X" * (preset_files.name_bytes(PROGRAM) + 1), "TAB\tNAME", "NÄME"):
        _expect_error(ValueError, lambda bad=bad: bank.rename(128, bad), "name")
    bank.clear(128)
    assert bank.record(128) is None
    exported = bank.export_record(1)
    bank.import_record(64, exported)
    assert bank.name(64) == "THREE" and bank.record(64) == preset_files.frame_local(PROGRAM, 64, bank.payload(1))
    _expect_error(ValueError, lambda: bank.export_record(100), "empty")
    project = SlotFile.empty("proj/p003/project.slt")
    assert (project.file_name, project.kind, list(project.slots)) == ("PROJ/P003/PROJECT.SLT", PROJECT, [1])
    _expect_error(ValueError, lambda: SlotFile.empty("NOTES.SLT"), "not an editable")
    _expect_error(ValueError, lambda: project.import_record(1, exported), "does not match kind")
    project.put(1, bytes(SLOT_PAYLOAD_BYTES))
    assert project.name(1) is None
    _expect_error(ValueError, lambda: project.rename(1, "X"), "local names")
    _expect_error(ValueError, lambda: project.put(2, b""), "outside")
    _expect_error(ValueError, lambda: SlotFile.empty("CONFIG.SLT"), "not an editable")
    _expect_error(ValueError, lambda: SlotFile.empty("PROGRAM2.SLT"), "not an editable")
    _expect_error(ValueError, lambda: bank.put(len(bank.slots) + 1, b""), "outside")
    _expect_error(ValueError, lambda: bank.put(1, bytes(bank.maximum)), "extent")

    wire = bank.encode()
    outside = bank.slots.stop
    invalid = preset_files.frame_local(PROGRAM, outside, bank.payload(1))
    _expect_error(ValueError, lambda: bank.import_record(1, invalid), "outside")
    _expect_error(ValueError, lambda: bank.move(1, outside), "outside")
    assert bank.encode() == wire
    offset = (2 - 1) * bank.span
    for position, label in ((preset_files.CRC_OFFSET, "CRC"), (0, "header"), (8, "slot"),
                            (preset_files.LOCAL_HEADER.size, "name")):
        damaged = bytearray(wire)
        damaged[offset + position] ^= 0xFF if label == "name" else 1
        _expect_error(ValueError, lambda damaged=damaged: SlotFile.decode("PROGRAM.SLT", bytes(damaged)))
    _expect_error(ValueError, lambda: SlotFile.decode("PROGRAM.SLT", wire[:-1]), "file size")

    with TemporaryDirectory() as temporary:
        path = Path(temporary) / preset_files.file_name(PROGRAM, 2)
        path.parent.mkdir(parents=True)
        bank.save(path)
        assert path.read_bytes() == wire
        assert {slot: record for (_, slot), record in preset_files.records(Path(temporary), 2)} == \
            {slot: record for slot, record in zip(bank.slots, bank.records) if record is not None}
        corrupt = bytearray(wire)
        corrupt[preset_files.CRC_OFFSET] ^= 1
        path.write_bytes(corrupt)
        _expect_error(ValueError, lambda: SlotFile.load(path), "CRC")
        assert path.read_bytes() == corrupt
        assert [entry.name for entry in path.parent.iterdir()] == ["PROGRAM.SLT"]

    # Each banked kind keeps its slots in its own file of a bank folder.
    patterns = SlotFile.empty("acid.slt")
    assert (patterns.file_name, patterns.kind) == ("ACID.SLT", ACID_PATTERN)
    assert preset_files.file_name(ACID_PATTERN, 2) == "PROJ/P002/G00/B000/ACID.SLT"
    assert preset_files.file_name(ACID_PATTERN, 2, 17) == "PROJ/P002/G01/B017/ACID.SLT"
    assert preset_files.file_name(PROGRAM, 2, 17) == "PROJ/P002/G01/B017/PROGRAM.SLT"
    assert preset_files.file_name(PROJECT, 2) == "PROJ/P002/PROJECT.SLT"
    _expect_error(ValueError, lambda: preset_files.file_name(PROJECT, 2, 1), "unbanked")
    _expect_error(ValueError,
                  lambda: preset_files.file_name(ACID_PATTERN, 2, preset_files.BANK_COUNT), "outside")
    _expect_error(ValueError, lambda: preset_files.project_folder(preset_files.PROJECT_COUNT), "outside")
    assert patterns.maximum == preset_files.pattern_kinds()[ACID_PATTERN]["local_max_bytes"]
    patterns.put(9, _payload("GROOVE", 9, ACID_PATTERN))
    _expect_error(ValueError, lambda: patterns.import_record(1, exported), "does not match kind ACID Pattern")
    _expect_error(ValueError, lambda: bank.import_record(1, patterns.export_record(9)), "does not match kind Program")
    _expect_error(ValueError, lambda: SlotFile.empty("NOTES.SLT/ACID"), "not an editable")
    _expect_error(ValueError, lambda: SlotFile.empty("OTHER/NOTES.SLT"), "not an editable")
    with TemporaryDirectory() as temporary:
        folder = Path(temporary)
        (folder / preset_files.bank_folder(2)).mkdir(parents=True)
        bank.save(folder / preset_files.file_name(PROGRAM, 2))
        patterns.save(folder / preset_files.file_name(ACID_PATTERN, 2))
        assert SlotFile.load(folder / preset_files.file_name(ACID_PATTERN, 2)).name(9) == "GROOVE"
        assert SlotFile.load(folder / preset_files.file_name(PROGRAM, 2)).kind == PROGRAM
        stored = dict(preset_files.records(folder, 2))
        assert stored[ACID_PATTERN, 9] == patterns.record(9) and stored[PROGRAM, 1] == bank.record(1)


def _project_operations():
    """Project folders: lifecycle, slot copies that keep bank numbers, and the reference scan."""
    from slate_tools.generation import parameters
    from slate_tools.images import project_files
    from slate_tools.images.preset_oracle import Oracle, Record

    oracle = Oracle(*parameters.inputs())
    with TemporaryDirectory() as temporary:
        slate = Path(temporary)
        project_files.new(slate, 0)
        assert project_files.summary(slate, 0)["files"] == ["PROJECT.SLT"]
        assert project_files.summary(slate, 1) is None
        _expect_error(ValueError, lambda: project_files.new(slate, 0), "already exists")
        project_files.duplicate(slate, 0, 3)
        assert project_files.project_path(slate, 3).joinpath("PROJECT.SLT").read_bytes() == \
            project_files.project_path(slate, 0).joinpath("PROJECT.SLT").read_bytes()
        _expect_error(ValueError, lambda: project_files.duplicate(slate, 0, 3), "already exists")
        project_files.new(slate, 5)
        (project_files.project_path(slate, 5) / "MARK.TXT").write_text("five")
        left, right = (project_files.project_path(slate, i) for i in (3, 5))
        rename = Path.rename
        for rejected in ((right, left), (left.with_suffix(".swap"), right)):
            def interrupted(path, target):
                if (path, target) == rejected:
                    raise OSError("swap interrupted")
                return rename(path, target)
            with patch.object(Path, "rename", interrupted):
                _expect_error(OSError, lambda: project_files.swap(slate, 3, 5), "swap interrupted")
            assert left.is_dir() and (right / "MARK.TXT").read_text() == "five"
            assert not left.with_suffix(".swap").exists()
        with patch.object(shutil, "copytree", side_effect=OSError("disk full")):
            _expect_error(OSError, lambda: project_files.duplicate(slate, 3, 4), "disk full")
        assert not project_files.exists(slate, 4)
        project_files.swap(slate, 3, 5)
        assert (project_files.project_path(slate, 3) / "MARK.TXT").read_text() == "five"
        assert not (project_files.project_path(slate, 5) / "MARK.TXT").exists()
        project_files.move(slate, 3, 9)
        assert not project_files.exists(slate, 3) and (project_files.project_path(slate, 9) / "MARK.TXT").is_file()
        project_files.delete(slate, 9)
        assert not project_files.exists(slate, 9)
        _expect_error(ValueError, lambda: project_files.delete(slate, 9), "does not exist")
        _expect_error(ValueError, lambda: preset_files.project_folder(preset_files.PROJECT_COUNT), "outside")

        # A Program copy keeps its bank numbers, frames and sound bytes.
        wavetable = Record(PROGRAM, ("wavetable",), label="CARRY", edits={
            (0, "engine.wt.osc1.bank"): 5, (0, "engine.wt.osc2.bank"): 255, (0, "engine.wt.osc2.frame"): 32})
        fm = Record(PROGRAM, ("fm",), label="OPS", edits={
            (0, "engine.fm.op2.waveform"): "wt", (0, "engine.fm.op2.bank"): 5, (0, "engine.fm.op2.frame"): 7,
            (0, "engine.fm.op3.bank"): 9})
        programs = SlotFile.empty("PROGRAM.SLT")
        for slot, record in ((3, wavetable), (9, fm)):
            programs.put(slot, record.label.encode().ljust(preset_files.local_limits()["program_metadata_bytes"], bytes(1)) +
                         oracle.payload(record))
        programs_path = project_files.file_path(slate, PROGRAM, 0)
        programs_path.parent.mkdir(parents=True)
        programs.save(programs_path)
        project_files.new(slate, 1)
        project_files.copy_slot(slate, PROGRAM, 0, 3, 1, 7, target_bank=17)
        copied = SlotFile.load(project_files.file_path(slate, PROGRAM, 1, 17))
        assert copied.name(7) == "CARRY" and copied.payload(7) == programs.payload(3)
        # Copies address banks on both sides and create the target folder.
        assert "G01/B017/PROGRAM.SLT" in project_files.summary(slate, 1)["files"]
        assert project_files.banks(slate, 1) == [17]
        acid = SlotFile.empty("ACID.SLT")
        acid.put(4, _payload("RIFF", 4, ACID_PATTERN))
        acid_path = project_files.file_path(slate, ACID_PATTERN, 0, 3)
        acid_path.parent.mkdir(parents=True)
        acid.save(acid_path)
        project_files.copy_slot(slate, ACID_PATTERN, 0, 4, 1, 9, source_bank=3, target_bank=17)
        assert project_files.banks(slate, 1) == [17]
        assert "G01/B017/ACID.SLT" in project_files.summary(slate, 1)["files"]
        assert SlotFile.load(project_files.file_path(slate, ACID_PATTERN, 1, 17)).name(9) == "RIFF"
        _expect_error(ValueError, lambda: project_files.copy_slot(slate, ACID_PATTERN, 1, 9, 1, 1, source_bank=3),
                      "no ACID Pattern")
        _expect_error(ValueError, lambda: project_files.copy_slot(slate, PROGRAM, 0, 40, 1, 1), "empty")
        _expect_error(ValueError, lambda: project_files.copy_slot(slate, PROJECT, 0, 1, 1, 1), "between projects")

        # The scan reads both snapshot timbres and every occupied slot of every Program bank.
        snapshot = SlotFile.empty("PROJECT.SLT")
        snapshot.put(project_files.PROJECT_SLOT, oracle.payload(Record(
            PROJECT, ("sub", "wavetable"), phrases=((("note", 1, 100), ("rest", 0, 100)), (("tie", 0, 100),)),
            edits={(1, "engine.wt.osc1.bank"): 12, (1, "engine.wt.osc2.bank"): 5})))
        project_files.new(slate, preset_files.PROJECT_COUNT - 1)
        snapshot.save(project_files.file_path(slate, PROJECT, preset_files.PROJECT_COUNT - 1))
        references, incomplete = project_files.bank_references(slate)
        found = {(item.project, item.program_bank, item.slot, item.part, item.fm, item.bank, item.frame) for item in references}
        assert not incomplete and len(references) == len(found) and found == {
            (0, 0, 3, "OSC1", False, 5, 1), (0, 0, 3, "OSC2", False, 255, 32), (0, 0, 9, "OP2", True, 5, 7),
            (1, 17, 7, "OSC1", False, 5, 1), (1, 17, 7, "OSC2", False, 255, 32),
            (127, None, None, "B OSC1", False, 12, 1), (127, None, None, "B OSC2", False, 5, 1)}, found
        damaged = bytearray(programs_path.read_bytes())
        damaged[programs.span * 2 + preset_files.LOCAL_HEADER.size] ^= 1
        programs_path.write_bytes(damaged)
        partial, incomplete = project_files.bank_references(slate)
        assert len(partial) == 5 and any(ref.slot == 9 for ref in partial)
        assert len(incomplete) == 1 and incomplete[0].startswith("PROJ/P000/G00/B000/PROGRAM.SLT, slot 3"), incomplete
        _expect_error(ValueError, lambda: SlotFile.load(programs_path), "CRC")

        morph = wavetable_author.prepare_morph("Sweep", [[0, 9000, 0, -9000], [0, 100, 9000, -9100]])
        short = wavetable_author.prepare_single("Short", [[0, 9000, 0, -9000]] * 3)
        programs.save(programs_path)
        for original, bank, operator, oscillator in (
                (morph, None, "becomes silent", "no longer loads"),
                (short, morph, "no longer loads: FM", "changes from SINGLE to MORPH"),
                (morph, short, "plays frame 3 instead of 7", "changes from MORPH to SINGLE")):
            wavetable_bank.write_library({5: original}, slate)
            lines = wave_library.review(slate, {5: bank}).lines[1:]
            assert len(lines) == 4 and lines[-4].startswith("P000 B000 slot 003 CARRY OSC1: " + oscillator), lines
            assert sum(line.startswith("P000 B000 slot 009 OPS OP2: ") and operator in line for line in lines) == 1, lines
            assert any(line.startswith("P127 snapshot B OSC2: " + oscillator) for line in lines), lines
        assert wave_library.review(slate, {200: short}).lines == ["Add WAVES/W200.BIN"]
        wave_library.review(slate, {5: None}).apply()
        programs_path.write_bytes(damaged)

        # A missing destination bank can already have dependents, even beside a bad slot.
        wavetable_bank.write_library({12: morph, 255: short}, slate)
        edit = wave_library.relocate(slate, 12, 5, move=True)
        assert any("OPS OP2" in line and "no longer loads" in line for line in edit.lines)
        assert any("snapshot B OSC1" in line for line in edit.lines)
        assert any("Incomplete scan" in line for line in edit.lines)
        wavetable_bank.write_library({5: short}, slate)
        _expect_error(ValueError, edit.apply, "changed")
        assert wavetable_bank.library(slate)[12] == morph

        programs.save(programs_path)
        source = project_files.SlotDocument.open(programs_path)
        other = slate / "other"
        project_files.new(other, 7)
        wavetable_bank.write_library({5: morph}, other)
        def transfer(slot):
            return wave_library.program_transfer(slate, source, slot, other, 7, 127, 128)

        edit, destination = transfer(3)
        assert any("Replace WAVES/W005.BIN" in line for line in edit.lines)
        assert any("Add WAVES/W255.BIN" in line for line in edit.lines)
        with patch.object(destination, "save", side_effect=OSError("disk full")):
            _expect_error(OSError, lambda: edit.apply(destination), "disk full")
        assert not destination.path.exists() and wavetable_bank.library(other) == {5: morph}
        edit.apply(destination)
        assert SlotFile.load(destination.path).payload(128) == programs.payload(3)
        assert wavetable_bank.library(other) == {5: short, 255: short}
        wavetable_bank.write_library({5: morph}, slate)
        _expect_error(ValueError, lambda: transfer(9), "requires SINGLE")
        wave_library.review(slate, {5: None}).apply()
        _expect_error(ValueError, lambda: transfer(3), "W005.BIN")
        assert SlotFile.load(destination.path).payload(128) == programs.payload(3)


def _slot_previews():
    """Compare previews with the authored banks and independent codec vectors."""
    from slate_tools.generation import parameters
    from slate_tools.images import pattern_bank
    from slate_tools.images.preset_oracle import EUCLIDEAN_PATTERN, LINEAR_PATTERN, Oracle, Record
    from slate_tools.images.preset_preview import PULSE, REST, TIE, Step, describe

    oracle = Oracle(*parameters.inputs())
    banks = pattern_bank.load(0)
    for (_, _, kind), file in banks.items():
        before = file.encode()
        for slot in file.slots:
            if file.record(slot) is not None:
                assert describe(kind, file.payload(slot)).steps
        assert file.encode() == before

    def preview(kind, bank=0, slot=1):
        return describe(kind, banks[0, bank, kind].payload(slot))

    acid = preview(ACID_PATTERN)
    assert acid.summary == "16 notes / 16 steps" and "4/4" in acid.detail and "1/16" in acid.detail
    assert acid.steps[:7] == (Step("C2", "A"), Step("C2"), Step("C3"), Step("C2"), Step("C2", "A"),
                              Step("C#2", "↗"), Step("C2"))
    assert acid.steps[14] == Step("C#3", "↗")
    assert preview(LINEAR_PATTERN).steps[:7] == (Step("-12", "118"), Step("-12", "52"), Step("0", "88"), REST,
                                                 Step("-12", "88"), Step("-12", "52"), Step("-11", "118"))
    triplet = preview(ACID_PATTERN, slot=101)
    assert triplet.summary == "12 notes / 12 steps" and "1/8 triplet" in triplet.detail
    assert (preview(ACID_PATTERN, slot=102).steps[1], preview(ACID_PATTERN, slot=63).steps[1]) == (TIE, TIE)
    assert len(preview(ACID_PATTERN, slot=113).steps) == 64
    silent = preview(EUCLIDEAN_PATTERN, slot=128)
    assert silent.steps == (REST,) * 16 and silent.summary == "0 pulses / 16 steps"
    long = preview(EUCLIDEAN_PATTERN, 1, 10)
    assert len(long.steps) == 64 and long.steps.count(PULSE) == 19 and long.steps[17] == PULSE
    assert preview(EUCLIDEAN_PATTERN, 1, 15).steps == (REST,) * 63 + (PULSE,)
    assert preview(EUCLIDEAN_PATTERN, 1, 128).steps == (PULSE,) * 64
    assert "lock off" in preview(EUCLIDEAN_PATTERN, 1, 14).detail

    def local(record):
        width = preset_files.local_limits()["program_metadata_bytes"] if record.kind == PROGRAM else preset_files.name_bytes(record.kind)
        return b"Test".ljust(width, bytes(1)) + oracle.payload(record)

    phrase = Record(LINEAR_PATTERN, phrases=((("note", -127, 1), ("tie", 0, 100), ("note", 127, 127)), ()))
    assert describe(phrase.kind, local(phrase)).steps == (Step("-127", "1"), TIE, Step("+127", "127"))
    vector = bytearray(oracle.default_acid_pattern())
    vector[0] = 0xfc
    vector[-3:] = bytes((1, 1, 1))
    short = describe(ACID_PATTERN, local(Record(ACID_PATTERN, pattern_payload=bytes(vector))))
    assert short.steps == (Step("C6", "A↗"),) and "3/4" in short.detail and "triplet" in short.detail
    for engine, text, edits in (
        ("sub", "Saw", {(0, "mod.lfo.1.rate"): 0.01}),
        ("acid", "SAW", {}),
        ("kick", "Click  METL", {(0, "engine.kick.click.beater"): "METL"}),
        ("wavetable", "W255 frame 32", {(0, "engine.wt.osc1.bank"): 255, (0, "engine.wt.osc1.frame"): 32}),
        ("fm", "OP2  W005", {(0, "engine.fm.op2.waveform"): "wt", (0, "engine.fm.op2.bank"): 5,
                             (0, "engine.fm.op3.bank"): 9}),
    ):
        program = describe(PROGRAM, local(Record(PROGRAM, (engine,), edits=edits)))
        assert engine.upper() in program.summary and text in program.detail
        assert [e.name for e in program.envelopes] == (["Amp"] if engine not in ("fm", "kick") else []) + ["Filter", "Mod 1", "Mod 2"]
        assert "W009" not in program.detail
    vector[0] = 0xff
    for record in (Record(LINEAR_PATTERN), Record(ACID_PATTERN, pattern_payload=bytes(vector)),
                   Record(EUCLIDEAN_PATTERN, edits={(0, "euclidean.pulses"): 17})):
        assert describe(record.kind, local(record)).summary == "Preview unavailable"
    for kind in preset_files.SLOT_KINDS:
        assert describe(kind, _payload("Broken", 255, kind)).summary == "Preview unavailable"


def _manager_window():
    """Exercise native Windows widgets with temporary media and isolated preferences."""
    from slate_tools.images import pattern_bank, project_files
    from slate_tools.manager import app

    with TemporaryDirectory() as temporary, patch("slate_tools.manager.flasher_tab.port_names", return_value=[]):
        root = Path(temporary)
        slate = root / "SLATE"
        other = root / "Other"
        other.mkdir()
        project_files.new(slate, 0)
        project_files.new(slate, 1)
        for (project, bank, kind), file in pattern_bank.load(0).items():
            path = project_files.file_path(slate, kind, project, bank)
            path.parent.mkdir(parents=True, exist_ok=True)
            file.save(path)
        preference = root / "settings" / "folder.txt"
        with patch.object(app, "LAST_FOLDER", preference):
            window = app.App()
            window.withdraw()
            try:
                window.update()
                from tkinter import ttk
                style = ttk.Style(window)
                assert window.cget("background") == app.theme.PANEL
                assert window.log_view.cget("background") == app.theme.FIELD
                assert window.waves.preview.canvas.cget("background") == app.theme.FIELD
                assert style.lookup("Library.Treeview", "background", ("selected",)) == app.theme.SELECT
                assert style.lookup("TCombobox", "fieldbackground", ("readonly",)) == app.theme.FIELD
                library = window.library
                assert window.notebook.select() == str(library) and window.slate is None
                with patch("tkinter.filedialog.askdirectory", return_value=str(root)):
                    window.browse()
                assert window.slate == slate and preference.read_text(encoding="utf-8") == str(slate)
                library.files["ACID.SLT"].invoke()
                assert len(library.images) == 128 and library._selected() == 1
                library.tree.selection_set("4")
                library.files["LINEAR.SLT"].invoke()
                assert library._selected() == 4 and library.inspector.steps[0].mark == "118"
                library.filter.invoke()
                assert len(library.tree.get_children()) == 128
                library.files["EUCLID.SLT"].invoke()
                library.tree.selection_set("65")
                window.update()
                assert not library.inspector.steps
                library.files["LINEAR.SLT"].invoke()
                library.filter.invoke()
                library.files["EUCLID.SLT"].invoke()
                library.bank.set("B001")
                library.select_bank()
                library.tree.selection_set("10")
                window.update()
                assert len(library.inspector.steps) == 64 and library.tree.set("10", "name") == "Wide Nineteen"
                library._edit(lambda: library.file.rename(10, "Edited"), 10)
                window.notebook.select(window.projects)
                window.update()
                window.projects.tree.selection_set("1")
                with patch("tkinter.messagebox.askyesno", return_value=False):
                    window.projects.open_selected()
                    assert window.notebook.select() == str(window.projects)
                    assert not window.open_folder(other)
                assert window.slate == slate and library.dirty and library.file.name(10) == "Edited"
                with patch("tkinter.messagebox.askyesno", return_value=True):
                    window.projects.open_selected()
                assert library.project.get() == "P001" and window.notebook.select() == str(library)
                with patch("tkinter.simpledialog.askinteger", return_value=0):
                    library.new_bank()
                library.new_files.invoke("Program")
                assert library.dirty and len(library.tree.get_children()) == 128
                with patch("tkinter.messagebox.askyesno", return_value=True):
                    library.buttons["Revert"].invoke()
                assert not library.dirty and library.file.kind == PROJECT
                assert not project_files.file_path(slate, PROGRAM, 1).exists()
                with patch.object(window, "run", side_effect=lambda work, done, **_: done(work())), \
                        patch.object(wavetable_bank, "library", return_value={}) as scan:
                    window.notebook.select(window.waves)
                    window.update()
                    scan.assert_called_once_with(slate)
                    scan.side_effect = OSError("Media unavailable")
                    with patch.object(window, "call_soon", side_effect=lambda fn, *args: fn(*args)):
                        _expect_error(OSError, window.waves.refresh, "Media unavailable")
                    assert "retry" in window.waves.status.get() and not window.waves.tree.get_children()
                    scan.side_effect = None
                    window.waves.refresh()
                    assert "0 of 256" in window.waves.status.get()
                    _bank_editor(window.waves, root, slate)
                window.notebook.select(library)
                window.update()
                window.toggle_log()
                assert window.log_view.winfo_manager()
                window.toggle_log()
                assert not window.log_view.winfo_manager()
                assert window.open_folder(other)
                assert not library.tree.get_children() and not window.projects.tree.get_children()
                assert window.waves.banks is None and not library.inspector.steps
                window.restore_folder()
                assert window.slate == slate and library.project.get() == "P000"
                preference.write_text(str(root / "absent"), encoding="utf-8")
                window.restore_folder()
                assert window.slate == slate and "unavailable" in window.message.get()
            finally:
                window.destroy()


def _bank_editor(tab, root, slate):
    from slate_tools.manager import bank_editor, wave_preview
    paths = []
    for number in range(32, 0, -1):
        path = root / f"Wave{number}.wav"
        length = 97 + number
        samples = [number / 33 * math.sin(2 * math.pi * i / length) for i in range(length)]
        path.write_bytes(_wav(1, 16, samples))
        paths.append(path)
    sources = bank_editor.read_sources(paths)
    assert [s[0] for s in sources] == [f"Wave{i}.wav" for i in range(1, 33)]
    with patch.object(bank_editor.filedialog, "askopenfilenames", return_value=paths), \
            patch.object(bank_editor, "BankReview") as review:
        editor = bank_editor.BankEditor(tab)
        editor.update()
        bank, = editor.prepared
        assert bank.frames == 32 and bank.cycle_samples == 256
        with wave.open(BytesIO(wave_preview.render(bank.row_frames(), 0))) as preview:
            assert preview.getframerate() == 48000 and preview.getnframes() == 48000
            period = preview.readframes(240)
            assert preview.readframes(48000) == period * 199
            samples = struct.unpack("<240h", period)
            assert max(abs(v - 0.5 * max(bank.row_frames()[0]) * math.sin(math.tau * j / 240))
                       for j, v in enumerate(samples)) < 2
        assert max(bank.row_frames()[0]) < max(bank.row_frames()[-1]) / 30
        editor.move(1)
        assert editor.waves[0].label == "Wave2.wav"
        editor.move(-1)
        editor.accept("add", None, sources[:2])
        assert [b.frames for b in editor.prepared] == [32, 2]
        editor.tree.selection_set("32", "33")
        editor.remove()
        assert editor.prepared == [bank]
        review.return_value.result = False
        editor.save()
        assert editor.winfo_exists() and not wavetable_bank.bank_path(slate, 0).exists()
        review.return_value.result = True
        editor.save()
        stored = wavetable_bank.verify(wavetable_bank.bank_path(slate, 0))
        assert stored.pcm == bank.pcm and stored.name == "Wave1"
        tab.banks = {0: stored}
        editor = bank_editor.BankEditor(tab, 0)
        assert editor.prepared[0].pcm == stored.pcm and editor.discard_ok()
        editor.name.set("Pending")
        with patch("tkinter.messagebox.askyesno", return_value=False):
            editor.cancel()
        assert editor.winfo_exists()
        editor.name.set(stored.name)
        editor.kind.set("morph")
        editor.refresh()
        morph, = editor.prepared
        assert morph.frames == 16 and morph.cycle_samples == 128
        assert wave_preview.render(morph.row_frames()).startswith(b"RIFF")
        assert wave_preview.blend([[0, -2], [6, 2]], 0.5) == [3, 0]
        editor.save()
        assert wavetable_bank.verify(wavetable_bank.bank_path(slate, 0)) == stored
        imported = bank_editor.read_sources([wavetable_bank.bank_path(slate, 1)])
        assert imported.pcm == morph.pcm and imported.name == stored.name
        waves = bank_editor.stored_waves(imported)
        assert bank_editor.prepare("Extract", waves, "single", imported)[0].frames == 16
        assert bank_editor.prepare("Sweep", waves, "morph", imported)[0].pcm == morph.pcm
        tab.banks = {0: stored, 1: imported}
        editor = bank_editor.BankEditor(tab, 1)
        sweep = [math.sin(2 * math.pi * i / 2048) for i in range(16 * 2048)]
        audio = wav_source.decode(_wav(1, 16, sweep))
        with patch.object(bank_editor, "FrameLength") as length:
            length.return_value.result = 2048
            editor.accept("import", None, [("Sweep.wav", audio)])
        assert editor.kind.get() == "morph" and len(editor.waves) == 16
        assert "silent" not in editor.info.cget("text")
        editor.kind.set("single")
        editor.refresh()
        editor.save(True)
        replaced = wavetable_bank.verify(wavetable_bank.bank_path(slate, 1))
        assert replaced.kind == wavetable_bank.SINGLE and replaced.frames == 16

    from slate_tools.images.project_files import BankReference
    from slate_tools.manager import wavetable_tab
    tab.banks = {1: replaced}
    tab.tree.insert("", "end", iid="1")
    tab.tree.selection_set("1")
    tab.references = [BankReference(0, 3, 5, "Pad", "OSC1", False, 1, 1)]
    with patch.object(wavetable_tab, "BankReview") as details:
        tab.details()
        assert "Pad" in details.call_args.args[2][0]
    with patch("tkinter.filedialog.asksaveasfilename", return_value=wavetable_bank.bank_path(slate, 0)), \
            patch("tkinter.messagebox.showerror") as warning:
        tab.export()
        assert warning.called and wavetable_bank.verify(wavetable_bank.bank_path(slate, 0)) == stored


def _library_navigation():
    """Run the actual selection and Save callbacks without a display or removable drive."""
    from slate_tools.images import project_files
    from slate_tools.manager.library_tab import LibraryTab
    import tkinter as tk

    with TemporaryDirectory() as temporary:
        root = Path(temporary)
        paths = [project_files.file_path(root, PROGRAM, 0, bank) for bank in (0, 1)]
        for index, path in enumerate(paths):
            path.parent.mkdir(parents=True)
            file = SlotFile.empty(path.name)
            file.put(1, _payload(f"Sound {index}", index))
            file.put(2, _payload("Occupied", 2))
            file.save(path)
        before = paths[1].read_bytes()
        tab = LibraryTab.__new__(LibraryTab)
        interp = tk.Tcl()
        tab.project, tab.bank, tab.file_name, tab.status = (
            tk.StringVar(interp, value) for value in ("P000", "B000", "PROGRAM.SLT", ""))
        tab.app, tab._refresh, tab._selected = Mock(), Mock(), Mock(return_value=1)
        tab.app.slate = root
        tab.files = {preset_files.kind_file(kind): Mock() for kind in preset_files.EDITABLE_KINDS}
        tab.add_bank, tab.add_file, tab.new_files, tab.name_bank = Mock(), Mock(), Mock(), Mock()
        tab.banks, tab.projects = {}, {}
        tab.document, tab.dirty = None, False
        tab.open_selected()
        exported = root / "sound.sltr"
        with patch("tkinter.filedialog.asksaveasfilename", side_effect=[paths[1], exported]), \
                patch("tkinter.messagebox.showerror") as error:
            tab.export_slot()
            assert error.called and paths[1].read_bytes() == before
            tab.export_slot()
            assert exported.read_bytes() == tab.file.export_record(1)
        tab._edit(lambda: tab.file.rename(1, "Edited"), 1)
        with patch("tkinter.messagebox.askyesno", return_value=False) as prompt:
            for selector, value, callback in ((tab.project, "P001", tab.select_project),
                                              (tab.bank, "B001", tab.select_bank),
                                              (tab.file_name, "ACID.SLT", tab.open_selected)):
                selector.set(value)
                callback()
                assert (tab.project.get(), tab.bank.get(), tab.file_name.get()) == ("P000", "B000", "PROGRAM.SLT")
                assert tab.dirty and tab.file.name(1) == "Edited"
            assert prompt.call_count == 3
            tab.app.ready.return_value = False
            tab.save()
            assert tab.dirty and SlotFile.load(paths[0]).name(1) == "Sound 0"
            tab.app.ready.return_value = True
            tab.save()
            assert SlotFile.load(paths[0]).name(1) == "Edited" and paths[1].read_bytes() == before
            with patch("tkinter.simpledialog.askinteger", side_effect=[0, 1, 2]):
                tab.copy_to_project()
            assert prompt.call_count == 4 and paths[1].read_bytes() == before
        with patch("tkinter.messagebox.askyesno", return_value=True):
            with patch("tkinter.simpledialog.askinteger", side_effect=[0, 0, 2]):
                tab.copy_to_project()
            assert tab.dirty and tab.file.name(2) == "Edited"
            tab.save()
            assert SlotFile.load(paths[0]).name(2) == "Edited"
            with patch("tkinter.simpledialog.askinteger", side_effect=[0, 1, 2]):
                tab.copy_to_project()
            assert SlotFile.load(paths[1]).name(2) == "Edited"
        _expect_error(ValueError, lambda: project_files.copy_slot(root, PROGRAM, 0, 1, 0, 2, target_bank=1),
                      "occupied")
        tab._edit(lambda: tab.file.rename(1, "Pending"), 1)
        paths[0].write_bytes(before)
        with patch("tkinter.messagebox.showerror") as error:
            tab.save()
            assert error.called and tab.dirty and paths[0].read_bytes() == before

        # Selecting a new bank keeps the filesystem untouched until a file in that bank is saved.
        tab.dirty = False
        tab.banks["values"] = []
        tab.pending_bank = None
        tab._scan = Mock(return_value=[0, 1])
        with patch("tkinter.simpledialog.askinteger", return_value=5):
            tab.new_bank()
        assert tab.bank.get() == "B005" and "B005" in tab.banks["values"]
        assert not (root / preset_files.bank_folder(0, 5)).exists()
        tab.new_file(PROGRAM)
        tab._edit(lambda: tab.file.put(1, _payload("Created", 7)), 1)
        tab.save()
        assert SlotFile.load(project_files.file_path(root, PROGRAM, 0, 5)).name(1) == "Created"
        assert tab.pending_bank is None

        with patch("tkinter.simpledialog.askstring", return_value="FM Bass"):
            tab.rename_bank()
        assert tab.bank.get() == "B005  FM Bass" and tab._bank_number() == 5
        assert project_files.bank_name(root, 0, 5) == "FM Bass"
        with patch("tkinter.simpledialog.askstring", return_value=" bad"), \
                patch("tkinter.messagebox.showerror") as error:
            tab.rename_bank()
            assert error.called and project_files.bank_name(root, 0, 5) == "FM Bass"

        # Destructive ProjectTab operations prompt before discarding dirty edits and resynchronize deleted projects.
        tab._edit(lambda: tab.file.rename(1, "Unsaved"), 1)
        with patch("tkinter.messagebox.askyesno", return_value=False):
            assert not tab.prepare_project_edit({0}) and tab.dirty
        with patch("tkinter.messagebox.askyesno", return_value=True):
            assert tab.prepare_project_edit({0})
        shutil.rmtree(project_files.project_path(root, 0))
        project_files.new(root, 1)
        tab._scan = lambda: [project for project in range(preset_files.PROJECT_COUNT)
                             if project_files.exists(root, project)]
        tab.refresh_projects({0})
        assert not tab.dirty and tab.project.get() == "P001"


def _wave_library():
    """Numbered bank files: edits refuse occupied numbers, and a cross-key copy reports differing content."""
    frames = [[(sample * (cycle + 3) % 101) * 200 - 10000 for sample in range(CYCLE)] for cycle in range(40)]
    first, second = wavetable_author.prepare_banks("Cycles", frames, "single", split=True)
    assert (first.frames, second.frames) == (32, 8)
    assert wavetable_author.prepare_banks("Picked", frames, "single", selection=[4, 0])[0].frames == 2
    morph, = wavetable_author.prepare_banks("Sweep", frames, "morph", selection=[0, 1, 2])
    assert morph == wavetable_author.prepare_morph("Sweep", frames[:3])
    _expect_error(ValueError, lambda: wavetable_author.prepare_banks("Many", frames, "single"), "split")
    with TemporaryDirectory() as temporary:
        key, other = Path(temporary) / "key", Path(temporary) / "other"
        wavetable_bank.write_library({0: morph, 254: first, 255: second}, key)
        stale = wavetable_bank.library(key)
        wave_library.rename(key, 0, "Renamed", expected=morph)
        _expect_error(ValueError, lambda: wave_library.review(key, {0: None}, expected=stale), "changed")
        _expect_error(ValueError, lambda: wave_library.review(key, {0: first}, expected={}), "occupied")
        _expect_error(ValueError, lambda: wave_library.relocate(key, 0, 7, move=True, expected=morph), "changed")
        path = wavetable_bank.bank_path(key, 7)
        path.write_bytes(b"damaged")
        rejected = wavetable_bank.library(key)
        wavetable_bank.write_bank(first, path)
        _expect_error(ValueError, lambda: wave_library.review(key, {7: None}, expected=rejected), "changed")
        assert wavetable_bank.verify(path) == first
        path.unlink()
        renamed = wavetable_bank.library(key)[0]
        assert renamed.name == "Renamed" and renamed.pcm == morph.pcm
        _expect_error(ValueError, lambda: wave_library.rename(key, 0, "Stale", expected=morph), "changed")
        _expect_error(ValueError, lambda: wave_library.rename(key, 0, ""), "name")
        with patch.object(wave_library.project_files, "bank_references", side_effect=AssertionError("scanned")):
            _expect_error(ValueError, lambda: wave_library.relocate(key, 0, 0, move=False), "already exists")
        for move in (False, True):
            _expect_error(ValueError, lambda: wave_library.relocate(key, 0, 254, move=move), "already exists")
        wave_library.relocate(key, 254, 1, move=False).apply()
        wave_library.relocate(key, 255, 2, move=True).apply()
        wave_library.review(key, {254: None}).apply()
        assert wavetable_bank.library(key) == {0: renamed, 1: first, 2: second}
        wavetable_bank.write_library({1: first, 2: morph}, other)
        copied = wave_library.copy_sources(key, [0, 1, 2])
        assert copied == {0: renamed, 1: first, 2: second}
        lines = wave_library.review(other, copied).lines
        assert lines[0] == "Add WAVES/W000.BIN" and "switching to WT" in lines[1]
        assert lines[2:] == ["Replace WAVES/W002.BIN"]
        _expect_error(ValueError, lambda: wave_library.copy_sources(key, [7]), "cannot read")


def _wav(channels, bits, frames, *, floating=False, extensible=False):
    """Encode interleaved float samples in [-1, 1] as one RIFF WAV."""
    width = bits // 8
    data = bytearray()
    for frame in frames:
        for value in (frame,) * channels:
            if floating:
                data += struct.pack("<f" if bits == 32 else "<d", value)
            elif bits == 8:
                data.append(round(value * PCM8_MAX_CODE) + wav_source.UNSIGNED_8_BIT_MIDPOINT)
            else:
                data += round(value * ((1 << (bits - 1)) - 1)).to_bytes(width, "little", signed=True)
    tag = wav_source.FORMAT_IEEE_FLOAT if floating else wav_source.FORMAT_PCM
    fmt_chunk = struct.pack("<HHIIHH", wav_source.FORMAT_EXTENSIBLE if extensible else tag, channels,
                            SAMPLE_RATE_HZ, SAMPLE_RATE_HZ * channels * width, channels * width, bits)
    if extensible:
        fmt_chunk += struct.pack("<HHII", 22, bits, 0, tag) + bytes.fromhex("00001000800000aa00389b71")
    chunks = b"fmt " + struct.pack("<I", len(fmt_chunk)) + fmt_chunk
    chunks += b"LIST" + struct.pack("<I", 3) + b"abc\0"
    chunks += b"data" + struct.pack("<I", len(data)) + bytes(data) + (b"\0" if len(data) & 1 else b"")
    return b"RIFF" + struct.pack("<I", 4 + len(chunks)) + b"WAVE" + chunks


def _wav_sources():
    shape = [math.sin(2 * math.pi * index / CYCLE) * (0.5 + 0.05 * cycle)
             for cycle in range(CYCLES) for index in range(CYCLE)]
    for channels, bits, floating, extensible in (
            (1, 16, False, False), (2, 16, False, False), (1, 24, False, False), (1, 32, False, False),
            (1, 32, True, False), (2, 64, True, True), (1, 24, False, True), (1, 8, False, False)):
        audio = wav_source.decode(_wav(channels, bits, shape, floating=floating, extensible=extensible))
        assert (audio.channels, audio.bits, audio.floating, audio.length) == (channels, bits, floating, len(shape))
        cycles = wav_source.split_samples(audio.mono, CYCLE)
        assert len(cycles) == CYCLES and all(len(cycle) == CYCLE for cycle in cycles)
        if floating:
            tolerance = 2 ** -24 if bits == 32 else 0
            assert max(abs(a - b) for a, b in zip(audio.mono, shape)) <= tolerance
        else:
            scale = 1 << (bits - 1)
            assert audio.mono == tuple(round(v * (scale - 1)) / scale for v in shape)
    whole = wav_source.split_samples(wav_source.decode(_wav(1, 16, shape)).mono, 0)
    assert len(whole) == 1 and len(whole[0]) == len(shape)
    assert wav_source.parse_selection("1-3, 8", 8) == [0, 1, 2, 7]
    for text in ("", "0", "9", "3-1", "1,1", "a"):
        _expect_error(ValueError, lambda text=text: wav_source.parse_selection(text, 8))
    assert wav_source.parse_ranges("0-2,255", 0, 255) == [0, 1, 2, 255]
    for data, text in ((b"RIFX" + bytes(8), "RIFF"), (_wav(1, 16, shape)[:36], "RIFF"),
                       (_wav(1, 16, shape).replace(struct.pack("<HH", 1, 1), struct.pack("<HH", 2, 1), 1), "encoding"),
                       (_wav(1, 16, []), "no audio")):
        _expect_error(ValueError, lambda data=data: wav_source.decode(data), text)
    _expect_error(ValueError, lambda: wav_source.split_samples(shape[:100], CYCLE),
                  "shorter")

    _expect_error(ValueError, lambda: wav_source.split_samples(shape, 257), "unused")
    almost_dc = [0.5 + 1e-10 * math.sin(math.tau * j / CYCLE) for j in range(CYCLE)]
    precise = wav_source.decode(_wav(1, 64, almost_dc, floating=True))
    assert max(wavetable_author.prepare_single("Quiet", [precise.mono]).row_frames()[0]) > 32000
    opposite = bytearray(_wav(2, 16, shape))
    for offset in range(len(opposite) - len(shape) * 4, len(opposite), 4):
        value, = struct.unpack_from("<h", opposite, offset)
        struct.pack_into("<h", opposite, offset + 2, -value)
    cancelled = wav_source.decode(opposite)
    assert not any(cancelled.mono)
    powers = []
    rejected = [math.sin(math.tau * j * 200 / 600) for j in range(600)]
    wavetable_author.prepare_banks("Warnings", [cancelled.mono, [1] * 64, rejected, shape[:CYCLE]],
                                  "single", retained_power=powers)
    assert powers[:2] == [None, None] and powers[2] < 1e-10 and powers[3] > 0.999
    pcm16 = _wav(1, 16, shape)
    _expect_error(ValueError, lambda: wav_source.decode(pcm16[:-1]), "RIFF")
    _expect_error(ValueError, lambda: wav_source.decode(_wav(1, 32, [math.inf], floating=True)), "finite")
    malformed = bytearray(_wav(1, 16, shape, extensible=True))
    malformed[59] ^= 1
    _expect_error(ValueError, lambda: wav_source.decode(malformed), "subtype")
    metadata = b"<!>0256 test"
    chunk = b"clm " + struct.pack("<I", len(metadata)) + metadata
    tagged = b"RIFF" + struct.pack("<I", len(pcm16) + len(chunk) - 8) + pcm16[8:] + chunk
    assert wav_source.decode(tagged).suggested_length == CYCLE
    with TemporaryDirectory() as temporary:
        directory = Path(temporary)
        (directory / "source.wav").write_bytes(pcm16)
        source = dict(file="source.wav", sha256=sha256(pcm16).hexdigest(), provenance="manager test", frames=CYCLES,
                      cycle_samples=CYCLE)
        rows = [dict(number=7, name="SOURCE", kind="single", source="s", cycles="1, 4, 2"),
                dict(number=0, name="SWEEP", kind="morph", source="s")]
        manifest = directory / "manifest.json"

        def load(banks, sources=None):
            manifest.write_text(json.dumps({"sources": sources or {"s": source}, "banks": banks}), encoding="utf-8")
            return wavetable_author.load_manifest(manifest)

        cycles = wav_source.split_samples(wav_source.decode(pcm16).mono, CYCLE)
        assert load(rows) == {0: wavetable_author.prepare_morph("SWEEP", cycles),
                              7: wavetable_author.prepare_single("SOURCE", cycles, [0, 3, 1])}
        for banks, sources, text in (
                ([rows[0], rows[0]], None, "duplicate bank number 7"), ([rows[0] | {"number": 256}], None, "number"),
                ([rows[1] | {"cycles": "1"}], None, "complete source sweep"), ([rows[0] | {"kind": "pack"}], None, "invalid"),
                ([rows[0] | {"cycles": "9"}], None, "outside 1-8"), (rows, {"s": source, "t": source}, "unused sources"),
                (rows, {"s": source | {"sha256": "0" * 64}}, "SHA-256")):
            _expect_error(ValueError, lambda: load(banks, sources), text)


def _bank_fixtures():
    """Prepare every user WAV through the Manager path as the kind its shape fits."""
    paths = sorted(BANK_FIXTURES.glob("*.wav"))
    banks = []
    for path in paths:
        cycle_samples, kind = BANK_FIXTURE_KINDS[path.stem.rstrip("0123456789")]
        audio = wav_source.decode(path.read_bytes())
        assert (audio.channels, audio.bits, audio.sample_rate_hz) == (1, 16, BANK_SOURCE_RATE_HZ), path
        cycles = wav_source.split_samples(audio.mono, cycle_samples)
        bank, = wavetable_author.prepare_banks(path.stem, cycles, kind)
        assert wave_library.KIND_NAMES[bank.kind].lower() == kind and bank.frames == len(cycles) and any(bank.pcm), path
        assert wavetable_bank.decode(wavetable_bank.encode(bank)) == bank and bank.name == path.stem, path
        assert wavetable_author.audition_wav(bank).startswith(b"RIFF")
        banks.append(bank)
    assert len(banks) == 14 and len({bank.pcm for bank in banks}) == len(banks)
    _expect_error(ValueError, lambda: wavetable_author.prepare_single("short", [[0] * CYCLE] * 33), "split")


class FakeDevice:
    def __init__(self):
        self.closed = False
        self.alternate_number = 0

    def alternate(self, number):
        self.alternate_number = number

    def close(self):
        self.closed = True


class FakeDfu:
    """RomDfu-level Flash model of the STM32F405 ROM loader."""

    def __init__(self, layout, *, rdp=developer_flash.RDP_UNPROTECTED, corrupt_write=False, bootloader=True):
        flash = layout["flash"]
        self.base = flash["base_address"]
        self.flash = bytearray(b"\xff" * (flash["end_address_exclusive"] - self.base))
        self.sectors = flash["sectors"]
        boot = developer_flash.region(layout, "bootloader")
        if bootloader:
            struct.pack_into("<II", self.flash, boot["start_address"] - self.base,
                             STACK_TOP, boot["start_address"] + BOOTLOADER_RESET_OFFSET + 1)
        self.options = bytearray(OPTION_BYTES)
        self.options[developer_flash.RDP_OFFSET_BYTES] = rdp
        self.corrupt_write = corrupt_write
        self.erased, self.left = [], None
        self.device = FakeDevice()
        self.progress = None

    def __call__(self, device, trace):
        self.device, self.trace = device, trace
        return self

    def describe(self):
        return dict(serial="FAKE01", transfer_bytes=2048, usb_bcd_device=0x2200,
                    alternates=[dict(number=0, name=FLASH_DESCRIPTOR), dict(number=1, name=OPTION_DESCRIPTOR)])

    def idle(self):
        pass

    def read(self, address, size):
        if self.device.alternate_number == developer_flash.OPTION_ALTERNATE:
            return bytes(self.options[:size])
        offset = address - self.base
        if self.progress:
            self.progress(size, size)
        return bytes(self.flash[offset:offset + size])

    def erase_sector(self, address):
        sector = next(row for row in self.sectors if row["start_address"] == address)
        self.flash[address - self.base:sector["end_address_exclusive"] - self.base] = b"\xff" * sector["size_bytes"]
        self.erased.append(address)

    def write(self, address, data):
        offset = address - self.base
        self.flash[offset:offset + len(data)] = data
        if self.corrupt_write:
            self.flash[offset + len(data) - 1] ^= 1
        if self.progress:
            self.progress(len(data), len(data))

    def leave(self, address):
        self.left = address
        return 7


def _application(layout):
    region = developer_flash.region(layout, "application")
    raw = bytearray(b"\xff" * (EXECUTABLE_OFFSET + EXECUTABLE_BYTES))
    struct.pack_into("<II", raw, 0, STACK_TOP, region["start_address"] + EXECUTABLE_OFFSET + 1)
    raw[EXECUTABLE_OFFSET:] = bytes(range(EXECUTABLE_BYTES))
    return application_image.package(bytes(raw), layout, sha256(b"source").digest(), sha256(b"build").digest(),
                                     EXECUTABLE_OFFSET, EXECUTABLE_BYTES)


def _update(image, sessions, dfu, **overrides):
    options = dict(midi_port=None, log=lambda message: None, progress=None,
                   open_device=FakeDevice, driver_identity=lambda serial: dict(service="WinUSB"),
                   wait_for_device=lambda: dict(serial="FAKE01"), request_reset=None, dfu_factory=dfu)
    options.update(overrides)
    return firmware_update.update(image, sessions, **options)


def _firmware_update():
    layout = firmware_update.layout()
    image = _application(layout)
    application = developer_flash.region(layout, "application")
    assert firmware_update.admit(image)["sha256"] == sha256(image).hexdigest()
    damaged = bytearray(image)
    damaged[-1] ^= 1
    _expect_error(ValueError, lambda: firmware_update.admit(bytes(damaged)))

    with TemporaryDirectory() as temporary:
        sessions = Path(temporary)
        binary = sessions / "firmware.bin"
        binary.write_bytes(image)
        assert firmware_update.read_image(binary)[0] == image
        binary.write_bytes(bytes(application["size_bytes"] + 1))
        _expect_error(ValueError, lambda: firmware_update.read_image(binary), "outside")
        binary.unlink()
        dfu = FakeDfu(layout)
        before = bytes(dfu.flash)
        resets, progress = [], []
        directory = _update(image, sessions, dfu, midi_port="Slate", request_reset=resets.append,
                            progress=lambda done, total: progress.append((done, total)))
        offset = application["start_address"] - dfu.base
        assert resets == ["Slate"] and progress
        assert dfu.flash[offset:offset + len(image)] == image
        for owner in ("bootloader",):
            region = developer_flash.region(layout, owner)
            start = region["start_address"] - dfu.base
            assert dfu.flash[start:start + region["size_bytes"]] == before[start:start + region["size_bytes"]]
        assert dfu.erased and all(application["start_address"] <= address < application["end_address_exclusive"]
                                  for address in dfu.erased)
        assert dfu.left == developer_flash.region(layout, "bootloader")["start_address"]
        record = json.loads((directory / "session.json").read_text(encoding="utf-8"))
        assert record["success"] and (directory / "flash-before.bin").read_bytes() == before

        refusals = (
            ("readout protection", dict(dfu=FakeDfu(layout, rdp=0x00)), RuntimeError),
            ("installed bootloader", dict(dfu=FakeDfu(layout, bootloader=False)), RuntimeError),
            ("readback differs", dict(dfu=FakeDfu(layout, corrupt_write=True)), RuntimeError),
            ("WinUSB", dict(dfu=FakeDfu(layout), driver_identity=lambda serial: (_ for _ in ()).throw(
                RuntimeError("selected ROM device is not bound to WinUSB"))), RuntimeError),
            (usb_transport.driver_hint(), dict(dfu=FakeDfu(layout), wait_for_device=lambda: (_ for _ in ()).throw(TimeoutError())),
             RuntimeError),
        )
        for text, overrides, kind in refusals:
            dfu = overrides.pop("dfu")
            pristine = bytes(dfu.flash)
            _expect_error(kind, lambda: _update(image, sessions, dfu, **overrides), text)
            assert dfu.left is None, text
            if text != "readback differs":
                assert dfu.flash == pristine and not dfu.erased, text
        protected = FakeDfu(layout)
        protected.options[developer_flash.WRITE_PROTECTION_OFFSET_BYTES] = 0
        protected.options[developer_flash.WRITE_PROTECTION_OFFSET_BYTES + 1] = 0
        _expect_error(RuntimeError, lambda: _update(image, sessions, protected), "write-protected")
        assert not protected.erased
        opened = []
        _expect_error(ValueError, lambda: _update(bytes(damaged), sessions, FakeDfu(layout),
                                                  open_device=lambda: opened.append(1)))
        assert not opened


def _bootloader_image(layout, size):
    region = developer_flash.region(layout, "bootloader")
    image = bytearray(index % 251 for index in range(size))
    struct.pack_into("<II", image, 0, STACK_TOP, region["start_address"] + BOOTLOADER_RESET_OFFSET + 1)
    return bytes(image)


def _bootloader_update():
    layout = firmware_update.layout()
    boot = developer_flash.region(layout, "bootloader")
    application = developer_flash.region(layout, "application")
    image = _bootloader_image(layout, 2 * layout["flash"]["sectors"][0]["size_bytes"] - 4)
    assert firmware_update.admit(image, layout, "bootloader")["sha256"] == sha256(image).hexdigest()
    for damaged in (bytes(4), image[:4], _bootloader_image(layout, boot["size_bytes"] + 4)):
        _expect_error(ValueError, lambda: firmware_update.admit(damaged, layout, "bootloader"))

    def update(dfu, **overrides):
        options = dict(log=lambda message: None, progress=None, open_device=FakeDevice,
                       driver_identity=lambda serial: dict(service="WinUSB"),
                       wait_for_device=lambda: dict(serial="FAKE01"), dfu_factory=dfu)
        options.update(overrides)
        return firmware_update.update_bootloader(image, sessions, **options)

    def installed(dfu):
        app = _application(layout)
        dfu.flash[application["start_address"] - dfu.base:][:len(app)] = app
        return dfu

    with TemporaryDirectory() as temporary:
        sessions = Path(temporary)
        binary = sessions / "bootloader.bin"
        binary.write_bytes(image)
        assert firmware_update.read_image(binary, "bootloader")[0] == image
        binary.write_bytes(bytes(boot["size_bytes"] + 1))
        _expect_error(ValueError, lambda: firmware_update.read_image(binary, "bootloader"), "outside")
        binary.unlink()
        for damaged in (False, True):
            dfu = installed(FakeDfu(layout, bootloader=damaged))
            before = bytes(dfu.flash)
            progress = []
            directory = update(dfu, progress=lambda done, total: progress.append((done, total)))
            offset = boot["start_address"] - dfu.base
            assert progress and dfu.flash[offset:offset + len(image)] == image and dfu.left is None
            assert dfu.flash[application["start_address"] - dfu.base:] == before[application["start_address"] - dfu.base:]
            assert dfu.erased == [row["start_address"] for row in layout["flash"]["sectors"][:2]]
            record = json.loads((directory / "session.json").read_text(encoding="utf-8"))
            assert record["success"] and record["task"] == firmware_update.BOOTLOADER_TASK
            assert (directory / "flash-before.bin").read_bytes() == before
        refusals = (
            ("readout protection", dict(dfu=FakeDfu(layout, rdp=0x00)), RuntimeError),
            ("readback differs", dict(dfu=FakeDfu(layout, corrupt_write=True)), RuntimeError),
            (usb_transport.driver_hint(), dict(dfu=FakeDfu(layout), wait_for_device=lambda: (_ for _ in ()).throw(TimeoutError())),
             RuntimeError),
        )
        for text, overrides, kind in refusals:
            dfu = overrides.pop("dfu")
            pristine = bytes(dfu.flash)
            _expect_error(kind, lambda: update(dfu, **overrides), text)
            assert dfu.left is None, text
            if text != "readback differs":
                assert dfu.flash == pristine and not dfu.erased, text
        protected = FakeDfu(layout)
        protected.options[developer_flash.WRITE_PROTECTION_OFFSET_BYTES] = 0
        protected.options[developer_flash.WRITE_PROTECTION_OFFSET_BYTES + 1] = 0
        _expect_error(RuntimeError, lambda: update(protected), "write-protected")
        assert not protected.erased


def _isolated_runtime():
    """Run the self-check from a tree holding only tooling source and the declared runtime definitions."""
    from slate_tools.common.paths import ROOT, TOOLS
    from slate_tools.manager.runtime import RUNTIME_DEFINITIONS, SELF_CHECK_PASSED
    with TemporaryDirectory() as temporary:
        root = Path(temporary)
        shutil.copytree(TOOLS / "slate_tools", root / "tools" / "slate_tools",
                        ignore=shutil.ignore_patterns("__pycache__"))
        shutil.copy2(TOOLS / "slate_manager.py", root / "tools" / "slate_manager.py")
        for path in RUNTIME_DEFINITIONS:
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / path, root / path)
        report = root / "self-check.txt"
        result = subprocess.run([sys.executable, "-I", "-S", str(root / "tools" / "slate_manager.py"),
                                 "--self-check", str(report)], capture_output=True, text=True, cwd=root)
        outcome = report.read_text(encoding="utf-8") if report.is_file() else result.stderr
        assert result.returncode == 0 and outcome.strip() == SELF_CHECK_PASSED, outcome


def run():
    _slot_files()
    _project_operations()
    _library_navigation()
    _slot_previews()
    if sys.platform == "win32":
        _manager_window()
    _wave_library()
    _wav_sources()
    _bank_fixtures()
    _firmware_update()
    _bootloader_update()
    _isolated_runtime()
    print("Slate Manager checks passed")
