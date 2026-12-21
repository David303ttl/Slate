# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Compact rhythm strips and a read-only inspector for the selected slot."""

import tkinter as tk
from tkinter import font, ttk

from slate_tools.images.preset_preview import TIE
from slate_tools.manager.theme import CONTROL, HIT, MUTED, NOTE_FILL

COLUMNS = 16
GROUP = 4
STRIP_WIDTH = 208
STRIP_HEIGHT = 12
STAGE_THRESHOLDS_SECONDS = (0.01, 0.1, 1.0)
STAGE_UNITS = 2
SUSTAIN_UNITS = 4
GRAPH_PADDING = 10
GRAPH_LINES = 5


def rhythm_image(parent, steps):
    """Use one pixel strip per occupied pattern; short loops retain a 16-step scale."""
    image = tk.PhotoImage(master=parent, width=STRIP_WIDTH, height=STRIP_HEIGHT)
    pitch = STRIP_WIDTH / max(COLUMNS, len(steps))
    for index, step in enumerate(steps):
        left = round(index * pitch)
        right = round((index + 1) * pitch) - 1
        if step.hit:
            image.put(HIT, to=(left, 0, right, STRIP_HEIGHT))
        else:
            mid = STRIP_HEIGHT // 2
            image.put(MUTED, to=(left, mid - 1, right if step == TIE else left + 1, mid + 1))
    return image


class Inspector(ttk.Frame):
    def __init__(self, parent):
        super().__init__(parent, padding=(0, 6, 0, 0))
        self.heading = ttk.Label(self, font="TkHeadingFont")
        self.heading.pack(anchor="w")
        self.grid_view = tk.Canvas(self, highlightthickness=0, width=1)
        self.grid_view.bind("<Configure>", lambda _: self._draw())
        self.detail = ttk.Label(self, foreground=MUTED, justify="left")
        self.detail.pack(anchor="w", pady=(3, 0))
        self.steps = ()
        self.envelopes = ()
        self.line = font.nametofont("TkDefaultFont").metrics("linespace")

    def show(self, title="", preview=None):
        self.steps = preview.steps if preview else ()
        self.envelopes = preview.envelopes if preview else ()
        summary = preview.summary if preview else ""
        if self.steps:
            summary = "    ·    ".join(filter(None, (summary, preview.detail)))
        self.heading.configure(text="    ".join(filter(None, (title, summary))))
        self.detail.configure(text=(preview.legend if self.steps else preview.detail) if preview else "")
        if self.steps:
            rows = (len(self.steps) + COLUMNS - 1) // COLUMNS
            self.row_height = self.line * (3 if any(s.mark for s in self.steps) else 2) + 6
            height = self.row_height * rows
        elif self.envelopes:
            height = self.line * GRAPH_LINES
        else:
            height = 0
        if height:
            self.grid_view.configure(height=height)
            self.grid_view.pack(fill="x", before=self.detail)
            self._draw()
        else:
            self.grid_view.pack_forget()
            self.grid_view.delete("all")

    def _draw(self):
        canvas = self.grid_view
        canvas.delete("all")
        if self.envelopes:
            self._draw_envelopes()
            return
        width = canvas.winfo_width() / COLUMNS
        for index, step in enumerate(self.steps):
            row, col = divmod(index, COLUMNS)
            top = row * self.row_height
            left = col * width + (4 if col % GROUP == 0 else 1)
            right = (col + 1) * width - 1
            middle = (left + right) / 2
            canvas.create_rectangle(left, top + self.line + 1, right, top + self.row_height - 2,
                                    outline="", fill=NOTE_FILL if step.hit else CONTROL)
            for offset, text, colour, style in ((0, index + 1, MUTED, "TkSmallCaptionFont"),
                                                 (1, step.label, HIT if step.hit else MUTED, "TkHeadingFont"),
                                                 (2, step.mark, HIT, "TkDefaultFont")):
                if text:
                    canvas.create_text(middle, top + (offset + 0.5) * self.line + 1,
                                       text=text, fill=colour, font=style)

    def _draw_envelopes(self):
        """Show schematic ADSR outlines with the panel's time grouping."""
        def units(seconds):
            if not seconds:
                return 0
            return STAGE_UNITS + sum(round(seconds, 6) >= threshold for threshold in STAGE_THRESHOLDS_SECONDS)

        canvas = self.grid_view
        width = canvas.winfo_width() / len(self.envelopes)
        top, bottom = self.line + 3, (GRAPH_LINES - 1) * self.line - 4
        for index, env in enumerate(self.envelopes):
            left, right = index * width + GRAPH_PADDING, (index + 1) * width - GRAPH_PADDING
            center = (left + right) / 2
            attack, decay, release = map(units, (env.attack, env.decay, env.release))
            scale = (right - left) / (attack + decay + SUSTAIN_UNITS + release)
            level = bottom - env.sustain * (bottom - top)
            canvas.create_text(center, self.line / 2, text=env.name, font="TkHeadingFont")
            canvas.create_line(left, bottom, left + attack * scale, top, left + (attack + decay) * scale, level,
                               right - release * scale, level, right, bottom, fill=HIT, width=2)
            text = f"A {env.attack:.3g}s   D {env.decay:.3g}s   S {env.sustain:.0%}   R {env.release:.3g}s"
            canvas.create_text(center, (GRAPH_LINES - 0.5) * self.line, text=text,
                               font="TkSmallCaptionFont", fill=MUTED)
