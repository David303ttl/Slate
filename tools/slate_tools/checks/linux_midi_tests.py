# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Linux ALSA rawmidi discovery, SysEx framing and short-message parsing tests."""

import errno
from pathlib import Path
import tempfile

from slate_tools.device import linux_midi as midi


def _expect_failure(operation, fragment):
    try:
        operation()
    except (OSError, ValueError, RuntimeError) as error:
        if fragment not in str(error):
            raise RuntimeError(f"unexpected error: {error}") from error
        return
    raise RuntimeError(f"expected failure containing {fragment!r}")


def _add_alsa_midi(proc_root, dev_root, card, device, name, *, has_input=True, has_output=True, create_node=True):
    info = proc_root / f"card{card}" / f"midi{device}"
    info.parent.mkdir(parents=True, exist_ok=True)
    lines = [name, ""]
    if has_output:
        lines.extend(["Output 0", "  Tx bytes     : 0"])
    if has_input:
        lines.extend(["Input 0", "  Rx bytes     : 0"])
    info.write_text("\n".join(lines) + "\n", encoding="utf-8")
    if create_node:
        node = dev_root / f"midiC{card}D{device}"
        node.parent.mkdir(parents=True, exist_ok=True)
        node.write_bytes(b"")
        return str(node)
    return None


def _test_discovery_and_wait():
    with tempfile.TemporaryDirectory(prefix="slate linux midi ") as temporary:
        root = Path(temporary)
        proc_root = root / "proc"
        dev_root = root / "dev"
        proc_root.mkdir()
        dev_root.mkdir()
        assert midi.port_names(incoming=True, proc_root=proc_root, dev_root=dev_root) == []
        _add_alsa_midi(proc_root, dev_root, 0, 0, "Controller", has_input=True, has_output=False)
        _add_alsa_midi(proc_root, dev_root, 1, 0, "Slate", has_input=True, has_output=True)
        _add_alsa_midi(proc_root, dev_root, 2, 0, "Ghost", has_input=True, has_output=True, create_node=False)
        assert midi.port_names(incoming=True, proc_root=proc_root, dev_root=dev_root) == ["Controller", "Slate"]
        assert midi.port_names(incoming=False, proc_root=proc_root, dev_root=dev_root) == ["Slate"]
        waited = midi.wait_for_port("Slate", timeout_seconds=1.0, proc_root=proc_root, dev_root=dev_root)
        assert waited >= 0.0
        _expect_failure(
            lambda: midi.wait_for_port("Missing", timeout_seconds=0.0, proc_root=proc_root, dev_root=dev_root),
            "did not enumerate",
        )
    print("PASS Linux ALSA rawmidi discovery: enumerates cards/devices in order and waits for Slate")


def _test_sysex_and_short_io():
    with tempfile.TemporaryDirectory(prefix="slate linux midi io ") as temporary:
        root = Path(temporary)
        proc_root = root / "proc"
        dev_root = root / "dev"
        _add_alsa_midi(proc_root, dev_root, 1, 0, "Slate", has_input=True, has_output=True)

        written = bytearray()
        closed = []

        def fake_open(_path, _flags):
            return 9

        def fake_write(fd, data):
            assert fd == 9
            written.extend(data)
            return len(data)

        def fake_close(fd):
            closed.append(fd)
            raise OSError(errno.ENODEV, "disconnected")

        with midi.MidiPort("Slate", incoming=False, proc_root=proc_root, dev_root=dev_root,
                           opener=fake_open, writer=fake_write, closer=fake_close) as out_port:
            out_port.short(0x90, 60, 100)
            out_port.short(0xC0, 5)
            out_port.short(0xF8)
            out_port.sysex(b"\xF0\x7D\x53\x01\xF7")
            _expect_failure(lambda: out_port.sysex(b""), "invalid MIDI SysEx output")
            _expect_failure(lambda: out_port.sysex(b"\x00" * (midi.BUFFER_BYTES + 1)), "invalid MIDI SysEx output")
        assert bytes(written) == b"\x90\x3C\x64\xC0\x05\xF8\xF0\x7D\x53\x01\xF7"
        assert closed == [9]

        chunks = [b"\xF0\x7D\x53", b"\x02\xF7\x90\x3C\x64\x3E\x50\xF8"]

        def fake_read(_fd, _size):
            if chunks:
                return chunks.pop(0)
            raise BlockingIOError()

        with midi.MidiPort("Slate", incoming=True, short_capture=True, proc_root=proc_root, dev_root=dev_root,
                           opener=fake_open, reader=fake_read, closer=lambda _fd: None) as in_port:
            sysex = in_port.receive()
            short = in_port.receive_short()
        assert sysex == [b"\xF0\x7D\x53\x02\xF7"]
        assert [row[2] for row in short] == [b"\x90\x3C\x64", b"\x90\x3E\x50", b"\xF8"]
    print("PASS Linux ALSA rawmidi I/O: writes short/SysEx, reassembles chunked SysEx and parses running status")


def run():
    _test_discovery_and_wait()
    _test_sysex_and_short_io()


if __name__ == "__main__":
    run()
