# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Bounded WinMM MIDI input/output for automatic hardware measurements."""
import ctypes as c
from collections import deque
import os
import time

if os.name == "nt":
    from ctypes import wintypes as w
else:
    class _DummyWintypes:
        WORD = c.c_uint16
        DWORD = c.c_uint32
        UINT = c.c_uint
        WCHAR = c.c_wchar
    w = _DummyWintypes

NAME_CHARACTERS = 32
HEADER_RESERVED_WORDS = 8
INPUT_BUFFERS = 4
BUFFER_BYTES = 256
HEADER_DONE = 1
TRANSFER_TIMEOUT_SECONDS = 3
POLL_SECONDS = 0.002
MIDI_DATA1_SHIFT_BITS = 8
MIDI_DATA2_SHIFT_BITS = 16
CALLBACK_FUNCTION = 0x30000
MIDI_IO_STATUS = 0x20
MIM_DATA, MIM_MOREDATA = 0x3C3, 0x3CC
SHORT_CAPTURE_LIMIT = 4096
# A driver that refuses Close still owns the prepared ctypes storage. Retain it
# until an explicit retry succeeds or this measurement process exits.
_unclosed_ports = []


def _retry_unclosed_ports():
    """Finish prior failed closes before another measurement opens ports."""
    for port in tuple(_unclosed_ports):
        port.close()
    if _unclosed_ports:
        raise RuntimeError("WinMM still owns MIDI buffers from a prior failed close")


class InputCaps(c.Structure):
    _fields_ = [("manufacturer", w.WORD), ("product", w.WORD), ("version", w.DWORD),
                ("name", w.WCHAR * NAME_CHARACTERS), ("support", w.DWORD)]


class OutputCaps(c.Structure):
    _fields_ = [("manufacturer", w.WORD), ("product", w.WORD), ("version", w.DWORD),
                ("name", w.WCHAR * NAME_CHARACTERS), ("technology", w.WORD), ("voices", w.WORD),
                ("notes", w.WORD), ("channel_mask", w.WORD), ("support", w.DWORD)]


class Header(c.Structure):
    _fields_ = [("data", c.c_void_p), ("buffer_length", w.DWORD), ("recorded", w.DWORD),
                ("user", c.c_size_t), ("flags", w.DWORD), ("next", c.c_void_p),
                ("reserved", c.c_size_t), ("offset", w.DWORD),
                ("reserved_words", c.c_size_t * HEADER_RESERVED_WORDS)]


# The application's USB MIDI device name, from its USB product string.
APPLICATION_PORT = "Slate"
# Windows enumerates the application after ROM DFU exit; observed within a few seconds.
ENUMERATION_TIMEOUT_SECONDS = 30.0
ENUMERATION_POLL_SECONDS = 0.25


def wait_for_port(name=APPLICATION_PORT, timeout_seconds=ENUMERATION_TIMEOUT_SECONDS):
    """Wait until exactly one MIDI input and one MIDI output carry `name`; return the seconds waited."""
    started = time.monotonic()
    while True:
        if all(port_names(incoming=incoming).count(name) == 1 for incoming in (True, False)):
            return time.monotonic() - started
        if time.monotonic() - started >= timeout_seconds:
            raise RuntimeError(f"MIDI port {name!r} did not enumerate within {timeout_seconds:.0f} s; "
                               f"inputs {port_names(incoming=True)}, outputs {port_names()}")
        time.sleep(ENUMERATION_POLL_SECONDS)


def port_names(*, incoming=False):
    """List WinMM MIDI input or output device names in device order."""
    api = c.WinDLL("winmm")
    prefix = "midiIn" if incoming else "midiOut"
    caps_type = InputCaps if incoming else OutputCaps
    count = getattr(api, prefix + "GetNumDevs")
    count.restype = w.UINT
    caps_function = getattr(api, prefix + "GetDevCapsW")
    caps_function.argtypes = [c.c_size_t, c.c_void_p, w.UINT]
    caps_function.restype = w.UINT
    names = []
    for index in range(count()):
        caps = caps_type()
        checked(caps_function(index, c.byref(caps), c.sizeof(caps)))
        names.append(caps.name)
    return names


def checked(code):
    if code:
        raise RuntimeError(f"WinMM MIDI operation failed: {code}")


