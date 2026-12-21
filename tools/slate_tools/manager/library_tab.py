# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Library tab: edit the Program, Project and Pattern files of one project bank in a USB key SLATE folder."""

from pathlib import Path
import tkinter as tk
from tkinter import filedialog, font, messagebox, simpledialog, ttk

from slate_tools.common import preset_files
from slate_tools.common.preset_files import (
    RECORD_SUFFIX, SlotFile, kind_label, project_bank_label as bank_label, project_label, slot_label,
)
from slate_tools.images import project_files, wave_library
from slate_tools.images.preset_preview import describe
from slate_tools.manager.inspector import Inspector, STRIP_WIDTH, rhythm_image
from slate_tools.manager.widgets import (
    BankReview, TITLE, ask_slate_folder, confirm_destructive, export_file, scrolled_tree,
)

TREE_ROWS = 10
BANK_WIDTH = 26  # A bank label and its longest name.
ROW_PADDING = 8
TREE_INDENT = 30
SLOT_WIDTH = 70
CONTENTS_WIDTH = 235
TABLE_BORDER = 2


class LibraryTab(ttk.Frame):
    def __init__(self, parent, app):
        super().__init__(parent, padding=10)
        self.app = app
        self.used_only = tk.BooleanVar(value=True)
        self.previews = {}
        self.images = {}
        self.project = tk.StringVar()
        self.bank = tk.StringVar()
        self.file_name = tk.StringVar()
        self.status = tk.StringVar(value="Open the SLATE folder of the Slate USB key.")
        self.document = None
        self.dirty = False
        self.pending_bank = None

        row = ttk.Frame(self)
        row.pack(fill="x", pady=6)
        ttk.Label(row, text="Project").pack(side="left")
        self.projects = ttk.Combobox(row, textvariable=self.project, state="readonly", width=6)
        self.projects.pack(side="left", padx=6)
        self.projects.bind("<<ComboboxSelected>>", lambda _: self.select_project())
        ttk.Label(row, text="Bank").pack(side="left")
        self.banks = ttk.Combobox(row, textvariable=self.bank, state="readonly", width=BANK_WIDTH)
        self.banks.pack(side="left", padx=6)
        self.banks.bind("<<ComboboxSelected>>", lambda _: self.select_bank())
        self.add_bank = ttk.Button(row, text="New bank…", command=self.new_bank, state="disabled")
        self.add_bank.pack(side="left", padx=(0, 6))
        self.name_bank = ttk.Button(row, text="Rename bank…", command=self.rename_bank, state="disabled")
        self.name_bank.pack(side="left", padx=(0, 6))
        self.add_file = ttk.Menubutton(row, text="New file", state="disabled")
        self.new_files = tk.Menu(self.add_file, tearoff=False)
        self.add_file.configure(menu=self.new_files)
        self.add_file.pack(side="left")
        ttk.Label(row, textvariable=self.status).pack(side="right")

        kinds = ttk.Frame(self)
        kinds.pack(fill="x", pady=(0, 7))
        self.files = {}
        for kind in preset_files.EDITABLE_KINDS:
            name = preset_files.kind_file(kind)
            label = kind_label(kind).split()[0]
            button = ttk.Radiobutton(kinds, text=label.upper() if kind in preset_files.pattern_kinds() else label,
                                     variable=self.file_name, value=name, command=self.select_file,
                                     style="Toolbutton", state="disabled")
            button.pack(side="left", padx=(0, 5))
            self.files[name] = button
        self.filter = ttk.Checkbutton(kinds, text="Used only", variable=self.used_only,
                                      command=lambda: self._refresh(self._selected()))

        actions = ttk.Frame(self)
        actions.pack(side="bottom", fill="x", pady=(8, 0))
        self.inspector = Inspector(self)
        self.inspector.pack(side="bottom", fill="x")
        body = ttk.Frame(self)
        body.pack(fill="both", expand=True)
        self.tree = scrolled_tree(body, (("slot", "Slot", SLOT_WIDTH), ("name", "Name", 200),
                                         ("summary", "Contents", CONTENTS_WIDTH)), height=TREE_ROWS)
        height = font.nametofont("TkDefaultFont").metrics("linespace") + ROW_PADDING
        ttk.Style(self).configure("Library.Treeview", rowheight=height)
        self.tree.configure(style="Library.Treeview")
        self.tree.column("#0", width=STRIP_WIDTH + TREE_INDENT, stretch=False)
        self.tree.heading("#0", text="Rhythm")
        self.tree.column("slot", stretch=False)
        self.tree.column("summary", stretch=False)
        for column in self.tree["columns"]:
            self.tree.heading(column, anchor="w")
        self.tree.bind("<<TreeviewSelect>>", lambda _: self._inspect())
        self.tree.bind("<Map>", lambda _: self._fit_columns())
        self.tree.bind("<Button-3>", self._context_menu)

        self.buttons = {}
        for label, command in (("Rename…", self.rename), ("Copy to…", self.copy_to),
                               ("Move up", lambda: self.step(-1)), ("Move down", lambda: self.step(1)),
                               ("Clear", self.clear), ("Save", self.save), ("Revert", self.open_selected)):
            button = ttk.Button(actions, text=label, command=command, width=11)
            button.pack(side="right" if label in ("Save", "Revert") else "left", padx=2)
            self.buttons[label] = button
        more = ttk.Menubutton(actions, text="More")
        self.menu = tk.Menu(more, tearoff=False)
        for label, command in (("Move to…", self.move_to), ("Swap with…", self.swap_with),
                               ("Copy to project…", self.copy_to_project),
                               ("Copy to key…", lambda: self.copy_to_project(other_key=True)),
                               ("Export slot…", self.export_slot), ("Import slot…", self.import_slot)):
            self.menu.add_command(label=label, command=command)
        more.configure(menu=self.menu)
        more.pack(side="left", padx=2)
        self._inspect()

    def _context_menu(self, event):
        item = self.tree.identify_row(event.y)
        if item:
            self.tree.selection_set(item)
            self.tree.focus(item)
            self._inspect()
            self.menu.tk_popup(event.x_root, event.y_root)

    # File handling

    @property
    def file(self):
        return self.document.file if self.document else None

    def discard_ok(self):
        if not self.dirty or messagebox.askyesno(TITLE, "Discard unsaved slot changes?", default="no"):
            return True
        self.project.set(self.bound_project)
        self.bank.set(self.bound_bank)
        self.file_name.set(self.file.file_name)
        return False

    def _bind_document(self, document, *, dirty=False):
        select = self._selected()
        self.document = document
        self.bound_project, self.bound_bank = self.project.get(), self.bank.get()
        self.dirty = dirty
        self._refresh(select)

    def project_number(self):
        text = self.project.get()
        return int(text[len(preset_files.local_limits()["project_folder_prefix"]):]) if text else None

    def _bank_number(self):
        text = self.bank.get()
        return int(text.split()[0][len(preset_files.local_limits()["bank_folder_prefix"]):]) if text else 0

    def _bank_text(self, bank):
        name = project_files.bank_name(self.app.slate, self.project_number(), bank)
        return f"{bank_label(bank)}  {name}" if name else bank_label(bank)

    def _path(self, name=None):
        """Path of a file name in the selected project and, for a banked kind, bank."""
        kind = preset_files.file_geometry(name or self.file_name.get())[0]
        return project_files.file_path(self.app.slate, kind, self.project_number(),
                                       self._bank_number() if preset_files.kind_banked(kind) else 0)

    def _scan(self):
        present = [project for project in range(preset_files.PROJECT_COUNT)
                   if project_files.exists(self.app.slate, project)]
        self.projects["values"] = [project_label(project) for project in present]
        return present

    def _scan_banks(self):
        present = set(project_files.banks(self.app.slate, self.project_number()))
        if self.pending_bank is not None:
            present.add(self.pending_bank)
        ordered = sorted(present)
        self.banks["values"] = [self._bank_text(bank) for bank in ordered]
        return ordered

    def _scan_files(self, pending=None):
        names = [name for name in self.files if self.project.get() and self._path(name).is_file()]
        self.add_bank.configure(state="normal" if self.project.get() else "disabled")
        self.name_bank.configure(state="normal" if self.bank.get() else "disabled")
        self.new_files.delete(0, "end")
        for name, button in self.files.items():
            button.configure(state="normal" if name in names or name == pending else "disabled")
        if self.bank.get():
            for kind in preset_files.SLOT_KINDS:
                name = preset_files.kind_file(kind)
                if name not in names and name != pending:
                    self.new_files.add_command(label=kind_label(kind), command=lambda k=kind: self.new_file(k))
        self.add_file.configure(state="normal" if self.new_files.index("end") is not None else "disabled")
        return names

    def open_folder(self):
        present = self._scan()
        self.pending_bank = None
        self.document, self.dirty = None, False
        self.project.set(project_label(present[0]) if present else "")
        self.bank.set("")
        self.file_name.set("")
        if present:
            self.select_project()
        else:
            self.banks["values"] = []
            self._scan_files()
            self._refresh()
            self.status.set("No projects. Create one in Projects.")

    def prepare_project_edit(self, affected_projects):
        return self.project_number() not in affected_projects or self.discard_ok()

    def refresh_projects(self, affected_projects):
        current = self.project_number()
        if current in affected_projects or (current not in self._scan() and self.discard_ok()):
            self.open_folder()

    def open_project(self, project):
        if not project_files.exists(self.app.slate, project):
            messagebox.showinfo(TITLE, "Select an existing project or create one with New.")
            return False
        if project != self.project_number():
            self._scan()
            self.project.set(project_label(project))
            return self.select_project()
        return True

    def select_project(self):
        if not self.discard_ok():
            return False
        self.pending_bank = None
        banks = self._scan_banks()
        self.bank.set(self._bank_text(banks[0]) if banks else "")
        self._open_preferred()
        return True

    def select_bank(self):
        if not self.discard_ok():
            return
        self._open_preferred()

    def new_bank(self):
        if not self.app.slate or not self.project.get() or not self.app.ready() or not self.discard_ok():
            return
        last = preset_files.BANK_COUNT - 1
        bank = simpledialog.askinteger(TITLE, f"Bank (0-{last}):", minvalue=0, maxvalue=last, parent=self)
        if bank is None:
            return
        self.pending_bank = bank
        self._scan_banks()
        self.bank.set(self._bank_text(bank))
        self._open_preferred()

    def rename_bank(self):
        if not self.app.slate or not self.bank.get() or not self.app.ready():
            return
        project, bank = self.project_number(), self._bank_number()
        width = preset_files.name_bytes(preset_files.BANK_NAME)
        name = simpledialog.askstring(TITLE, f"Name of {bank_label(bank)} (1-{width} characters):",
                                      initialvalue=project_files.bank_name(self.app.slate, project, bank) or "",
                                      parent=self)
        if name is None:
            return
        try:
            path = project_files.rename_bank(self.app.slate, project, bank, name)
        except (OSError, ValueError) as error:
            messagebox.showerror(TITLE, f"{bank_label(bank)} was not renamed:\n{error}")
            return
        self.app.log(f"Saved {path}")
        self._scan_banks()
        self.bank.set(self._bank_text(bank))
        self.bound_bank = self.bank.get()

    def _open_preferred(self):
        names = self._scan_files()
        self.dirty = False
        if self.file_name.get() not in names:
            self.file_name.set(names[0] if names else "")
        if names:
            self.open_selected()
        else:
            self._bind_document(None)
            self.status.set("This project and bank have no record files.")

    def select_file(self):
        if not self.file or self.file_name.get() != self.file.file_name:
            self.open_selected()
        self.tree.focus_set()

    def open_selected(self):
        if not self.file_name.get() or not self.discard_ok():
            return
        path = self._path()
        if self.dirty and self.document.original is None:
            self._open_preferred()
            return
        try:
            document = project_files.SlotDocument.open(path)
        except (OSError, ValueError) as error:
            self._bind_document(None)
            self.status.set("File could not be opened.")
            messagebox.showerror(TITLE, f"{path.name} was not opened and is unchanged:\n{error}")
        else:
            self._bind_document(document)

    def new_file(self, kind):
        if not self.app.ready() or not self.discard_ok():
            return
        name = preset_files.kind_file(kind)
        if self._path(name).exists():
            messagebox.showwarning(TITLE, f"{name} already exists. Reopen this bank.")
            return
        self._scan_files(pending=name)
        self.file_name.set(name)
        self._bind_document(project_files.SlotDocument(self._path(), SlotFile.empty(name), None), dirty=True)

    def save(self):
        if not self.dirty or not self.app.ready():
            return
        path = self.document.path
        try:
            self.document.save()
        except (OSError, ValueError) as error:
            messagebox.showerror(TITLE, f"{path.name} was not saved:\n{error}")
            return
        self.app.waves.reset()
        self.app.log(f"Saved {path}")
        self.dirty = False
        self.pending_bank = None
        self._scan_banks()
        self._scan_files()
        self._refresh(self._selected())

    # Slot editing

    def _selected(self):
        selection = self.tree.selection()
        return int(selection[0]) if selection and self.file is not None else None

    def _ask_slot(self, prompt):
        last = self.file.slots[-1]
        return simpledialog.askinteger(TITLE, f"{prompt} (1-{last}):", minvalue=1, maxvalue=last, parent=self)

    def _edit(self, operation, select):
        if not self.app.ready():
            return
        try:
            operation()
        except (OSError, ValueError) as error:
            messagebox.showerror(TITLE, str(error))
            return
        self.dirty = True
        self._refresh(select)

    def step(self, offset):
        slot = self._selected()
        if slot is not None and slot + offset in self.file.slots:
            self._edit(lambda: self.file.swap(slot, slot + offset), slot + offset)

    def move_to(self):
        slot = self._selected()
        target = slot and self._ask_slot(f"Move slot {slot} to slot; slots between shift by one")
        if target and target != slot:
            self._edit(lambda: self.file.move(slot, target), target)

    def swap_with(self):
        slot = self._selected()
        target = slot and self._ask_slot(f"Swap slot {slot} with slot")
        if target and target != slot:
            self._edit(lambda: self.file.swap(slot, target), target)

    def copy_to(self):
        slot = self._selected()
        if slot is not None and self.file.record(slot) is not None:
            self._copy_local(slot, self._ask_slot(f"Copy slot {slot} to slot"))

    def _confirm_overwrite(self, path, slot):
        return confirm_destructive(f"Overwrite {path.relative_to(self.app.slate)} slot {slot}?")

    def _copy_local(self, source, target):
        if target is not None and source != target and (
                self.file.record(target) is None or self._confirm_overwrite(self.document.path, target)):
            self._edit(lambda: self.file.copy(source, target), target)

    def copy_to_project(self, other_key=False):
        if not self.app.ready():
            return
        slot = self._selected()
        if slot is None or self.file.kind not in preset_files.SLOT_KINDS or self.file.record(slot) is None:
            messagebox.showinfo(TITLE, "Select a Program or Pattern slot to copy to another project.")
            return
        if self.dirty:
            messagebox.showinfo(TITLE, "Save the file first; the copy reads the saved slot.")
            return
        slate = self.app.slate
        folder = slate
        if other_key:
            if self.file.kind != preset_files.PROGRAM:
                messagebox.showinfo(TITLE, "Select a Program to copy with its shared banks.")
                return
            folder = ask_slate_folder("Destination SLATE folder for the Program and shared banks")
            if folder is None:
                return
        last = preset_files.PROJECT_COUNT - 1
        target = simpledialog.askinteger(TITLE, f"Copy slot {slot} into project (0-{last}):", minvalue=0,
                                         maxvalue=last, parent=self)
        if target is None:
            return
        last_bank = preset_files.BANK_COUNT - 1
        target_bank = simpledialog.askinteger(TITLE, f"Destination bank (0-{last_bank}):",
                                              initialvalue=self._bank_number(), minvalue=0, maxvalue=last_bank,
                                              parent=self)
        if target_bank is None:
            return
        destination = simpledialog.askinteger(TITLE, "Destination slot:", initialvalue=slot, minvalue=1,
                                              maxvalue=self.file.slots[-1], parent=self)
        if destination is None:
            return
        if folder.resolve() != slate.resolve():
            source = self.document

            def confirm(result):
                edit, file = result
                if BankReview(self, f"Copy Program and shared banks to {folder}?", edit.lines).result:
                    self.app.run(lambda: edit.apply(file),
                                 lambda _: self.app.log(f"Copied to {file.path} slot {destination}"),
                                 title="Program transfer failed")

            self.app.run(lambda: wave_library.program_transfer(slate, source, slot, folder, target, target_bank,
                                                               destination), confirm, title="Program not copied")
            return
        if target == self.project_number() and target_bank == self._bank_number():
            self._copy_local(slot, destination)
            return
        try:
            self.document.check_current()
            if not project_files.copy_slot(self.app.slate, self.file.kind, self.project_number(), slot, target,
                                           destination, source_bank=self._bank_number(), target_bank=target_bank,
                                           confirm=self._confirm_overwrite):
                return
        except (OSError, ValueError) as error:
            messagebox.showerror(TITLE, f"Nothing was copied:\n{error}")
            return
        self._scan_banks()
        self.app.waves.reset()
        self.app.log(f"Copied {kind_label(self.file.kind)} slot {slot} to {project_label(target)} "
                     f"{bank_label(target_bank)} slot {destination}")

    def rename(self):
        slot = self._selected()
        if slot is None or self.file.name(slot) is None:
            messagebox.showinfo(TITLE, "Select a stored Program or Pattern to rename.")
            return
        name = simpledialog.askstring(TITLE, "New name:", initialvalue=self.file.name(slot), parent=self)
        if name is not None:
            self._edit(lambda: self.file.rename(slot, name.rstrip()), slot)

    def clear(self):
        slot = self._selected()
        if slot is not None and self.file.record(slot) is not None and \
                confirm_destructive(f"Clear slot {slot}?"):
            self._edit(lambda: self.file.clear(slot), slot)

    def export_slot(self):
        slot = self._selected()
        if slot is None or self.file.record(slot) is None:
            return
        label = kind_label(self.file.kind)
        name = (self.file.name(slot) or f"{label} {slot_label(slot)}").strip()
        safe = "".join("_" if c in '<>:"/\\|?*' else c for c in name)
        export_file(self.app, f"{label} slot {slot}", safe + RECORD_SUFFIX, RECORD_SUFFIX,
                    self.file.export_record(slot))

    def import_slot(self):
        slot = self._selected()
        if slot is None:
            return
        name = filedialog.askopenfilename(title=f"Import into slot {slot}",
                                          filetypes=[("Slate local record", "*" + RECORD_SUFFIX)])
        if name and (self.file.record(slot) is None or self._confirm_overwrite(self.document.path, slot)):
            def load():
                with Path(name).open("rb") as stream:
                    self.file.import_record(slot, stream.read(self.file.maximum + 1))
            self._edit(load, slot)

    def _fit_columns(self):
        if self.tree.winfo_width() > 1:
            fixed = TABLE_BORDER + sum(self.tree.column(key, "width") for key in ("slot", "summary"))
            if self.file and self.file.kind in preset_files.pattern_kinds():
                fixed += self.tree.column("#0", "width")
            self.tree.column("name", width=max(1, self.tree.winfo_width() - fixed))

    def _refresh(self, select=None):
        self.tree.delete(*self.tree.get_children())
        self.images.clear()
        self.previews.clear()
        pattern = self.file and self.file.kind in preset_files.pattern_kinds()
        self.tree.configure(show="tree headings" if pattern else "headings")
        self._fit_columns()
        used = sum(record is not None for record in self.file.records) if self.file else 0
        if used and self.file.kind in preset_files.SLOT_KINDS:
            self.filter.pack(side="right")
        else:
            self.filter.pack_forget()
        if self.file:
            for slot in self.file.slots:
                payload = self.file.payload(slot)
                if payload is None and used and self.used_only.get():
                    continue
                name, summary = "Empty", ""
                if payload is not None:
                    name = self.file.name(slot) or kind_label(self.file.kind)
                    preview = self.previews[slot] = describe(self.file.kind, payload)
                    summary = preview.summary
                    if preview.steps:
                        self.images[slot] = rhythm_image(self.tree, preview.steps)
                self.tree.insert("", "end", iid=str(slot), values=(slot_label(slot), name, summary),
                                 image=self.images.get(slot, ""))
            self.status.set(f"{self.file.file_name}   ·   {used}/{len(self.file.slots)} used"
                            + ("   ·   Unsaved changes" if self.dirty else ""))
            items = self.tree.get_children()
            item = next((item for item in items if int(item) >= (select or 0)), items[-1])
            self.tree.selection_set(item)
            self.tree.focus(item)
            self.tree.see(item)
        self._inspect()

    def _inspect(self):
        slot = self._selected()
        preview = self.previews.get(slot)
        if slot is None:
            self.inspector.show()
        else:
            name = self.tree.set(str(slot), "name")
            self.inspector.show(f"{slot_label(slot)}   {name}", preview)
        banked = slot is not None and self.file.kind in preset_files.SLOT_KINDS
        stored = banked and preview is not None
        enabled = {"Save": self.dirty, "Revert": self.dirty, "Rename…": stored, "Copy to…": stored,
                   "Move up": stored and slot > self.file.slots[0],
                   "Move down": stored and slot < self.file.slots[-1], "Clear": preview is not None}
        for label, button in self.buttons.items():
            button.configure(state="normal" if enabled[label] else "disabled")
        for label, active in (("Move to…", stored), ("Swap with…", stored), ("Copy to project…", stored),
                              ("Copy to key…", stored and self.file.kind == preset_files.PROGRAM),
                              ("Export slot…", preview is not None), ("Import slot…", slot is not None)):
            self.menu.entryconfigure(label, state="normal" if active else "disabled")
