# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Select the USB Audio setting of any application image through the public SysEx command."""
import time

from slate_tools.device import public_sysex
from slate_tools.device.midi_transport import MidiPort

ENUMERATION_SECONDS = 30
POLL_SECONDS = 0.2
DISCONNECTED = (OSError, RuntimeError, TimeoutError, ValueError)


def read(port):
    """Return the verified device's current setting."""
    with MidiPort(port, incoming=True) as incoming, MidiPort(port) as outgoing:
        client = public_sysex.Client(incoming, outgoing)
        client.verify_identity()
        return client.usb_audio()


def select(port, enabled):
    """Select ON or OFF. USB MIDI disconnects while the setting changes, so the result is read back
    after re-enumeration."""
    if read(port)['enabled'] == enabled:
        return
    try:
        with MidiPort(port, incoming=True) as incoming, MidiPort(port) as outgoing:
            public_sysex.Client(incoming, outgoing).usb_audio(enabled)
    except DISCONNECTED:
        pass
    deadline = time.monotonic() + ENUMERATION_SECONDS
    failure = None
    while time.monotonic() < deadline:
        try:
            mode = read(port)
            if mode['failed']:
                raise RuntimeError('USB Audio change failed')
            if mode['enabled'] == enabled and not mode['reconnecting']:
                return
        except DISCONNECTED as error:
            failure = error
        time.sleep(POLL_SECONDS)
    raise TimeoutError(f'USB Audio did not settle: {failure}')


def enable(port):
    """Start a fresh USB source generation with USB Audio enabled."""
    select(port, False)
    select(port, True)