class MidiPort:
    def __init__(self, name, *, incoming=False, short_capture=False):
        if not isinstance(name, str) or not name.strip():
            raise ValueError("MIDI port name must not be empty")
        _retry_unclosed_ports()
        self.api = c.WinDLL("winmm")
        self.handle = c.c_void_p()
        self.name = None if incoming else name
        self.incoming = incoming
        self.buffers = []
        self.short_messages = deque()
        self.short_capture_lost = False
        self.callback = None
        prefix = "midiIn" if incoming else "midiOut"
        available = port_names(incoming=incoming)
        matches = [index for index, candidate in enumerate(available) if candidate == name]
        if len(matches) != 1:
            raise RuntimeError(f"expected one MIDI {'input' if incoming else 'output'} {name!r}; available: {available}")
        open_port = getattr(self.api, prefix + "Open")
        open_port.argtypes = [c.POINTER(c.c_void_p), w.UINT, c.c_size_t, c.c_size_t, w.DWORD]
        open_port.restype = w.UINT
        for suffix in ("PrepareHeader", "UnprepareHeader") + (("AddBuffer",) if incoming else ("LongMsg",)):
            function = getattr(self.api, prefix + suffix)
            function.argtypes = [c.c_void_p, c.POINTER(Header), w.UINT]
            function.restype = w.UINT
        for suffix in ("Reset", "Close") + (("Start", "Stop") if incoming else ()):
            function = getattr(self.api, prefix + suffix)
            function.argtypes = [c.c_void_p]
            function.restype = w.UINT
        if not incoming:
            self.api.midiOutShortMsg.argtypes = [c.c_void_p, w.DWORD]
            self.api.midiOutShortMsg.restype = w.UINT
        if short_capture:
            if not incoming:
                raise ValueError('short MIDI capture requires an input')
            callback_type = c.WINFUNCTYPE(None, c.c_void_p, w.UINT, c.c_size_t, c.c_size_t, c.c_size_t)
            self.callback = callback_type(self._capture_short)
        address = c.cast(self.callback, c.c_void_p).value if self.callback is not None else 0
        flags = CALLBACK_FUNCTION | MIDI_IO_STATUS if self.callback is not None else 0
        checked(open_port(c.byref(self.handle), matches[0], address, 0, flags))
        try:
            if incoming:
                for _ in range(INPUT_BUFFERS):
                    buffer = (c.c_ubyte * BUFFER_BYTES)()
                    header = Header(data=c.addressof(buffer), buffer_length=BUFFER_BYTES)
                    checked(self.api.midiInPrepareHeader(self.handle, c.byref(header), c.sizeof(header)))
                    self.buffers.append((header, buffer))
                    checked(self.api.midiInAddBuffer(self.handle, c.byref(header), c.sizeof(header)))
                checked(self.api.midiInStart(self.handle))
                self.started_ns = time.perf_counter_ns()
        except BaseException as error:
            self._close_after_error(error)
            raise

    def short(self, status, data1=0, data2=0):
        if self.incoming:
            raise ValueError("cannot send to MIDI input")
        checked(self.api.midiOutShortMsg(self.handle, status | (data1 << MIDI_DATA1_SHIFT_BITS) | (data2 << MIDI_DATA2_SHIFT_BITS)))

    def sysex(self, message):
        if self.incoming or not 0 < len(message) <= BUFFER_BYTES:
            raise ValueError("invalid MIDI SysEx output")
        buffer = (c.c_ubyte * len(message)).from_buffer_copy(message)
        header = Header(data=c.addressof(buffer), buffer_length=len(message))
        checked(self.api.midiOutPrepareHeader(self.handle, c.byref(header), c.sizeof(header)))
        self.buffers.append((header, buffer))
        try:
            checked(self.api.midiOutLongMsg(self.handle, c.byref(header), c.sizeof(header)))
            deadline = time.monotonic() + TRANSFER_TIMEOUT_SECONDS
            while not header.flags & HEADER_DONE:
                if time.monotonic() >= deadline:
                    raise TimeoutError("MIDI SysEx write timed out")
                time.sleep(POLL_SECONDS)
        except BaseException as error:
            self._close_after_error(error)
            raise
        try:
            checked(self.api.midiOutUnprepareHeader(self.handle, c.byref(header), c.sizeof(header)))
            self.buffers.remove((header, buffer))
        except BaseException as error:
            self._close_after_error(error)
            raise

    def receive(self):
        if not self.incoming or not self.handle:
            raise ValueError("MIDI input is not open")
        messages = []
        for header, buffer in self.buffers:
            if header.flags & HEADER_DONE:
                if header.recorded > BUFFER_BYTES:
                    raise RuntimeError("WinMM input exceeded buffer")
                messages.append(bytes(buffer[:header.recorded]))
                header.recorded = 0
                checked(self.api.midiInAddBuffer(self.handle, c.byref(header), c.sizeof(header)))
        return messages

    def _capture_short(self, _handle, message, _instance, word, timestamp):
        if message in (MIM_DATA, MIM_MOREDATA):
            if len(self.short_messages) >= SHORT_CAPTURE_LIMIT:
                self.short_capture_lost = True
            else:
                self.short_messages.append((timestamp, time.perf_counter_ns(), word))

    def receive_short(self):
        if self.short_capture_lost:
            raise RuntimeError('WinMM short-message capture overflow')
        messages = []
        while self.short_messages:
            timestamp, host_ns, word = self.short_messages.popleft()
            status = word & 0xff
            family = status & 0xf0
            size = 2 if family in (0xc0, 0xd0) or status in (0xf1, 0xf3) else 3 if status < 0xf0 or status == 0xf2 else 1
            messages.append((timestamp, host_ns, word.to_bytes(4, 'little')[:size]))
        return messages

    def close(self):
        if not self.handle:
            return
        prefix = "midiIn" if self.incoming else "midiOut"
        failures = []
        def attempt(suffix, *arguments):
            code = getattr(self.api, prefix + suffix)(self.handle, *arguments)
            if code:
                failures.append(f"{prefix}{suffix}: {code}")
            return not code
        if self.incoming:
            attempt("Stop")
        attempt("Reset")
        for pair in list(self.buffers):
            header, _ = pair
            if attempt("UnprepareHeader", c.byref(header), c.sizeof(header)):
                self.buffers.remove(pair)
        if attempt("Close"):
            self.handle = c.c_void_p()
            self.buffers.clear()
            if self in _unclosed_ports:
                _unclosed_ports.remove(self)
        elif self not in _unclosed_ports:
            _unclosed_ports.append(self)
        if failures:
            raise RuntimeError("WinMM cleanup failed: " + "; ".join(failures))

    def _close_after_error(self, error):
        try:
            self.close()
        except (OSError, RuntimeError) as cleanup:
            error.add_note(str(cleanup))

    def __enter__(self):
        return self

    def __exit__(self, kind, error, traceback):
        if error is None:
            self.close()
        else:
            self._close_after_error(error)
