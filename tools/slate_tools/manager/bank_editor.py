# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Source selection, bank preparation and reviewed shared bank edits."""

from dataclasses import dataclass, replace
from pathlib import Path
import re
import tkinter as tk
from tkinter import filedialog, messagebox, simpledialog, ttk

from slate_tools.generation.wavetable_format import MAX_FRAMES
from slate_tools.images import wav_source, wave_library, wavetable_author, wavetable_bank
from slate_tools.images.wavetable_bank import bank_label
from slate_tools.images.wavetable_mips import (
    MIN_PERIOD_SAMPLES, MORPH_FRAMES, MORPH_SAMPLES, PCM_MAX, SINGLE_SAMPLES, single_pcm,
)
from slate_tools.manager.wave_preview import Preview
from slate_tools.common.preset_files import WAVE_SUFFIX
from slate_tools.manager.widgets import BankReview, TITLE, scrolled_tree

WHOLE = "Whole file"
SINGLE = "single"
MORPH = "morph"
LIST_HEIGHT = 5
PREVIEW_NAME = "Preview"
LOW_RETAINED_POWER = 0.5
MAX_SINGLE_WAVES = MAX_FRAMES * len(wave_library.NUMBERS)


def _describe_bank(number, bank):
    return f"{bank_label(number)} {bank.name} · {wave_library.KIND_NAMES[bank.kind]} · {bank.frames} waves"


@dataclass(frozen=True)
class Wave:
    label: str
    samples: tuple
    stored_index: int | None = None


def read_sources(paths):
    if len(paths) == 1 and paths[0].suffix.lower() == WAVE_SUFFIX:
        return wavetable_bank.verify(paths[0])

    def order(path):
        return [int(part) if part.isdecimal() else part for part in re.split(r"(\d+)", path.name.casefold())]

    sources = []
    for path in sorted(paths, key=order):
        try:
            audio = wav_source.decode(path.read_bytes())
            if audio.length < MIN_PERIOD_SAMPLES:
                raise ValueError(f"A cycle requires at least {MIN_PERIOD_SAMPLES} samples.")
            sources.append((path.name, audio))
        except ValueError as error:
            raise ValueError(f"{path.name}: {error}") from error
    return sources


def stored_waves(bank):
    return [Wave(f"{bank.name} · {i + 1}", tuple(v / PCM_MAX for v in frame), i)
            for i, frame in enumerate(bank.row_frames())]


def prepare(name, waves, kind, original, *, retained_power=None):
    """Preserve prepared PCM for untouched banks and whole SINGLE frame edits."""
    if original and original.kind == wavetable_author.KINDS[kind]:
        indices = [wave.stored_index for wave in waves]
        if indices == list(range(original.frames)):
            return [replace(original, name=name)]
        if kind == SINGLE and None not in indices:
            pcm = b"".join(single_pcm(original.pcm, original.start, original.frames, i) for i in indices)
            return [replace(original, name=name, frames=len(indices), pcm=pcm)]
    frames = [wave.samples for wave in waves]
    return wavetable_author.prepare_banks(name, frames, kind, split=kind == SINGLE, retained_power=retained_power)


class FrameLength(simpledialog.Dialog):
    def __init__(self, parent, filename, audio):
        self.audio = audio
        super().__init__(parent, filename)

    def body(self, master):
        audio = self.audio
        ttk.Label(master, text=f"{audio.length:,} samples · {audio.channels} channel(s) · {audio.sample_rate_hz} Hz").pack()
        ttk.Label(master, text="Samples per frame, or Whole file for one wave").pack(pady=5)
        choices = [str(n) for n in wav_source.SOURCE_CYCLE_SAMPLES if n < audio.length and not audio.length % n]
        self.entry = ttk.Combobox(master, values=[WHOLE, *choices])
        self.entry.pack(fill="x")
        self.info = ttk.Label(master)
        self.info.pack()
        self.entry.bind("<<ComboboxSelected>>", self.update_count)
        self.entry.bind("<KeyRelease>", self.update_count)
        if audio.suggested_length:
            self.entry.set(str(audio.suggested_length))
            ttk.Label(master, text="Frame length suggested by WAV metadata").pack()
        self.update_count()
        return self.entry

    def update_count(self, event=None):
        value = self.entry.get().strip()
        length = self.audio.length if value == WHOLE else int(value) if value.isdecimal() and len(value) <= len(str(self.audio.length)) else 0
        self.length = length if length >= MIN_PERIOD_SAMPLES and not self.audio.length % length else None
        self.info.configure(text=f"{self.audio.length // length} complete frames" if self.length else
                            "Choose a length that divides the file exactly.")

    def validate(self):
        self.update_count()
        return bool(self.length)

    def apply(self):
        self.result = self.length


