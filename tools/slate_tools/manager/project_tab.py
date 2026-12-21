# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Projects tab: create, duplicate, swap, renumber and delete project folders."""

from tkinter import messagebox, simpledialog, ttk

from slate_tools.common import preset_files
from slate_tools.common.preset_files import project_label
from slate_tools.images import project_files
from slate_tools.manager.widgets import TITLE, confirm_destructive, scrolled_tree

TREE_ROWS = 18


class ProjectTab(ttk.Frame):
    def __init__(self, parent, app):
        super().__init__(parent, padding=10)
        self.app = app
        body = ttk.Frame(self)
        body.pack(fill="both", expand=True, pady=6)
        self.tree = scrolled_tree(body, (("project", "Project", 70), ("files", "Files", 580)),
                                  height=TREE_ROWS)
        self.tree.bind("<Double-1>", self._double_click)
        self.tree.bind("<Return>", lambda _: self.open_selected())
        buttons = ttk.Frame(body, padding=(10, 0))
        buttons.pack(side="left", fill="y")
        for label, command in (("Open library", self.open_selected), ("New", self.new),
                               ("Duplicate to…", self.duplicate), ("Swap with…", self.swap),
                               ("Renumber…", self.renumber), ("Delete", self.delete),
                               ("Refresh", self.refresh)):
            ttk.Button(buttons, text=label, command=command, width=16).pack(pady=2)
        ttk.Label(self, style="Muted.TLabel", wraplength=820, justify="left", text=(
            "A project is the folder SLATE/PROJ/Pppp: its Project record and its Program and Pattern banks. Sounds "
            "name shared wavetable banks by number, so a copied project or Program keeps playing the same files in "
            "SLATE/WAVES. Copy Programs between projects from the Library tab.")
                  ).pack(anchor="w")

    def _double_click(self, event):
        item = self.tree.identify_row(event.y)
        if item:
            self.app.open_project(int(item))

    def open_selected(self):
        project = self._selected()
        if project is not None:
            self.app.open_project(project)

    def reset(self):
        self.tree.delete(*self.tree.get_children())

    def refresh(self):
        self.reset()
        if not self.app.slate:
            return
        for project in range(preset_files.PROJECT_COUNT):
            info = project_files.summary(self.app.slate, project)
            files = "—" if info is None else ", ".join(info["files"]) or "empty"
            self.tree.insert("", "end", iid=str(project), values=(project_label(project), files))
        current = self.app.library.project_number()
        if current is not None:
            self.tree.selection_set(str(current))
            self.tree.focus(str(current))
            self.tree.see(str(current))

    def _selected(self):
        selection = self.tree.selection()
        if not self.app.slate or not selection:
            messagebox.showinfo(TITLE, "Open a SLATE folder and select a project.")
            return None
        return int(selection[0])

    def _ask_project(self, prompt):
        last = preset_files.PROJECT_COUNT - 1
        return simpledialog.askinteger(TITLE, f"{prompt} (0-{last}):", minvalue=0, maxvalue=last, parent=self)

    def _apply(self, operation, message, *, affected=(), destructive=()):
        if not self.app.ready():
            return
        if destructive and not self.app.library.prepare_project_edit(destructive):
            return
        try:
            operation()
        except (OSError, ValueError) as error:
            messagebox.showerror(TITLE, str(error))
            return
        self.app.waves.reset()
        self.app.library.refresh_projects(affected)
        self.app.log(message)
        self.refresh()

    def new(self):
        project = self._selected()
        if project is not None:
            self._apply(lambda: project_files.new(self.app.slate, project),
                        f"Created project {project_label(project)}", affected=(project,))

    def duplicate(self):
        source = self._selected()
        target = source is not None and self._ask_project(f"Duplicate {project_label(source)} to project")
        if target is not False and target is not None:
            self._apply(lambda: project_files.duplicate(self.app.slate, source, target),
                        f"Duplicated {project_label(source)} to {project_label(target)}", affected=(target,))

    def swap(self):
        first = self._selected()
        second = first is not None and self._ask_project(f"Swap {project_label(first)} with project")
        if second is not False and second is not None:
            self._apply(lambda: project_files.swap(self.app.slate, first, second),
                        f"Swapped {project_label(first)} and {project_label(second)}",
                        affected=(first, second), destructive=(first, second) if second != first else ())

    def renumber(self):
        source = self._selected()
        target = source is not None and self._ask_project(f"Renumber {project_label(source)} to")
        if target is not False and target is not None:
            self._apply(lambda: project_files.move(self.app.slate, source, target),
                        f"Renumbered {project_label(source)} to {project_label(target)}",
                        affected=(source, target), destructive=(source,) if target != source else ())

    def delete(self):
        project = self._selected()
        if project is not None and confirm_destructive(f"Delete project {project_label(project)} and all its files?"):
            self._apply(lambda: project_files.delete(self.app.slate, project),
                        f"Deleted project {project_label(project)}", affected=(project,), destructive=(project,))
