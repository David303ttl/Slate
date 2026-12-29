# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Bounded Linux ALSA rawmidi input/output; no third-party dependency."""

from collections import deque
import errno
import os
from pathlib import Path
import re
import select
import sys
import time

from slate_tools.device.midi_transport import APPLICATION_PORT

BUFFER_BYTES = 256
TRANSFER_TIMEOUT_SECONDS = 3
POLL_SECONDS = 0.002
SHORT_CAPTURE_LIMIT = 4096
ENUMERATION_TIMEOUT_SECONDS = 30.0
ENUMERATION_POLL_SECONDS = 0.25
PROC_ASOUND_ROOT = Path("/proc/asound")
DEV_SND_ROOT = Path("/dev/snd")
MAX_CARDS = 64
MAX_DEVICES_PER_CARD = 16
SYSEX_START = 0xF0
SYSEX_END = 0xF7
REALTIME_MIN = 0xF8
CARD_PATTERN = re.compile(r"^card(\d+)$")
MIDI_PATTERN = re.compile(r"^midi(\d+)$")


def _discover_ports(proc_root=PROC_ASOUND_ROOT, dev_root=DEV_SND_ROOT):
    """Return list of dicts with name, path, has_input, has_output in card/device order."""
    if not proc_root.is_dir():
        return []
    cards = []
    for entry in proc_root.iterdir():
        match = CARD_PATTERN.match(entry.name)
        if match and entry.is_dir():
            cards.append((int(match.group(1)), entry))
    cards.sort(key=lambda row: row[0])
    if len(cards) > MAX_CARDS:
        raise RuntimeError("ALSA card enumeration exceeded bound")

    discovered = []
    for card_index, card_dir in cards:
        midi_files = []
        for entry in card_dir.iterdir():
            match = MIDI_PATTERN.match(entry.name)
            if match and entry.is_file():
                midi_files.append((int(match.group(1)), entry))
        midi_files.sort(key=lambda row: row[0])
        if len(midi_files) > MAX_DEVICES_PER_CARD:
            raise RuntimeError("ALSA rawmidi device enumeration exceeded bound")
        for device_index, info_path in midi_files:
            try:
                lines = info_path.read_text(encoding="utf-8", errors="replace").splitlines()
            except OSError:
                continue
            name = lines[0].strip() if lines else ""
            if not name:
                continue
            has_input = any(line.startswith("Input ") for line in lines[1:])
            has_output = any(line.startswith("Output ") for line in lines[1:])
            node = dev_root / f"midiC{card_index}D{device_index}"
            if not node.exists():
                continue
            discovered.append(dict(
                name=name,
                path=str(node),
                has_input=has_input,
                has_output=has_output,
            ))
    return discovered


def port_names(*, incoming=False, proc_root=PROC_ASOUND_ROOT, dev_root=DEV_SND_ROOT):
    """List ALSA rawmidi input or output device names in card/device order."""
    if sys.platform != "linux" and proc_root == PROC_ASOUND_ROOT:
        raise RuntimeError("Linux ALSA rawmidi transport requires Linux")
    key = "has_input" if incoming else "has_output"
    return [row["name"] for row in _discover_ports(proc_root, dev_root) if row[key]]


def wait_for_port(name=APPLICATION_PORT, timeout_seconds=ENUMERATION_TIMEOUT_SECONDS,
                  *, proc_root=PROC_ASOUND_ROOT, dev_root=DEV_SND_ROOT):
    """Wait until exactly one MIDI input and one MIDI output carry `name`; return the seconds waited."""
    started = time.monotonic()
    while True:
        inputs = port_names(incoming=True, proc_root=proc_root, dev_root=dev_root)
        outputs = port_names(incoming=False, proc_root=proc_root, dev_root=dev_root)
        if inputs.count(name) == 1 and outputs.count(name) == 1:
            return time.monotonic() - started
        if time.monotonic() - started >= timeout_seconds:
            raise RuntimeError(
                f"MIDI port {name!r} did not enumerate within {timeout_seconds:.0f} s; "
                f"inputs {inputs}, outputs {outputs}"
            )
        time.sleep(ENUMERATION_POLL_SECONDS)


def _short_message_size(status):
    family = status & 0xF0
    if family in (0xC0, 0xD0) or status in (0xF1, 0xF3):
        return 2
    if status < 0xF0 or status == 0xF2:
        return 3
    return 1


