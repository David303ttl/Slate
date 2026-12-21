# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Display and audition prepared cycles at a common pitch."""

from ctypes import create_string_buffer
from io import BytesIO
import struct
import tkinter as tk
from tkinter import ttk, messagebox
import wave

from slate_tools.images.wavetable_author import AUDITION_RATE_HZ
from slate_tools.images.wavetable_bank import MORPH
from slate_tools.images.wavetable_mips import PCM_BYTES, PCM_MAX, periodic_cycle
from slate_tools.manager.theme import ACCENT, EDGE
from slate_tools.manager.widgets import TITLE

PITCH_HZ = 200
PERIOD = AUDITION_RATE_HZ // PITCH_HZ
SWEEP_SECONDS = 3
PREVIEW_GAIN = 0.5
PERCENT = 100
HEIGHT = 104


def blend(frames, position):
    left = int(position)
    right = min(left + 1, len(frames) - 1)
    fraction = position - left
    return [a + fraction * (b - a) for a, b in zip(frames[left], frames[right])]


def render(frames, position=None):
    """Render a loopable cycle or sweep linearly from the first to last frame."""
    if position is None:
        periods = [periodic_cycle(frame, PERIOD) for frame in frames]
        count = SWEEP_SECONDS * AUDITION_RATE_HZ
        samples = []
        for i in range(count):
            left, remainder = divmod(i * (len(periods) - 1), count - 1)
            right = left + bool(remainder)
            phase = i % PERIOD
            a, b = periods[left][phase], periods[right][phase]
            samples.append(a + (b - a) * remainder / (count - 1))
    else:
        samples = periodic_cycle(blend(frames, position), PERIOD)
    gain = min(PREVIEW_GAIN, PCM_MAX / max(1, max(map(abs, samples))))
    pcm = struct.pack(f"<{len(samples)}h", *(round(v * gain) for v in samples))
    data = BytesIO()
    with wave.open(data, "wb") as stream:
        stream.setparams((1, PCM_BYTES, AUDITION_RATE_HZ, 0, "NONE", ""))
        stream.writeframes(pcm if position is None else pcm * PITCH_HZ)
    return data.getvalue()


class Preview(ttk.Frame):
    def __init__(self, parent):
        super().__init__(parent)
        self.buffer = None
        self.frames = []
        self.canvas = tk.Canvas(self, height=HEIGHT, highlightthickness=1)
        self.canvas.pack(fill="both", expand=True)
        self.canvas.bind("<Configure>", self.draw)
        self.bind("<Unmap>", self.stop)
        bar = ttk.Frame(self)
        bar.pack(fill="x", pady=4)
        self.play = ttk.Button(bar, text="Play", command=self.toggle)
        self.play.pack(side="left")
        self.sweep = ttk.Button(bar, text="Sweep", command=lambda: self.start(True))
        self.sweep.pack(side="left", padx=4)
        self.label = ttk.Label(bar, width=16)
        self.label.pack(side="left")
        self.scale = tk.Scale(bar, orient="horizontal", showvalue=False, command=self.changed)
        self.scale.pack(fill="x", expand=True)
        self.show(None)

    def destroy(self):
        self.stop()
        super().destroy()

    def show(self, bank):
        self.stop()
        self.frames = bank.row_frames() if bank else []
        self.morph = bool(bank and bank.kind == MORPH)
        self.play.configure(state="normal" if bank else "disabled")
        self.sweep.configure(state="normal" if self.morph else "disabled")
        self.scale.configure(to=PERCENT if self.morph else max(0, len(self.frames) - 1))
        self.scale.set(0)
        self.draw()

    def position(self):
        value = self.scale.get()
        return value * (len(self.frames) - 1) / PERCENT if self.morph else value

    def changed(self, _):
        self.draw()
        if self.buffer is not None:
            self.start(False)

    def draw(self, event=None):
        self.canvas.delete("all")
        if not self.frames:
            self.label.configure(text="")
            return
        value = self.scale.get()
        self.label.configure(text=f"Position {value}%" if self.morph else f"Wave {value + 1} / {len(self.frames)}")
        frame = blend(self.frames, self.position())
        width, height = self.canvas.winfo_width(), self.canvas.winfo_height()
        self.canvas.create_line(0, height / 2, width, height / 2, fill=EDGE)
        self.canvas.create_line([(i * width / len(frame), height * (1 - v / PCM_MAX) / 2)
                                 for i, v in enumerate(frame + frame[:1])], fill=ACCENT, width=2)

    def toggle(self):
        if self.buffer is None:
            self.start(False)
        else:
            self.stop()

    def start(self, sweep):
        import winsound
        from ctypes import windll
        self.stop()
        # WinMM requires the memory image to stay alive until playback stops.
        self.buffer = create_string_buffer(render(self.frames, None if sweep else self.position()))
        flags = winsound.SND_MEMORY | winsound.SND_ASYNC | winsound.SND_NODEFAULT
        if not windll.winmm.PlaySoundW(self.buffer, None, flags if sweep else flags | winsound.SND_LOOP):
            self.buffer = None
            messagebox.showerror(TITLE, "Audio output unavailable.", parent=self)
            return
        self.play.configure(text="Stop")
        if sweep:
            self.timer = self.after(SWEEP_SECONDS * 1000, self.stop)

    def stop(self, event=None):
        if self.buffer is not None:
            from ctypes import windll
            windll.winmm.PlaySoundW(None, None, 0)
            self.buffer = None
            self.play.configure(text="Play")
            if getattr(self, "timer", None):
                self.after_cancel(self.timer)
                self.timer = None
