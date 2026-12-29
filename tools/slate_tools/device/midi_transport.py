# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Platform-dispatched host MIDI input/output transport."""

import os
import sys

from slate_tools.common.files import read_json
from slate_tools.common.paths import USB_DEFINITION

# The application's USB MIDI device name, from its USB product string.
APPLICATION_PORT = read_json(USB_DEFINITION)["product_name"]
DIN_PORT_VARIABLE = "SLATE_DIN_PORT"
POLL_SECONDS = 0.002
TRANSFER_TIMEOUT_SECONDS = 3
ENUMERATION_TIMEOUT_SECONDS = 30.0


def backend():
    if sys.platform == "win32":
        from slate_tools.device import windows_midi
        return windows_midi
    if sys.platform == "linux":
        from slate_tools.device import linux_midi
        return linux_midi
    raise RuntimeError(f"host MIDI transport is unsupported on {sys.platform}")


def port_names(*, incoming=False):
    return backend().port_names(incoming=incoming)


def wait_for_port(name=APPLICATION_PORT, timeout_seconds=ENUMERATION_TIMEOUT_SECONDS):
    return backend().wait_for_port(name=name, timeout_seconds=timeout_seconds)


def MidiPort(name, *, incoming=False, short_capture=False):
    return backend().MidiPort(name, incoming=incoming, short_capture=short_capture)


def add_din_port_argument(parser):
    parser.add_argument("--din-port", default=os.environ.get(DIN_PORT_VARIABLE),
                        help=f"host MIDI port wired to the Slate DIN ports (default: {DIN_PORT_VARIABLE})")


def require_din_port(name):
    if not name:
        raise SystemExit(f"Name the host DIN MIDI port with --din-port or {DIN_PORT_VARIABLE}")
    return name
