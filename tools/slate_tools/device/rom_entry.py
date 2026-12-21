# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Replay-protected public SysEx reset into STM32 ROM DFU and exact single-device enumeration."""

import errno
import time

from slate_tools.device import public_sysex, usb_descriptors, usb_transport
from slate_tools.device import midi_transport
from slate_tools.device.midi_transport import MidiPort

ENUMERATION_TIMEOUT_SECONDS = 10
ENUMERATION_POLL_SECONDS = 0.1
DISCONNECTED_OUTPUT_CLEANUP = 'WinMM cleanup failed: midiOutReset: 1'
REBOOT_TIMEOUT_SECONDS = 20
REBOOT_POLL_SECONDS = 1.0
REBOOT_STABLE_ANSWERS = 3


def request_reset(midi_port):
    """Spend a fresh ROM DFU token; the device disconnecting during output cleanup is expected."""
    try:
        with MidiPort(midi_port, incoming=True) as incoming, MidiPort(midi_port) as outgoing:
            public_sysex.Client(incoming, outgoing).rom_dfu()
    except RuntimeError as error:
        if str(error) != DISCONNECTED_OUTPUT_CLEANUP:
            raise
    except OSError as error:
        if error.errno not in (errno.ENODEV, errno.EIO):
            raise


def reboot(midi_port, timeout_seconds=REBOOT_TIMEOUT_SECONDS):
    """Reboot the installed application and wait until it answers public SysEx again."""
    midi_transport.wait_for_port(midi_port, timeout_seconds)
    try:
        with MidiPort(midi_port, incoming=True) as incoming, MidiPort(midi_port) as outgoing:
            public_sysex.Client(incoming, outgoing).reboot()
    except RuntimeError as error:
        if str(error) != DISCONNECTED_OUTPUT_CLEANUP:
            raise
    deadline = time.monotonic() + timeout_seconds
    answered = 0
    while answered < REBOOT_STABLE_ANSWERS:
        # The old MIDI interface disappears before the new one enumerates, and USB can enumerate again after boot.
        time.sleep(REBOOT_POLL_SECONDS)
        try:
            with MidiPort(midi_port, incoming=True) as incoming, MidiPort(midi_port) as outgoing:
                public_sysex.Client(incoming, outgoing).verify_identity()
            answered += 1
        except (RuntimeError, OSError, TimeoutError, ValueError):
            answered = 0
            if time.monotonic() >= deadline:
                raise


def wait_for_device(timeout_seconds=ENUMERATION_TIMEOUT_SECONDS):
    """Wait for exactly one compatible ROM DFU device and return its USB identity."""
    deadline = time.monotonic() + timeout_seconds
    while time.monotonic() < deadline:
        paths = usb_transport.device_paths()
        if len(paths) > 1:
            raise RuntimeError('multiple ROM DFU devices present; select the intended board before programming')
        if paths:
            device = usb_transport.open_device()
            try:
                return usb_descriptors.device_identity(device)
            finally:
                device.close()
        time.sleep(ENUMERATION_POLL_SECONDS)
    raise TimeoutError('application reset did not enumerate ROM DFU')


def enter(midi_port):
    request_reset(midi_port)
    return wait_for_device()