class BankEditor(tk.Toplevel):
    def __init__(self, tab, number=None):
        super().__init__(tab)
        self.tab, self.app, self.number = tab, tab.app, number
        self.expected = (tab.banks or {}).get(number)
        self.original = None
        self.waves = []
        self.prepared = []
        self.title("New bank" if number is None else f"Edit {bank_label(number)}")
        self.transient(tab)
        self.protocol("WM_DELETE_WINDOW", self.cancel)
        self.bind("<Escape>", self.cancel)
        self.name = tk.StringVar()
        self.kind = tk.StringVar(value=SINGLE)
        self.active_kind = SINGLE
        free = next((i for i in wave_library.NUMBERS if i not in (tab.banks or {})), "")
        self.destination = tk.StringVar(value=str(free))
        form = ttk.Frame(self, padding=12)
        form.pack(fill="both", expand=True)
        bar = ttk.Frame(form)
        bar.pack(fill="x")
        for label, command in (("Import WAV / BIN…", self.load), ("Add WAVs…", lambda: self.load("add")),
                               ("Replace wave…", lambda: self.load("replace")), ("Remove", self.remove),
                               ("↑", lambda: self.move(-1)), ("↓", lambda: self.move(1))):
            ttk.Button(bar, text=label, command=command, width=len(label) + 3).pack(side="left", padx=1)
        table = ttk.Frame(form)
        table.pack(fill="both", expand=True, pady=6)
        self.tree = scrolled_tree(table, (("index", "Wave", 60), ("source", "Source", 330),
                                          ("length", "Samples", 90)), height=LIST_HEIGHT)
        self.tree.configure(selectmode="extended")
        row = ttk.Frame(form)
        row.pack(fill="x")
        ttk.Label(row, text="Name").pack(side="left")
        ttk.Entry(row, textvariable=self.name, width=22).pack(side="left", padx=6)
        for kind, label in ((SINGLE, "SINGLE · Individual waves"), (MORPH, "MORPH · Sweep")):
            ttk.Radiobutton(row, text=label, value=kind, variable=self.kind, command=self.refresh).pack(side="left", padx=4)
        self.info = ttk.Label(form, wraplength=540)
        self.info.pack(anchor="w", pady=6)
        self.parts = ttk.Combobox(form, state="readonly")
        self.parts.pack(fill="x")
        self.parts.bind("<<ComboboxSelected>>", self.show_part)
        self.preview = Preview(form)
        self.preview.pack(fill="both", expand=True, pady=4)
        self.tree.bind("<<TreeviewSelect>>", self.select_wave)
        actions = ttk.Frame(form)
        actions.pack(fill="x")
        ttk.Label(actions, text="New number").pack(side="left")
        ttk.Entry(actions, width=5, textvariable=self.destination).pack(side="left", padx=4)
        ttk.Button(actions, text="Save as new…", command=self.save).pack(side="left")
        if number is not None:
            ttk.Button(actions, text=f"Replace {bank_label(number)}…", command=lambda: self.save(True)).pack(side="left", padx=6)
        ttk.Button(actions, text="Cancel", command=self.cancel).pack(side="right")
        self.grab_set()
        if isinstance(self.expected, wavetable_bank.Bank):
            self.use_bank(self.expected)
        else:
            self.refresh()
            self.after_idle(self.load)

    def cancel(self, event=None):
        if not self.app.ready():
            return
        if not self.discard_ok():
            return
        self.destroy()

    def discard_ok(self):
        if not self.waves and not self.name.get():
            return True
        if (isinstance(self.expected, wavetable_bank.Bank) and self.name.get() == self.expected.name
                and self.prepared == [replace(self.expected, name=PREVIEW_NAME)]):
            return True
        return messagebox.askyesno(TITLE, "Discard unsaved bank changes?", default="no", parent=self)

    def use_bank(self, bank):
        self.original = bank
        self.waves = stored_waves(bank)
        self.name.set(bank.name)
        self.kind.set(wave_library.KIND_NAMES[bank.kind].lower())
        self.refresh()

    def show_part(self, event=None):
        part = self.parts.current()
        if 0 <= part < len(self.prepared):
            self.preview.show(self.prepared[part])

    def select_wave(self, event=None):
        index = self.selected()
        if index is None or not self.prepared:
            return
        if self.kind.get() == MORPH:
            self.preview.scale.set(round(self.preview.scale.cget("to") * index / max(1, len(self.waves) - 1)))
        else:
            part, position = divmod(index, self.prepared[0].frames)
            if self.parts.current() != part:
                self.parts.current(part)
                self.preview.show(self.prepared[part])
            self.preview.scale.set(position)

    def selected(self):
        return int(self.tree.selection()[0]) if self.tree.selection() else None

    def load(self, action="import"):
        if not self.app.ready():
            return
        index = self.selected()
        if action == "replace" and len(self.tree.selection()) != 1:
            messagebox.showinfo(TITLE, "Select one wave to replace.", parent=self)
            return
        types = [("WAV audio", "*.wav")]
        if action == "import":
            types.insert(0, ("WAV files or one Slate bank", f"*.wav *{WAVE_SUFFIX}"))
        names = filedialog.askopenfilenames(parent=self, title="Select one table or individual cycle files",
                                            filetypes=types)
        if names:
            if action == "import" and not self.discard_ok():
                return
            if (action != "import" or len(names) != 1) and any(Path(n).suffix.lower() == WAVE_SUFFIX for n in names):
                messagebox.showerror(TITLE, "Import a single BIN separately from WAV files.", parent=self)
                return
            self.app.run(lambda: read_sources([Path(n) for n in names]),
                         lambda sources: self.accept(action, index, sources), title="Cannot import source")

    def accept(self, action, index, sources):
        self.preview.stop()
        if isinstance(sources, wavetable_bank.Bank):
            self.use_bank(sources)
            return
        filename, audio = sources[0]
        if len(sources) == 1:
            length = FrameLength(self, filename, audio).result
            self.grab_set()
            if not length:
                return
            waves = [Wave(f"{filename} · {i + 1}", cycle)
                     for i, cycle in enumerate(wav_source.split_samples(audio.mono, length))]
        else:
            waves = [Wave(label, a.mono) for label, a in sources]
        if action == "import" or not self.waves:
            self.original = None
            self.waves = waves
            if self.number is None or not self.name.get():
                name = "".join(c for c in Path(filename).stem if c.isascii() and c.isprintable()).strip()
                self.name.set((name or "WAVE")[:wavetable_bank.NAME_MAX_CHARACTERS])
            self.kind.set(MORPH if len(sources) == 1 and len(waves) > 1 else SINGLE)
        elif action == "replace":
            self.waves[index:index + 1] = waves
        else:
            index = len(self.waves)
            self.waves.extend(waves)
        self.refresh(0 if action == "import" else index or 0)

    def remove(self):
        index = self.selected()
        if index is not None and self.app.ready():
            for i in sorted(map(int, self.tree.selection()), reverse=True):
                self.waves.pop(i)
            self.refresh(min(index, len(self.waves) - 1))

    def move(self, delta):
        index = self.selected()
        if len(self.tree.selection()) == 1 and 0 <= index + delta < len(self.waves) and self.app.ready():
            self.waves.insert(index + delta, self.waves.pop(index))
            self.refresh(index + delta)

    def refresh(self, select=0):
        if not self.app.ready():
            self.kind.set(self.active_kind)
            return
        self.active_kind = self.kind.get()
        self.tree.delete(*self.tree.get_children())
        self.prepared = []
        self.preview.show(None)
        self.parts.configure(values=())
        self.parts.set("")
        if self.kind.get() == SINGLE and len(self.waves) > MAX_SINGLE_WAVES:
            self.info.configure(text=f"Too many waves for {len(wave_library.NUMBERS)} SINGLE banks. "
                                     "Check the frame length or import a smaller collection.")
            return
        if not self.waves:
            self.info.configure(text="Import a wavetable or add individual cycle files.")
            return
        for i, wave in enumerate(self.waves):
            self.tree.insert("", "end", iid=str(i), values=(i + 1, wave.label, len(wave.samples)))
        self.tree.selection_set(str(select))
        self.tree.see(str(select))
        self.info.configure(text="Preparing waves…")
        kind, waves, original = self.active_kind, self.waves, self.original

        retained = []

        def show(banks):
            self.prepared = banks
            count = len(waves)
            if kind == MORPH:
                summary = f"{count} waves → {MORPH_FRAMES} × {MORPH_SAMPLES} samples · WT only."
                if count == 1:
                    summary += " One wave gives no variation."
                elif count > MORPH_FRAMES:
                    summary += " Narrow changes can disappear."
            else:
                summary = f"{count} waves × {SINGLE_SAMPLES} samples · WT and FM."
                if len(banks) > 1:
                    summary += f" Split across {len(banks)} consecutive numbers."
            if original and original.kind != banks[0].kind:
                summary += " Converted from stored audio. Import the original WAV for full detail."
            silent = [i for i, power in enumerate(retained) if power is None]
            filtered = [i for i, power in enumerate(retained) if power is not None and power < LOW_RETAINED_POWER]
            for indices, note in ((silent, "Silent or DC only"), (filtered, "Most power above bank cutoff")):
                for i in indices:
                    self.tree.set(str(i), "source", f"{note} · {waves[i].label}")
            if silent:
                summary += f" {len(silent)} silent or DC-only inputs. Check channel cancellation."
            if filtered:
                summary += f" {len(filtered)} inputs lose over half their AC power. Check frame length."
            if not any(any(bank.pcm) for bank in banks):
                summary += " Prepared audio is silent."
            self.info.configure(text=summary)
            self.parts.configure(values=[f"Bank {i + 1} of {len(banks)} · {b.frames} waves"
                                         for i, b in enumerate(banks)])
            self.parts.current(0)
            self.preview.show(banks[0])
            self.select_wave()
        self.app.run(lambda: prepare(PREVIEW_NAME, waves, kind, original, retained_power=retained),
                     show, title="Bank preparation failed")

    def save(self, overwrite=False):
        if not self.app.ready() or not self.prepared:
            return
        try:
            if not wavetable_bank.valid_name(self.name.get()):
                raise ValueError(f"Enter 1–{wavetable_bank.NAME_MAX_CHARACTERS} printable ASCII characters.")
            if not overwrite and not self.destination.get().isdecimal():
                raise ValueError("Enter a free bank number.")
            number = self.number if overwrite else int(self.destination.get())
            if number not in wave_library.NUMBERS or number + len(self.prepared) > wave_library.NUMBERS.stop:
                raise ValueError("Choose a starting number with room for all banks.")
            banks = {i: replace(bank, name=self.name.get()) for i, bank in enumerate(self.prepared, number)}
        except ValueError as error:
            messagebox.showerror(TITLE, str(error), parent=self)
            return
        slate = self.app.slate
        self.preview.stop()
        if overwrite and isinstance(self.expected, wavetable_bank.Bank) and len(banks) == 1 and (
                replace(self.expected, name=banks[number].name) == banks[number]):
            self.app.run(lambda: wave_library.rename(slate, number, banks[number].name, expected=self.expected),
                         lambda _: self.saved(number, len(banks)), title="Rename failed")
            return

        def review():
            expected = {number: self.expected} if overwrite else {}
            return wave_library.review(slate, banks, expected=expected)

        def ask(edit):
            if not edit.after:
                messagebox.showinfo(TITLE, "No changes.", parent=self)
                return
            description = ", ".join(_describe_bank(i, b) for i, b in banks.items())
            if overwrite and isinstance(self.expected, wavetable_bank.Bank):
                description = f"Replace {_describe_bank(number, self.expected)} with\n{description}"
            if BankReview(self, f"Save to {slate}?", [description, *edit.lines]).result:
                self.app.run(edit.apply, lambda _: self.saved(number, len(banks)), title="Bank save failed")
            else:
                self.grab_set()

        self.app.run(review, ask, title="Cannot save bank")

    def saved(self, number, count):
        self.destroy()
        self.app.log(f"Saved {count} bank(s) from {bank_label(number)}")
        self.tab.refresh(number)