class MidiPort:
    def __init__(self, name, *, incoming=False, short_capture=False,
                 proc_root=PROC_ASOUND_ROOT, dev_root=DEV_SND_ROOT,
                 opener=os.open, reader=os.read, writer=os.write, closer=os.close):
        if not isinstance(name, str) or not name.strip():
            raise ValueError("MIDI port name must not be empty")
        if short_capture and not incoming:
            raise ValueError("short MIDI capture requires an input")
        self.incoming = incoming
        self.name = None if incoming else name
        self.short_capture = short_capture
        self._reader = reader
        self._writer = writer
        self._closer = closer
        self.fd = None
        self._sysex_buffer = bytearray()
        self._in_sysex = False
        self._short_buffer = bytearray()
        self._running_status = 0
        self._expected_short_length = 0
        self.short_messages = deque()
        self.short_capture_lost = False
        self.started_ns = time.perf_counter_ns()

        key = "has_input" if incoming else "has_output"
        discovered = [row for row in _discover_ports(proc_root, dev_root) if row[key]]
        matches = [row for row in discovered if row["name"] == name]
        if len(matches) != 1:
            available = [row["name"] for row in discovered]
            raise RuntimeError(
                f"expected one MIDI {'input' if incoming else 'output'} {name!r}; available: {available}"
            )
        flags = (os.O_RDONLY if incoming else os.O_WRONLY) | getattr(os, "O_NONBLOCK", 0)
        self.fd = opener(matches[0]["path"], flags)

    def _write_all(self, payload):
        if self.fd is None:
            raise RuntimeError("MIDI output is closed")
        view = memoryview(payload)
        written = 0
        deadline = time.monotonic() + TRANSFER_TIMEOUT_SECONDS
        while written < len(view):
            try:
                count = self._writer(self.fd, bytes(view[written:]))
            except BlockingIOError:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("MIDI write timed out")
                _, ready, _ = select.select([], [self.fd], [], min(POLL_SECONDS, remaining))
                if not ready and time.monotonic() >= deadline:
                    raise TimeoutError("MIDI write timed out")
                continue
            if count <= 0:
                raise RuntimeError("ALSA rawmidi write returned zero bytes")
            written += count

    def short(self, status, data1=0, data2=0):
        if self.incoming:
            raise ValueError("cannot send to MIDI input")
        size = _short_message_size(status)
        payload = bytes((status, data1, data2)[:size])
        self._write_all(payload)

    def sysex(self, message):
        if self.incoming or not 0 < len(message) <= BUFFER_BYTES:
            raise ValueError("invalid MIDI SysEx output")
        self._write_all(bytes(message))

    def _drain_raw(self):
        if not self.incoming or self.fd is None:
            raise ValueError("MIDI input is not open")
        chunks = []
        while True:
            try:
                chunk = self._reader(self.fd, BUFFER_BYTES)
            except BlockingIOError:
                break
            except OSError as error:
                if error.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                    break
                raise
            if not chunk:
                break
            chunks.append(chunk)
        return b"".join(chunks)

    def _parse_bytes(self, data):
        sysex_messages = []
        now_ns = time.perf_counter_ns()
        for byte in data:
            if byte >= REALTIME_MIN:
                if self.short_capture:
                    self._record_short(now_ns, bytes((byte,)))
                continue
            if byte == SYSEX_START:
                self._sysex_buffer.clear()
                self._sysex_buffer.append(byte)
                self._in_sysex = True
                self._short_buffer.clear()
                self._expected_short_length = 0
                continue
            if self._in_sysex:
                if byte == SYSEX_END:
                    self._sysex_buffer.append(byte)
                    if len(self._sysex_buffer) > BUFFER_BYTES:
                        raise RuntimeError("ALSA rawmidi SysEx input exceeded buffer")
                    sysex_messages.append(bytes(self._sysex_buffer))
                    self._sysex_buffer.clear()
                    self._in_sysex = False
                elif byte & 0x80:
                    self._sysex_buffer.clear()
                    self._in_sysex = False
                    self._feed_short(now_ns, byte)
                else:
                    if len(self._sysex_buffer) >= BUFFER_BYTES:
                        raise RuntimeError("ALSA rawmidi SysEx input exceeded buffer")
                    self._sysex_buffer.append(byte)
                continue
            self._feed_short(now_ns, byte)
        return sysex_messages

    def _record_short(self, host_ns, payload):
        if len(self.short_messages) >= SHORT_CAPTURE_LIMIT:
            self.short_capture_lost = True
            return
        timestamp_ms = (host_ns - self.started_ns) // 1_000_000
        self.short_messages.append((timestamp_ms, host_ns, payload))

    def _feed_short(self, host_ns, byte):
        if not self.short_capture:
            return
        if byte & 0x80:
            self._short_buffer.clear()
            self._short_buffer.append(byte)
            self._running_status = byte if byte < 0xF0 else 0
            self._expected_short_length = _short_message_size(byte)
            if self._expected_short_length == 1:
                self._record_short(host_ns, bytes(self._short_buffer))
                self._short_buffer.clear()
                self._expected_short_length = 0
            return
        if not self._short_buffer:
            if not self._running_status:
                return
            self._short_buffer.append(self._running_status)
            self._expected_short_length = _short_message_size(self._running_status)
        self._short_buffer.append(byte)
        if len(self._short_buffer) == self._expected_short_length:
            self._record_short(host_ns, bytes(self._short_buffer))
            self._short_buffer.clear()
            self._expected_short_length = 0

    def receive(self):
        return self._parse_bytes(self._drain_raw())

    def receive_short(self):
        self._parse_bytes(self._drain_raw())
        if self.short_capture_lost:
            raise RuntimeError("ALSA rawmidi short-message capture overflow")
        messages = list(self.short_messages)
        self.short_messages.clear()
        return messages

    def close(self):
        if self.fd is not None:
            fd = self.fd
            self.fd = None
            try:
                self._closer(fd)
            except OSError as error:
                if error.errno != errno.ENODEV:
                    raise

    def __enter__(self):
        return self

    def __exit__(self, kind, error, traceback):
        try:
            self.close()
        except (OSError, RuntimeError) as cleanup:
            if error is not None:
                error.add_note(str(cleanup))
            else:
                raise
