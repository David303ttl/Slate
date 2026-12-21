# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Read arbitrary RIFF WAV audio and slice it into binary64 single-cycle wavetable frames."""

from dataclasses import dataclass
import math
import re
import struct

RIFF_HEADER = struct.Struct("<4sI4s")
CHUNK_HEADER = struct.Struct("<4sI")
FORMAT_CHUNK = struct.Struct("<HHIIHH")
EXTENSIBLE_TAIL = struct.Struct("<HHII12s")
SUBTYPE_SUFFIX = bytes.fromhex("00001000800000aa00389b71")
FORMAT_PCM = 0x0001
FORMAT_IEEE_FLOAT = 0x0003
FORMAT_EXTENSIBLE = 0xFFFE
PCM_SAMPLE_BITS = (8, 16, 24, 32)
FLOAT_SAMPLE_BITS = (32, 64)
BITS_PER_BYTE = 8
UNSIGNED_8_BIT_MIDPOINT = 128
SOURCE_CYCLE_SAMPLES = (64, 128, 256, 512, 1024, 2048)


@dataclass(frozen=True)
class Audio:
    sample_rate_hz: int
    channels: int
    bits: int
    floating: bool
    mono: tuple
    suggested_length: int | None = None

    @property
    def length(self):
        return len(self.mono)


def _check(condition, message):
    if not condition:
        raise ValueError(message)


def _chunks(data):
    _check(len(data) >= RIFF_HEADER.size, "file is too short for RIFF WAV")
    riff, extent, wave = RIFF_HEADER.unpack_from(data)
    _check(riff == b"RIFF" and wave == b"WAVE", "not a RIFF WAVE file")
    _check(extent + CHUNK_HEADER.size == len(data), "inconsistent RIFF length")
    offset = RIFF_HEADER.size
    while offset + CHUNK_HEADER.size <= len(data):
        identifier, size = CHUNK_HEADER.unpack_from(data, offset)
        start = offset + CHUNK_HEADER.size
        _check(start + size <= len(data), "truncated WAV chunk")
        yield identifier, memoryview(data)[start:start + size]
        offset = start + size + (size & 1)


def _sample_decoder(bits, floating):
    width = bits // BITS_PER_BYTE
    if floating:
        code = "<f" if bits == 32 else "<d"
        return width, lambda raw, offset: struct.unpack_from(code, raw, offset)[0]
    scale = float(1 << (bits - 1))
    if bits == 8:
        return width, lambda raw, offset: (raw[offset] - UNSIGNED_8_BIT_MIDPOINT) / scale
    return width, lambda raw, offset: int.from_bytes(raw[offset:offset + width], "little", signed=True) / scale


def decode(data):
    """Decode PCM 8/16/24/32-bit, IEEE float 32/64 or extensible WAV and average channels to mono."""
    fmt = samples = suggestion = None
    for identifier, body in _chunks(data):
        if identifier == b"clm ":
            match = re.match(rb"<!>([0-9]+) ", body)
            if match:
                suggestion = int(match[1])
        elif identifier == b"fmt ":
            _check(fmt is None, "multiple WAV format chunks")
            fmt = body
        elif identifier == b"data":
            _check(samples is None, "multiple WAV data chunks")
            samples = body
    _check(fmt is not None and len(fmt) >= FORMAT_CHUNK.size, "WAV has no format chunk")
    _check(samples is not None, "WAV has no data chunk")
    tag, channels, rate, _, block_align, bits = FORMAT_CHUNK.unpack_from(fmt)
    if tag == FORMAT_EXTENSIBLE:
        _check(len(fmt) >= FORMAT_CHUNK.size + EXTENSIBLE_TAIL.size, "truncated extensible WAV format")
        size, valid, _, tag, suffix = EXTENSIBLE_TAIL.unpack_from(fmt, FORMAT_CHUNK.size)
        _check(EXTENSIBLE_TAIL.size <= size + 2 <= len(fmt) - FORMAT_CHUNK.size, "invalid WAV format extent")
        _check(valid <= bits and suffix == SUBTYPE_SUFFIX, "invalid extensible WAV subtype")
    _check(rate > 0, "invalid WAV sample rate")
    floating = tag == FORMAT_IEEE_FLOAT
    _check(tag in (FORMAT_PCM, FORMAT_IEEE_FLOAT), f"unsupported WAV encoding {tag:#06x}")
    _check(bits in (FLOAT_SAMPLE_BITS if floating else PCM_SAMPLE_BITS), f"unsupported {bits}-bit WAV samples")
    _check(channels > 0 and block_align == channels * bits // BITS_PER_BYTE, "inconsistent WAV block alignment")
    width, sample = _sample_decoder(bits, floating)
    _check(len(samples) % block_align == 0, "partial WAV sample")
    count = len(samples) // block_align
    _check(count > 0, "WAV contains no audio")
    mono = tuple(sum(sample(samples, frame * block_align + channel * width) for channel in range(channels)) / channels
                 for frame in range(count))
    _check(all(map(math.isfinite, mono)), "non-finite WAV audio")
    return Audio(rate, channels, bits, floating, mono,
                 suggestion if suggestion and count % suggestion == 0 else None)


def split_samples(pcm, cycle_samples):
    length = len(pcm) if cycle_samples == 0 else cycle_samples
    _check(length > 0 and len(pcm) >= length, f"WAV is shorter than one {length}-sample cycle")
    _check(len(pcm) % length == 0, f"{len(pcm)} samples leave {len(pcm) % length} unused. Check frame length.")
    return [pcm[offset:offset + length] for offset in range(0, len(pcm) - length + 1, length)]


def parse_ranges(text, first, last):
    """Parse a list such as '1-8, 12, 16' of distinct numbers from first to last."""
    numbers = []
    for part in text.replace(" ", "").split(","):
        if not part:
            continue
        low, _, high = part.partition("-")
        _check(low.isdigit() and (not high or high.isdigit()), f"invalid number list {part!r}")
        start, stop = int(low), int(high or low)
        _check(first <= start <= stop <= last, f"{part!r} is outside {first}-{last}")
        numbers.extend(range(start, stop + 1))
    _check(numbers and len(set(numbers)) == len(numbers), "enter at least one number, each only once")
    return numbers


def parse_selection(text, count):
    """Parse a one-based cycle list into zero-based frame indices."""
    return [number - 1 for number in parse_ranges(text, 1, count)]
