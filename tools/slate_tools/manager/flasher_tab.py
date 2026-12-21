# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Firmware and Bootloader tabs: admit a Slate image and program its Flash owner through ROM DFU."""

from pathlib import Path
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from slate_tools.device import firmware_update
from slate_tools.device.midi_transport import port_names
from slate_tools.manager.widgets import DATA_FOLDER, TITLE, browse_row

SESSIONS = DATA_FOLDER / "sessions"
SLATE_PORT_HINT = "slate"
PERCENT = 100
SHORT_DIGEST_CHARACTERS = 16


class ImageTab(ttk.Frame):
    """Shared image selection, progress and guarded worker launch for one Flash owner."""

    owner = None
    image_title = None
    prompt = None
    action = None

    def __init__(self, parent, app):
        super().__init__(parent, padding=10)
        self.app = app
        self.image = None
        self.path = tk.StringVar()
        self.info = tk.StringVar(value=self.prompt)
        browse_row(self, self.image_title, self.path, self.browse)
        ttk.Label(self, textvariable=self.info, justify="left").pack(anchor="w", pady=8)
        self.build_entry()
        self.progress = ttk.Progressbar(self, maximum=PERCENT)
        self.progress.pack(fill="x", pady=10)
        self.flash_button = ttk.Button(self, text=self.action, command=self.flash, state="disabled")
        self.flash_button.pack(anchor="e")

    def build_entry(self):
        raise NotImplementedError

    def describe(self, plan):
        raise NotImplementedError

    def browse(self):
        if not self.app.ready():
            return
        name = filedialog.askopenfilename(title=self.image_title,
                                          filetypes=[("Slate firmware", "*.bin"), ("All files", "*.*")])
        if not name:
            return
        self.path.set(name)
        self.progress.configure(value=0)
        try:
            image, plan = firmware_update.read_image(Path(name), self.owner)
        except (OSError, ValueError) as error:
            self.image = None
            self.flash_button.configure(state="disabled")
            self.info.set(f"Rejected: {error}")
            return
        self.image = image
        self.flash_button.configure(state="normal")
        self.info.set(self.describe(plan))

    def _progress(self, done, total):
        self.app.call_soon(self.progress.configure, {"value": done * PERCENT / total})

    def sector_text(self, plan):
        return (f"{len(self.image):,} bytes at {plan['start_address']:#010x}, "
                f"sectors {', '.join(str(row['index']) for row in plan['sectors'])}")


class FlasherTab(ImageTab):
    owner = "application"
    image_title = "Firmware image"
    prompt = "Select a Slate application .bin image."
    action = "Flash firmware"

    def build_entry(self):
        self.entry = tk.StringVar(value="midi")
        self.port = tk.StringVar()
        entry = ttk.LabelFrame(self, text="ROM DFU entry", padding=8)
        entry.pack(fill="x")
        midi = ttk.Frame(entry)
        midi.pack(fill="x")
        ttk.Radiobutton(midi, text="Reset the running Slate through MIDI port", value="midi",
                        variable=self.entry).pack(side="left")
        self.ports = ttk.Combobox(midi, textvariable=self.port, state="readonly", width=32)
        self.ports.pack(side="left", padx=6)
        ttk.Button(midi, text="Refresh", command=self.refresh_ports).pack(side="left")
        ttk.Radiobutton(entry, text="Slate is already in ROM DFU (maintenance menu ROM DFU)", value="rom",
                        variable=self.entry).pack(anchor="w", pady=(4, 0))
        ttk.Label(self, style="Muted.TLabel", wraplength=820, justify="left", text=(
            "Only the application sectors are erased and written. Manager verifies the bootloader is unchanged "
            "before restarting the device. A full Flash snapshot is "
            f"kept under {SESSIONS}.")).pack(anchor="w", pady=(10, 0))
        self.refresh_ports()

    def refresh_ports(self):
        try:
            names = sorted(set(port_names()) & set(port_names(incoming=True)))
        except (OSError, RuntimeError) as error:
            names = []
            self.app.log(f"MIDI port enumeration failed: {error}")
        self.ports["values"] = names
        preferred = [name for name in names if SLATE_PORT_HINT in name.lower()]
        self.port.set(preferred[0] if preferred else names[0] if names else "")

    def describe(self, plan):
        admission = plan["admission"]
        return (f"Valid Slate application: {self.sector_text(plan)}\n"
                f"Build identity {admission['build_identity_sha256'][:SHORT_DIGEST_CHARACTERS]}…  "
                f"source identity {admission['source_identity_sha256'][:SHORT_DIGEST_CHARACTERS]}…\n"
                f"SHA-256 {plan['sha256']}")

    def flash(self):
        if self.image is None or not self.app.ready():
            return
        midi_port = self.port.get() if self.entry.get() == "midi" else None
        if self.entry.get() == "midi" and not midi_port:
            messagebox.showerror(TITLE, "Select the Slate MIDI port, or enter ROM DFU from the menu.")
            return
        if not messagebox.askokcancel(TITLE, "Program this firmware into Slate now?\n"
                                      "Keep the USB cable connected until the update completes."):
            return
        image = self.image
        self.progress.configure(value=0)
        self.app.run(lambda: firmware_update.update(image, SESSIONS, midi_port=midi_port,
                                                    log=self.app.log, progress=self._progress),
                     lambda directory: messagebox.showinfo(TITLE, "Firmware update complete."),
                     title="Firmware update failed")


class BootloaderTab(ImageTab):
    owner = "bootloader"
    image_title = "Bootloader image"
    prompt = "Select a Slate bootloader .bin image."
    action = "Program bootloader"
    steps = ("1. Disconnect USB from Slate.",
             "2. Short JMP3 on the R5 assembly.",
             "3. Connect the USB-B device cable (not the USB-A key port).",
             "4. Select the image and press Program bootloader.",
             "5. When programming completes, disconnect USB, open JMP3 and reconnect USB.")

    def build_entry(self):
        entry = ttk.LabelFrame(self, text="Hardware ROM entry (JMP3)", padding=8)
        entry.pack(fill="x")
        for step in self.steps:
            ttk.Label(entry, text=step).pack(anchor="w")
        ttk.Label(self, style="Muted.TLabel", wraplength=820, justify="left", text=(
            "Only the bootloader sectors are erased and written. Manager verifies the application is unchanged. "
            "Protection settings are never changed, and the device is not left through ROM. "
            f"A full Flash snapshot is kept under {SESSIONS}.")).pack(anchor="w", pady=(10, 0))

    def describe(self, plan):
        return (f"Bootloader image candidate: {self.sector_text(plan)}\n"
                "Only the initial stack and reset vectors are checked.\n"
                f"SHA-256 {plan['sha256']}")

    def flash(self):
        if self.image is None or not self.app.ready():
            return
        if not messagebox.askokcancel(TITLE, "Replace the Slate bootloader now?\n\n"
                                      "A wrong or interrupted bootloader leaves Slate unable to start "
                                      "until it is programmed again through JMP3.\n"
                                      "Confirm that JMP3 is shorted and the USB-B cable is connected. "
                                      "Keep it connected until programming completes.",
                                      icon="warning"):
            return
        image = self.image
        self.progress.configure(value=0)
        self.app.run(lambda: firmware_update.update_bootloader(image, SESSIONS, log=self.app.log,
                                                               progress=self._progress),
                     lambda directory: messagebox.showinfo(
                         TITLE, "Bootloader programmed and verified.\n"
                                "Disconnect USB, open JMP3, then reconnect USB."),
                     title="Bootloader update failed")
