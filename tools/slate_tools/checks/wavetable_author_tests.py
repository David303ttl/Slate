# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Independent source resampling and prepared preview checks."""

import math
from io import BytesIO
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import wave

from slate_tools.images.wavetable_bank import MORPH
from slate_tools.images.wavetable_mips import periodic_cycle
from slate_tools.images.wavetable_author import audition_wav, prepare_morph, prepare_single, source_frames


def _fourier_checks():
    """Analytic passband, stopband, phase and wrap tests at unrelated cycle lengths."""
    def tone(t):
        return math.sin(math.tau * t + 0.43) + 0.25 * math.cos(7 * math.tau * t)

    frames = []
    for n in (31, 64, 73, 127, 256, 509, 600, 2048, 4096):
        frame = [tone(j / n) + 2.5 for j in range(n)]
        if n > 2 * 255:
            frame = [v + math.sin(math.tau * 255 * j / n) for j, v in enumerate(frame)]
        frames.append(frame)
        for size in (128, 240, 256):
            result = periodic_cycle(frame, size)
            assert max(abs(value - tone(i / size)) for i, value in enumerate(result)) < 1e-11
            assert abs(result[0] - result[-1] - (tone(1) - tone(1 - 1 / size))) < 1e-11
    bank = prepare_single("Periodic", frames)
    for row in range(bank.start, 7):
        first, *others = bank.row_frames(row)
        assert all(max(abs(a - b) for a, b in zip(first, cycle)) <= 1 for cycle in others)
    rejected = [math.sin(math.tau * 255 * j / 2048) for j in range(2048)]
    assert not any(prepare_single("Rejected", [rejected]).pcm)
    assert not any(prepare_morph("Rejected", [rejected]).pcm)
    nyquist = periodic_cycle([1, -1] * 16, 256)
    assert max(abs(value - math.cos(math.tau * 16 * j / 256)) for j, value in enumerate(nyquist)) < 1e-12


def check_authoring():
    source = [[(i % (8 + frame)) * 64 - 500 for i in range(73)] for frame in range(5)]
    _fourier_checks()
    with TemporaryDirectory() as directory:
        path = Path(directory) / "cycles.wav"
        with wave.open(str(path), "wb") as stream:
            stream.setparams((1, 2, 44100, 0, "NONE", "not compressed"))
            stream.writeframes(b"".join(struct.pack("<73h", *frame) for frame in source))
        authored = path.with_suffix(".json")
        authored.write_text(json.dumps(source), encoding="utf-8")
        for file in (path, authored):
            assert [list(frame) for frame in source_frames(file, 5, 73)] == source
        authored.write_text("[[32768]]", encoding="utf-8")
        for args in ((path, 4, 73), (authored, 1, 1), (path, 0, 0)):
            try:
                source_frames(*args)
            except ValueError:
                continue
            raise AssertionError("invalid PCM16 input accepted")

    assert not any(prepare_single("DC", [[100] * 16]).pcm)
    for bank in (prepare_morph("Sweep", source), prepare_single("Cycles", source, [3, 0, 2])):
        with wave.open(BytesIO(audition_wav(bank)), "rb") as wav:
            assert (wav.getnchannels(), wav.getsampwidth(), wav.getframerate()) == (1, 2, 48000)
            width = (256, 128, 64, 64, 64, 32, 32)[bank.start]
            stride = width * 2 if bank.kind == MORPH else len(bank.pcm) // bank.frames
            for index in range(bank.frames):
                offset = index * stride
                assert wav.readframes(width * 32) == bank.pcm[offset:offset + width * 2] * 32
            assert not wav.readframes(1)
