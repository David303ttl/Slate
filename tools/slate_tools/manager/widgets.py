# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Shared dialogs and layout widgets for Slate Manager tabs."""

import os
from pathlib import Path
import tkinter as tk
from tkinter import filedialog, messagebox, simpledialog, ttk

from slate_tools.common.files import write_bytes
from slate_tools.common.preset_files import local_limits

TITLE = "Slate Manager"
DATA_FOLDER = Path(os.environ.get("LOCALAPPDATA", Path.home())) / TITLE
REVIEW_WIDTH = 88
REVIEW_HEIGHT = 18


def ask_slate_folder(title="SLATE folder on the Slate USB key"):
    """Return the chosen SLATE folder, or None. The root of a key selects the folder inside it."""
    name = filedialog.askdirectory(title=title)
    if not name:
        return None
    folder = Path(name)
    return folder / "SLATE" if folder.name.upper() != "SLATE" and (folder / "SLATE").is_dir() else folder


def export_file(app, label, filename, suffix, data):
    """Export a standalone file without bypassing shared bank review."""
    if not app.ready():
        return
    name = filedialog.asksaveasfilename(title=f"Export {label}", initialfile=filename,
                                       defaultextension=suffix, filetypes=[(label, "*" + suffix)])
    if not name:
        return
    try:
        path = Path(name)
        if path.suffix.casefold() != suffix.casefold():
            raise ValueError(f"Choose a {suffix} filename.")
        folder = path.parent.resolve()
        waves = local_limits()["wave_folder"]
        if folder == (app.slate / waves).resolve() or (
                folder.name.casefold() == waves.casefold() and folder.parent.name.upper() == "SLATE"):
            raise ValueError("Export outside the shared bank folder. Use Copy from key to transfer banks.")
        write_bytes(path, data)
    except (ValueError, OSError) as error:
        messagebox.showerror(TITLE, f"Export failed: {error}")
        return
    app.log(f"Exported {path}")


def confirm_destructive(prompt):
    """Ask for explicit confirmation with a warning icon and a safe default."""
    return messagebox.askyesno(TITLE, prompt, icon="warning", default="no")


def browse_row(parent, label, variable, command):
    """Build a top selector row with a read-only path entry and Browse button."""
    row = ttk.Frame(parent)
    row.pack(fill="x")
    ttk.Label(row, text=label).pack(side="left")
    ttk.Entry(row, textvariable=variable, state="readonly").pack(side="left", fill="x", expand=True, padx=6)
    ttk.Button(row, text="Browse…", command=command).pack(side="left")
    return row


def scrolled_tree(parent, columns, *, height):
    """Build a single-selection table paired with its vertical scrollbar."""
    tree = ttk.Treeview(parent, columns=[name for name, _, _ in columns], show="headings",
                        height=height, selectmode="browse")
    for name, heading, width in columns:
        tree.heading(name, text=heading)
        tree.column(name, width=width, anchor="w")
    scroll = ttk.Scrollbar(parent, orient="vertical", command=tree.yview)
    tree.configure(yscrollcommand=scroll.set)
    scroll.pack(side="right", fill="y")
    tree.pack(side="left", fill="both", expand=True)
    return tree


class BankReview(simpledialog.Dialog):
    """Scrollable consequences of a shared library edit. Return and Escape both cancel."""

    def __init__(self, parent, action, lines, *, readonly=False):
        self.readonly = readonly
        self.action, self.lines = action, lines
        super().__init__(parent, TITLE)

    def body(self, master):
        ttk.Label(master, text=self.action, wraplength=680).pack(anchor="w", pady=6)
        text = tk.Text(master, width=REVIEW_WIDTH, height=REVIEW_HEIGHT, wrap="word")
        scroll = ttk.Scrollbar(master, command=text.yview)
        scroll.pack(side="right", fill="y")
        text.configure(yscrollcommand=scroll.set)
        text.insert("end", "\n".join(self.lines))
        text.configure(state="disabled")
        text.pack(fill="both", expand=True)

    def buttonbox(self):
        if self.readonly:
            ttk.Button(self, text="Close", command=self.cancel).pack(side="right", padx=8, pady=8)
        else:
            self._edit_buttons()
        self.bind("<Escape>", self.cancel)
        self.bind("<Return>", self.cancel)

    def _edit_buttons(self):
        ttk.Button(self, text="Apply", command=self.ok).pack(side="right", padx=8, pady=8)
        ttk.Button(self, text="Cancel", command=self.cancel).pack(side="right")

    def apply(self):
        self.result = True
