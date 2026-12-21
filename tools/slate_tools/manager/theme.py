# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Shared dark palette for Slate Manager windows, controls and previews."""

import sys
import tkinter as tk
from tkinter import ttk

PANEL = "#20242b"
FIELD = "#14181e"
CONTROL = "#303640"
HOVER = "#3e4856"
EDGE = "#495360"
TEXT = "#edf1f6"
MUTED = "#b1bdcb"
DISABLED = "#929dab"
SELECT = "#23557a"
ACCENT = "#87ceff"
HIT = "#6de3bf"
NOTE_FILL = "#173c36"
DWMWA_USE_IMMERSIVE_DARK_MODE = 20


def _caption(event):
    """Ask the Windows compositor for dark non-client areas on mapped windows."""
    if not isinstance(event.widget, (tk.Tk, tk.Toplevel)):
        return
    from ctypes import byref, c_int, c_void_p, sizeof, windll
    handle = int(event.widget.wm_frame(), 0)
    enabled = c_int(1)
    windll.dwmapi.DwmSetWindowAttribute(c_void_p(handle), DWMWA_USE_IMMERSIVE_DARK_MODE,
                                       byref(enabled), sizeof(enabled))


def apply(root):
    root.configure(background=PANEL)
    if sys.platform == "win32":
        root.bind_all("<Map>", _caption, add="+")
    for option, colour in {
        "background": PANEL, "foreground": TEXT, "disabledForeground": DISABLED,
        "activeBackground": SELECT, "activeForeground": TEXT, "selectBackground": SELECT,
        "selectForeground": TEXT, "insertBackground": TEXT, "highlightBackground": PANEL,
        "highlightColor": ACCENT, "troughColor": FIELD, "Button.background": CONTROL,
        "Entry.background": FIELD, "Text.background": FIELD, "Listbox.background": FIELD,
        "Canvas.background": FIELD, "Scale.background": EDGE, "Scale.activeBackground": SELECT,
    }.items():
        root.option_add("*" + option, colour)

    style = ttk.Style(root)
    style.theme_use("clam")
    style.configure(".", background=PANEL, foreground=TEXT, fieldbackground=FIELD,
                    selectbackground=SELECT, selectforeground=TEXT, insertcolor=TEXT,
                    bordercolor=EDGE, lightcolor=PANEL, darkcolor=PANEL, troughcolor=FIELD,
                    arrowcolor=TEXT, focuscolor=ACCENT)
    disabled = [("disabled", DISABLED)]
    focus = [("focus", ACCENT)]
    style.map(".", background=[("disabled", PANEL), ("active", HOVER)], foreground=disabled,
              selectbackground=[("!focus", SELECT)], selectforeground=[("!focus", TEXT)])
    style.configure("Muted.TLabel", foreground=MUTED)
    for name in ("TButton", "TMenubutton", "Toolbutton", "TCombobox", "TScrollbar", "Heading"):
        style.configure(name, background=CONTROL, lightcolor=CONTROL, darkcolor=CONTROL)
        style.map(name, background=[("disabled", PANEL), ("pressed", SELECT), ("selected", SELECT),
                                    ("active", HOVER)], lightcolor=focus, darkcolor=focus,
                  bordercolor=focus, arrowcolor=disabled)
    for name in ("TEntry", "TCombobox"):
        style.map(name, fieldbackground=[("disabled", PANEL), ("readonly", FIELD)],
                  foreground=disabled, bordercolor=focus, lightcolor=focus)
    style.map("TEntry", background=[("readonly", FIELD)])
    for name in ("TCheckbutton", "TRadiobutton"):
        style.configure(name, indicatorbackground=FIELD, indicatorforeground=ACCENT)
        style.map(name, indicatorbackground=[("disabled", PANEL), ("pressed", SELECT)],
                  indicatorforeground=disabled)
    style.configure("Treeview", background=FIELD, stripedbackground=PANEL)
    style.map("Treeview", background=[("selected", SELECT)], foreground=disabled + [("selected", TEXT)],
              bordercolor=focus)
    style.configure("TNotebook.Tab", background=FIELD, foreground=MUTED)
    style.map("TNotebook.Tab", background=[("selected", PANEL), ("active", HOVER)],
              foreground=[("selected", ACCENT), ("active", TEXT)], lightcolor=[("selected", ACCENT)])
    style.configure("TProgressbar", background=ACCENT)
