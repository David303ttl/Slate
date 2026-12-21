# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Slate Manager main window, shared log and single background worker."""

from pathlib import Path
import queue
import sys
import threading
import tkinter as tk
from tkinter import messagebox, ttk

from slate_tools.common.files import write_bytes
from slate_tools.common.paths import ROOT
from slate_tools.manager import runtime, theme
from slate_tools.manager.flasher_tab import BootloaderTab, FlasherTab
from slate_tools.manager.library_tab import LibraryTab
from slate_tools.manager.project_tab import ProjectTab
from slate_tools.manager.wavetable_tab import WavetableTab
from slate_tools.manager.widgets import DATA_FOLDER, TITLE, ask_slate_folder, browse_row

WINDOW_GEOMETRY = "900x640"
MINIMUM_WIDTH = 820
MINIMUM_HEIGHT = 600
QUEUE_POLL_MS = 50
LOG_LINES = 4
LAST_FOLDER = DATA_FOLDER / "folder.txt"


class App(tk.Tk):
    def __init__(self):
        super().__init__()
        theme.apply(self)
        self.title(TITLE)
        self._apply_icon()
        self.geometry(WINDOW_GEOMETRY)
        self.minsize(MINIMUM_WIDTH, MINIMUM_HEIGHT)
        self.events = queue.Queue()
        self.busy = False
        self.slate = None
        self.folder = tk.StringVar()
        header = ttk.Frame(self, padding=(10, 8))
        header.pack(fill="x")
        browse_row(header, "SLATE folder", self.folder, self.browse)

        footer = ttk.Frame(self, padding=6)
        footer.pack(side="bottom", fill="x")
        self.log_button = ttk.Button(footer, text="Show log", command=self.toggle_log)
        self.log_button.pack(side="right")
        self.message = tk.StringVar(value="Select a SLATE folder or open Firmware to update the device.")
        ttk.Label(footer, textvariable=self.message, width=1).pack(fill="x", expand=True, side="left")
        self.log_view = tk.Text(self, height=LOG_LINES, state="disabled", wrap="word")

        self.notebook = ttk.Notebook(self)
        self.notebook.pack(fill="both", expand=True, padx=6)
        self.library = LibraryTab(self.notebook, self)
        self.projects = ProjectTab(self.notebook, self)
        self.waves = WavetableTab(self.notebook, self)
        for tab, label in ((self.projects, "Projects"), (self.library, "Library"),
                           (self.waves, "Wavetables"), (FlasherTab(self.notebook, self), "Firmware"),
                           (BootloaderTab(self.notebook, self), "Bootloader")):
            self.notebook.add(tab, text=label)
        self.notebook.select(self.library)
        self.notebook.bind("<<NotebookTabChanged>>", self._show_tab)
        self.protocol("WM_DELETE_WINDOW", self.close)
        self.after(QUEUE_POLL_MS, self._drain)
        self.after_idle(self.restore_folder)

    def _apply_icon(self):
        self._icon_image = None
        icon_png = ROOT / runtime.ICON_PNG
        if icon_png.is_file():
            self._icon_image = tk.PhotoImage(file=str(icon_png))
            self.iconphoto(True, self._icon_image)
        if sys.platform == "win32":
            icon_ico = ROOT / runtime.ICON_ICO
            if icon_ico.is_file():
                self.iconbitmap(default=str(icon_ico))

    def toggle_log(self):
        if self.log_view.winfo_manager():
            self.log_view.pack_forget()
            self.log_button.configure(text="Show log")
        else:
            self.log_view.pack(side="bottom", fill="x", padx=6, before=self.notebook)
            self.log_view.see("end")
            self.log_button.configure(text="Hide log")

    def restore_folder(self):
        try:
            path = Path(LAST_FOLDER.read_text(encoding="utf-8"))
            if path.is_absolute() and path.is_dir():
                self.open_folder(path)
            else:
                self.message.set("Previous SLATE folder unavailable. Browse to select a folder.")
        except FileNotFoundError:
            pass
        except (OSError, ValueError) as error:
            self.log(f"Could not restore the SLATE folder: {error}")

    def browse(self):
        if not self.ready():
            return
        path = ask_slate_folder()
        if path is None or not self.open_folder(path):
            return
        try:
            LAST_FOLDER.parent.mkdir(parents=True, exist_ok=True)
            write_bytes(LAST_FOLDER, str(path).encode("utf-8"))
        except OSError as error:
            self.log(f"Could not remember the SLATE folder: {error}")

    def open_folder(self, path):
        if not self.ready():
            return False
        if not path.is_dir():
            messagebox.showerror(TITLE, f"Folder unavailable: {path}")
            return False
        if not self.library.discard_ok():
            return False
        self.slate = path
        self.folder.set(str(path))
        self.waves.reset()
        self.projects.reset()
        self.library.open_folder()
        self.message.set(f"Opened {path}")
        self._show_tab()
        return True

    def _show_tab(self, event=None):
        selected = self.notebook.select()
        if selected == str(self.projects):
            self.projects.refresh()
        elif selected == str(self.waves):
            self.waves.show_if_needed()

    def open_project(self, project):
        if self.library.open_project(project):
            self.notebook.select(self.library)
            self.library.tree.focus_set()

    def ready(self):
        if self.busy:
            messagebox.showwarning(TITLE, "Wait for the current operation to finish.")
            return False
        return True

    def close(self):
        if self.ready() and self.library.discard_ok():
            self.destroy()

    def log(self, message):
        """Thread-safe log append."""
        self.events.put(("log", message))

    def call_soon(self, function, *arguments):
        """Run a callable on the Tk thread."""
        self.events.put(("call", (function, arguments)))

    def run(self, work, done=None, *, title="Operation failed"):
        """Run one blocking job on a worker thread; report errors in a dialog."""
        if not self.ready():
            return
        self.busy = True

        def worker():
            try:
                result = work()
            except Exception as error:  # Every failure is reported, never silently dropped.
                self.events.put(("error", (title, error)))
            else:
                self.events.put(("done", (done, result)))

        threading.Thread(target=worker, daemon=True).start()

    def _drain(self):
        try:
            self._dispatch_events()
        finally:
            self.after(QUEUE_POLL_MS, self._drain)

    def _dispatch_events(self):
        while True:
            try:
                kind, value = self.events.get_nowait()
            except queue.Empty:
                break
            if kind == "log":
                self.message.set(" ".join(value.splitlines()))
                self.log_view.configure(state="normal")
                self.log_view.insert("end", value + "\n")
                self.log_view.see("end")
                self.log_view.configure(state="disabled")
            elif kind == "call":
                function, arguments = value
                function(*arguments)
            elif kind == "error":
                self.busy = False
                title, error = value
                self.log(f"{title}: {error}")
                messagebox.showerror(TITLE, f"{title}:\n{error}")
            elif kind == "done":
                self.busy = False
                callback, result = value
                if callback is not None:
                    callback(result)
            if kind in ("done", "error") and self.notebook.select() == str(self.waves):
                self.waves.show_if_needed()


def main():
    App().mainloop()
    return 0
