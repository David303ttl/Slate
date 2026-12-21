# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Mip row synthesis: adaptive harmonic pruning and tapered per-row cycles from conditioned base cycles."""

from functools import lru_cache
import math
import struct

from slate_tools.generation.wavetable_format import FORMAT, PCM_BYTES, bank_rows, stored_samples
from slate_tools.images.wavetable_twiddles import COSINES, SINES, TWIDDLE_POINTS

SIGNIFICANT_HARMONIC_FRACTION = 0.001
ROOT_CACHE_ENTRIES = 4
MIN_PERIOD_SAMPLES = 2
TAPER_KNEE_NUMERATOR, TAPER_KNEE_DENOMINATOR = 4, 5
PCM_MAX = (1 << (8 * PCM_BYTES - 1)) - 1
MORPH_FRAMES = FORMAT["morph"]["frames"]
MORPH_SAMPLES = FORMAT["morph"]["cycle_samples"]
SINGLE_SAMPLES = FORMAT["single"]["cycle_samples"]
ROWS = bank_rows()
LEVELS = len(ROWS)
FORWARD_TWIDDLES = tuple(complex(c, -s) for c, s in zip(COSINES, SINES))


def legal_start(cycle_samples):
    """Richest row index a base cycle length can supply."""
    return min(index for index, row in enumerate(ROWS) if row[1] <= cycle_samples)


def _reverse(index, bits):
    return int(format(index, f"0{bits}b")[::-1], 2) if bits else 0


@lru_cache(maxsize=ROOT_CACHE_ENTRIES)
def _roots(size):
    return tuple(complex(math.cos(math.tau * k / size), -math.sin(math.tau * k / size))
                 for k in range(size))


