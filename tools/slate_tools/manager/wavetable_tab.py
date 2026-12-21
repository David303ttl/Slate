# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Wavetables tab: author and manage the shared banks SLATE/WAVES/W000.BIN to W255.BIN of a key."""

from pathlib import Path
import tkinter as tk
from tkinter import messagebox, simpledialog, ttk

from slate_tools.images import project_files, wav_source, wave_library, wavetable_bank
from slate_tools.images.wavetable_bank import bank_label
from slate_tools.manager.bank_editor import BankEditor
from slate_tools.manager.wave_preview import Preview
from slate_tools.manager.widgets import BankReview, TITLE, ask_slate_folder, export_file, scrolled_tree

TREE_ROWS = 9
NUMBERS = wave_library.NUMBERS
NUMBER_RANGE = f"{NUMBERS[0]}-{NUMBERS[-1]}"


class WavetableTab(ttk.Frame):
    def __init__(self, parent, app):
        super().__init__(parent, padding=10)
        self.app = app
        self.banks = None
        self.status = tk.StringVar(value="Open the SLATE folder of the Slate USB key.")

        bar = ttk.Frame(self)
        bar.pack(fill="x")
        ttk.Button(bar, text="New bank…", command=self.new).pack(side="left")
        ttk.Button(bar, text="Edit…", command=self.edit).pack(side="left", padx=4)
        more = ttk.Menubutton(bar, text="More")
        menu = tk.Menu(more, tearoff=False)
        more.configure(menu=menu)
        more.pack(side="left")
        for label, command in (("Duplicate to…", lambda: self.relocate(False)),
                               ("Renumber…", lambda: self.relocate(True)), ("Copy from key…", self.copy_from_key),
                               ("Export BIN…", self.export), ("Delete", self.delete)):
            menu.add_command(label=label, command=command)
        ttk.Button(bar, text="Refresh", command=self.refresh).pack(side="right")
        ttk.Label(bar, textvariable=self.status).pack(side="right", padx=8)
        table = ttk.Frame(self)
        table.pack(fill="both", expand=True, pady=6)
        self.tree = scrolled_tree(table, (("number", "Bank", 70), ("name", "Name", 320),
                                          ("kind", "Type", 90), ("frames", "Waves", 70)), height=TREE_ROWS)
        self.tree.bind("<<TreeviewSelect>>", self.show_preview)
        self.tree.bind("<Double-1>", self.edit)
        self.tree.bind("<Return>", self.edit)
        self.preview = Preview(self)
        self.preview.pack(fill="both", expand=True)
        self.references = []
        self.incomplete = []
        self.usage = ttk.Button(self, text="Used by…", command=self.details)
        self.usage.pack(anchor="w")

    def show_preview(self, event=None):
        selection = self.tree.selection()
        number = int(selection[0]) if selection else None
        bank = (self.banks or {}).get(number)
        self.preview.show(bank if isinstance(bank, wavetable_bank.Bank) else None)
        refs = [r for r in self.references if r.bank == number]
        programs = {(r.project, r.program_bank, r.slot) for r in refs if r.slot is not None}
        snapshots = {r.project for r in refs if r.slot is None}
        text = f"{len(programs)} Programs · {len(snapshots)} snapshots"
        if self.incomplete:
            text += " · Incomplete scan"
        self.usage.configure(text=text + " · Details…" if selection else "Select a bank to see usage",
                             state="normal" if selection else "disabled")

    def details(self):
        number = self._selected(valid=False)
        if number is not None:
            lines = [wave_library.reference_label(r) for r in self.references if r.bank == number]
            if number == NUMBERS.start:
                lines.insert(0, "Default for both WT oscillators.")
            if self.incomplete:
                lines.extend(["Incomplete scan", *self.incomplete])
            BankReview(self, f"{bank_label(number)} · Stored references", lines or ["No saved references."], readonly=True)

    def new(self):
        if not self.app.slate:
            messagebox.showinfo(TITLE, "Open a SLATE folder first.")
        elif self.app.ready():
            self.preview.stop()
            BankEditor(self)

    def edit(self, event=None):
        number = self._selected(valid=False)
        if number is not None and self.app.ready():
            self.preview.stop()
            BankEditor(self, number)

    def export(self):
        number = self._selected()
        if number is not None:
            filename = Path(wavetable_bank.bank_file(number))
            export_file(self.app, "Slate bank", filename.name, filename.suffix,
                        wavetable_bank.encode(self.banks[number]))

    # Key contents

    def reset(self):
        self.banks = None
        self.references.clear()
        self.incomplete.clear()
        self.tree.delete(*self.tree.get_children())
        self.show_preview()
        self.status.set("Open Wavetables to list shared banks.")

    def show_if_needed(self):
        if self.banks is None and not self.app.busy:
            self.refresh()

    def refresh(self, select=None):
        if not self.app.slate or not self.app.ready():
            return
        slate = self.app.slate
        self.banks = {}
        self.tree.delete(*self.tree.get_children())
        self.show_preview()
        self.status.set("Reading shared banks…")

        def read_banks():
            try:
                return wavetable_bank.library(slate), project_files.bank_references(slate)
            except (OSError, ValueError):
                self.app.call_soon(self.status.set, "Could not read shared banks. Use Refresh to retry.")
                raise

        def show(result):
            banks, (self.references, self.incomplete) = result
            self.banks = banks
            for number, bank in banks.items():
                values = ((bank_label(number), f"Damaged: {bank}", "", "") if isinstance(bank, ValueError) else
                          (bank_label(number), bank.name, wave_library.KIND_NAMES[bank.kind], bank.frames))
                self.tree.insert("", "end", iid=str(number), values=values)
            damaged = sum(isinstance(bank, ValueError) for bank in banks.values())
            self.status.set(f"{len(banks)} of {len(NUMBERS)} bank numbers used"
                            + (f", {damaged} damaged" if damaged else ""))
            if select in banks:
                self.tree.selection_set(str(select))
                self.tree.see(str(select))
            self.show_preview()
        self.app.run(read_banks, show, title="Wavetable banks not listed")

    def _selected(self, *, valid=True):
        """The selected number; a damaged bank only counts when valid is False."""
        selection = self.tree.selection()
        if not selection:
            messagebox.showinfo(TITLE, "Open a SLATE folder and select a bank.")
            return None
        number = int(selection[0])
        if valid and isinstance(self.banks[number], ValueError):
            messagebox.showerror(TITLE, f"{bank_label(number)} is damaged:\n{self.banks[number]}")
            return None
        return number

    def _ask_free(self, prompt):
        number = simpledialog.askinteger(TITLE, f"{prompt} ({NUMBER_RANGE}):", minvalue=NUMBERS[0],
                                         maxvalue=NUMBERS[-1], parent=self)
        if number is not None and number in self.banks:
            messagebox.showerror(TITLE, f"{bank_label(number)} is already used.")
            return None
        return number

    # Edits

    def _confirm_changes(self, prepare, action, message, select=None):
        slate = self.app.slate

        def done(_):
            self.app.log(message)
            self.refresh(select)

        def ask(edit):
            if not edit.after:
                messagebox.showinfo(TITLE, "The selected files already match.")
            elif BankReview(self, f"{action} on {slate}?", edit.lines).result:
                self.app.run(edit.apply, done, title="Bank edit failed")
        self.app.run(lambda: prepare(slate), ask, title="Stored sounds not scanned")

    def relocate(self, move):
        number = self._selected()
        if number is None:
            return
        verb = "Renumber" if move else "Duplicate"
        target = self._ask_free(f"{verb} {bank_label(number)} to")
        if target is not None:
            action = f"{verb} {bank_label(number)} to {bank_label(target)}"
            expected = self.banks[number]
            self._confirm_changes(lambda slate: wave_library.relocate(slate, number, target, move=move,
                                                                     expected=expected), action, action, target)

    def delete(self):
        number = self._selected(valid=False)
        if number is not None:
            self._confirm_changes(lambda slate: wave_library.review(slate, {number: None}, expected=self.banks),
                                  f"Delete {bank_label(number)}", f"Deleted {bank_label(number)}")

    def copy_from_key(self):
        if not self.app.slate:
            messagebox.showinfo(TITLE, "Open the destination SLATE folder first.")
            return
        source = ask_slate_folder("SLATE folder to copy banks from")
        text = source and simpledialog.askstring(TITLE, "Bank numbers (e.g. 0-3, 12):", parent=self)
        if not text:
            return
        try:
            numbers = wav_source.parse_ranges(text, NUMBERS[0], NUMBERS[-1])
        except ValueError as error:
            messagebox.showerror(TITLE, str(error))
            return

        message = f"Copied {', '.join(map(bank_label, numbers))} from {source}"
        def prepare(slate):
            banks = wave_library.copy_sources(source, numbers)
            return wave_library.review(slate, banks, expected=self.banks)

        self._confirm_changes(prepare, f"Copy from {source}", message, numbers[0])
