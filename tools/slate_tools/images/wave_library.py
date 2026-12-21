# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Edit the shared wavetable banks of a SLATE directory and describe what an edit does to stored sounds."""

from dataclasses import dataclass, replace

from slate_tools.common import preset_files
from slate_tools.common.files import write_bytes
from slate_tools.generation.wavetable_format import FORMAT
from slate_tools.images import project_files
from slate_tools.images.wavetable_bank import (
    DamagedBank, MAX_BANK_FILE_BYTES, MORPH, bank_file, bank_path, decode, encode, read_wire, verify,
)

KIND_NAMES = {MORPH: "MORPH", FORMAT["single"]["kind"]: "SINGLE"}
NUMBERS = range(FORMAT["initial_bank_id"], FORMAT["max_banks"])


def _check(condition, message):
    if not condition:
        raise ValueError(message)


def rename(slate, number, name, *, expected=None):
    """Change the display name only; the PCM and its digests stay."""
    path = bank_path(slate, number)
    before = _read(path)
    _check(before is not None, f"{bank_file(number)} does not exist")
    if expected is not None:
        _check(before == encode(expected), f"{path} changed. Refresh and retry.")
    encoded = encode(replace(decode(before), name=name))
    if encoded != before:
        BankEdit({path: before}, {path: encoded}, []).apply()


def copy_sources(source, numbers):
    """Resolve all source files before admitting any destination writes."""
    return {number: verify(bank_path(source, number)) for number in numbers}


def _read(path):
    try:
        data = read_wire(path)
    except FileNotFoundError:
        return None
    _check(len(data) <= MAX_BANK_FILE_BYTES, f"{path} exceeds the bank limit")
    return data


@dataclass
class BankEdit:
    """Only write reviewed files, and restore completed writes if a later one fails."""

    before: dict
    after: dict
    lines: list

    def apply(self, destination=None):
        if destination is not None:
            destination.check_current()
        for path, data in self.before.items():
            _check(_read(path) == data, f"{path} changed. Refresh and retry.")
        written = []
        try:
            for path, data in self.after.items():
                if data is None:
                    path.unlink()
                else:
                    path.parent.mkdir(parents=True, exist_ok=True)
                    write_bytes(path, data)
                written.append(path)
            if destination is not None:
                destination.save()
        except (OSError, ValueError) as error:
            failed = []
            for path in reversed(written):
                try:
                    _check(_read(path) == self.after[path], "File changed during rollback")
                    if self.before[path] is None:
                        path.unlink()
                    else:
                        write_bytes(path, self.before[path])
                except (OSError, ValueError):
                    failed.append(path.name)
            if failed:
                raise OSError(f"{error}. Could not restore {', '.join(failed)}") from error
            raise


def relocate(slate, source, target, *, move, expected=None):
    """Both the old and new numbers may have dependents, even when the new number is vacant."""
    source_path, target_path = bank_path(slate, source), bank_path(slate, target)
    _check(source != target and _read(target_path) is None, f"{bank_file(target)} already exists")
    bank = expected if expected is not None else verify(source_path)
    changes = {target: bank}
    if move:
        changes[source] = None
    edit = review(slate, changes)
    if not move:
        edit.before[source_path] = _read(source_path)
    _check(edit.before[target_path] is None, f"{target_path} already exists")
    _check(edit.before[source_path] == encode(bank),
           "Source changed. Refresh and retry.")
    return edit


def review(slate, changes, *, expected=None):
    """Inspect stored references for every number that would change, including absent files."""
    before, after = {}, {}
    references, incomplete = project_files.bank_references(slate) if changes else ([], [])
    by_number = {}
    for reference in references:
        if reference.bank in changes:
            by_number.setdefault(reference.bank, []).append(reference)
    lines = []
    for number, bank in changes.items():
        path = bank_path(slate, number)
        original = before[path] = _read(path)
        if expected is not None:
            selected = expected.get(number)
            if selected is None:
                _check(original is None, f"{path.name} is occupied. Choose free consecutive numbers.")
            else:
                wire = selected.data if isinstance(selected, DamagedBank) else encode(selected)
                _check(original == wire, f"{path.name} changed. Refresh and retry.")
        replacement = encode(bank) if bank is not None else None
        if replacement is not None and decode(replacement) != bank:
            raise ValueError(f"{path.name} failed bank validation")
        if replacement == original:
            continue
        after[path] = replacement
        try:
            previous = decode(original) if original is not None else None
        except ValueError:
            previous = None
        action = "Remove" if bank is None else "Replace" if original is not None else "Add"
        lines.append(f"{action} {bank_file(number)}")
        if number == NUMBERS.start:
            lines.append("Both oscillators use this number when switching to WT." +
                         (" Switching to WT will fail without it." if bank is None else ""))
        lines.extend(_effect_line(ref, previous, bank) for ref in by_number.get(number, ()))
    if incomplete and after:
        lines.extend(["", "Incomplete scan. Additional sounds may be affected.", *incomplete])
    return BankEdit(before, after, lines)


def program_transfer(slate, source, slot, target, project, bank, destination):
    """Resolve the selected Program and its active dependencies before changing the other key."""
    _check(project_files.exists(target, project), f"Project {project} does not exist")
    source.check_current()
    payload = source.file.payload(slot)
    _check(source.file.kind == preset_files.PROGRAM and payload is not None, "Select an occupied Program")
    numbers = project_files.program_dependencies(payload)
    banks = copy_sources(slate, numbers)
    for number, fm in numbers.items():
        _check(not fm or banks[number].kind != MORPH, f"FM requires SINGLE at {bank_file(number)}")
    file = project_files.SlotDocument.open(
        project_files.file_path(target, preset_files.PROGRAM, project, bank), create=True)
    edit = review(target, banks)
    action = "Overwrite" if file.file.record(destination) is not None else "Fill"
    name = preset_files.file_name(preset_files.PROGRAM, project, bank)
    edit.lines.insert(0, f"{action} {name} slot {destination} with {source.file.name(slot)}")
    file.file.put(destination, payload)
    return edit, file


def _effect(reference, previous, bank):
    if bank is None:
        return "operator becomes silent" if reference.fm else "no longer loads"
    if reference.fm and bank.kind == MORPH:
        return "no longer loads: FM operators play SINGLE banks"
    if bank.kind != MORPH and reference.frame > bank.frames:
        return f"plays frame {bank.frames} instead of {reference.frame}"
    if previous is not None and previous.kind != bank.kind:
        return f"changes from {KIND_NAMES[previous.kind]} to {KIND_NAMES[bank.kind]}"
    return "plays the new content"


def reference_label(reference):
    place = preset_files.project_folder(reference.project).rpartition("/")[2]
    if reference.slot is None:
        place += " snapshot"
    else:
        bank_folder = preset_files.bank_folder(reference.project, reference.program_bank).rpartition("/")[2]
        place += f" {bank_folder} slot {reference.slot:03} {reference.label}"
    return f"{place} {reference.part}"


def _effect_line(reference, previous, bank):
    return f"{reference_label(reference)}: {_effect(reference, previous, bank)}"