def fft(values):
    """Unnormalized forward transform: radix-2 decimation in time, bit-reversed input, ascending stages."""
    size = len(values)
    bits = size.bit_length() - 1
    data = [complex(values[_reverse(index, bits)]) for index in range(size)]
    length = 2
    while length <= size:
        roots = FORWARD_TWIDDLES if length <= TWIDDLE_POINTS else _roots(length)
        stride = max(1, TWIDDLE_POINTS // length)
        half = length // 2
        for start in range(0, size, length):
            for index in range(half):
                lower, upper = data[start + index], data[start + index + half] * roots[index * stride]
                data[start + index], data[start + index + half] = lower + upper, lower - upper
        length *= 2
    return data


def significant_harmonic(spectra):
    """Largest positive bin at or above 0.001 of its frame's largest positive bin, across frames; 0 if silent."""
    largest = 0
    for spectrum in spectra:
        magnitudes = [abs(value) for value in spectrum[1:len(spectrum) // 2]]
        peak = max(magnitudes)
        if peak:
            largest = max([largest] + [k for k, magnitude in enumerate(magnitudes, 1)
                                       if magnitude >= SIGNIFICANT_HARMONIC_FRACTION * peak])
    return largest


def _taper(harmonic, harmonics):
    knee = max(1, harmonics * TAPER_KNEE_NUMERATOR // TAPER_KNEE_DENOMINATOR)
    if harmonic <= knee:
        return 1.0
    return (1 + math.cos(math.pi * (harmonic - knee) / (harmonics + 1 - knee))) / 2


def _synthesize(spectrum, samples, harmonics, *, taper=True):
    """Real cycle of harmonics 1..H at p = j / samples from the forward-normalized spectrum."""
    half = [0j] * samples
    for k in range(1, harmonics + 1):
        half[k] = (spectrum[k] * _taper(k, harmonics) if taper else spectrum[k]).conjugate()
        half[samples - k] = half[k].conjugate()
    return [value.real for value in fft(half)]


def _round_away(value):
    return int(math.copysign(math.floor(abs(value) + 0.5), value))


def _project(frame, size):
    """Project one period onto the destination passband without padding or repeating an endpoint."""
    n = len(frame)
    if n < MIN_PERIOD_SAMPLES or not all(map(math.isfinite, frame)):
        raise ValueError("Each wave needs at least two finite samples.")
    bins = [0j] * size
    limit = min(n // 2, size // 2 - 1)
    mean = math.fsum(frame) / n
    centered = [v - mean for v in frame]
    peak = max(map(abs, centered))
    if not peak or min(frame) == max(frame):
        return bins, 0.0
    if n & (n - 1):
        # Only the retained Fourier coefficients are needed for arbitrary periods.
        roots = _roots(n)
        for k in range(1, limit + 1):
            bins[k] = sum(v * roots[j * k % n] for j, v in enumerate(centered)) / n
    else:
        transformed = fft(centered)
        for k in range(1, limit + 1):
            bins[k] = transformed[k] / n
    if n < size and n % 2 == 0:
        # Split the unpaired source Nyquist coefficient between conjugate bins.
        bins[limit] = complex(bins[limit].real / 2)
    # Never normalize numerical residue from an entirely rejected band into audible noise.
    floor = math.ulp(peak) * n
    for k in range(1, limit + 1):
        if abs(bins[k]) <= floor:
            bins[k] = 0j
    return bins, peak


def _sweep(spectra):
    intervals = MORPH_FRAMES - 1
    for index in range(MORPH_FRAMES):
        left, fraction = divmod(index * (len(spectra) - 1), intervals)
        right = left + bool(fraction)
        yield [(a * (intervals - fraction) + b * fraction) / intervals
               for a, b in zip(spectra[left], spectra[right])]


def periodic_cycle(frame, size):
    """Evaluate the band-limited periodic interpolant at j / size, 0 <= j < size."""
    bins, _ = _project(frame, size)
    if not size & (size - 1):
        return _synthesize(bins, size, size // 2 - 1, taper=False)
    roots = _roots(size)
    harmonics = [(k, 2 * value.conjugate()) for k, value in enumerate(bins) if value]
    return [sum((value * roots[k * j % size]).real for k, value in harmonics) for j in range(size)]


def single_pcm(rows_pcm, start, frames, index):
    """Gather one zero-based cycle from each stored pitch row without changing its gain."""
    if not 0 <= start < LEVELS or not 0 <= index < frames or (
            len(rows_pcm) != frames * stored_samples(start) * PCM_BYTES):
        raise ValueError("invalid cycle selection or row extent")
    result = bytearray()
    offset = 0
    for _, samples, _ in ROWS[start:]:
        stride = samples * PCM_BYTES
        begin = offset + index * stride
        result.extend(rows_pcm[begin:begin + stride])
        offset += frames * stride
    return bytes(result)


def mip_rows(frames, size, *, retained_power=None):
    """Band-limit at the source rate, blend in phase and quantize only the final rows."""
    if not frames or size not in (SINGLE_SAMPLES, MORPH_SAMPLES):
        raise ValueError("Invalid bank source geometry")
    peak = max((max(map(abs, frame), default=0) for frame in frames), default=0)
    # A common binary exponent keeps very loud or subnormal float WAVs in range.
    exponent = math.frexp(peak)[1]
    spectra = []
    source_peak = 0.0
    for frame in frames:
        scaled = [math.ldexp(v, -exponent) for v in frame]
        bins, amplitude = _project(scaled, size)
        if retained_power is not None:
            mean = math.fsum(scaled) / len(scaled)
            power = math.fsum((v - mean) ** 2 for v in scaled) / len(scaled)
            kept = 2 * math.fsum(abs(v) ** 2 for v in bins)
            if len(frame) < size and len(frame) % 2 == 0:
                kept += 2 * abs(bins[len(frame) // 2]) ** 2
            retained_power.append(kept / power if amplitude and power else None)
        spectra.append(bins)
        source_peak = max(source_peak, amplitude)
    if size == MORPH_SAMPLES:
        spectra = list(_sweep(spectra))
    base_peak = max(abs(value) for bins in spectra
                    for value in _synthesize(bins, size, size // 2 - 1, taper=False))
    significant = significant_harmonic(spectra)
    start = max(index for index in range(legal_start(size), LEVELS) if ROWS[index][2] >= significant)
    rows = [[_synthesize(spectrum, ROWS[index][1], ROWS[index][2]) for spectrum in spectra]
            for index in range(start, LEVELS)]
    peak = max(abs(value) for level in rows for frame in level for value in frame)
    gain = PCM_MAX / max(source_peak, base_peak, peak) if peak else 0.0
    return start, b"".join(struct.pack(f"<{len(frame)}h", *(_round_away(gain * value) for value in frame))
                           for level in rows for frame in level)
