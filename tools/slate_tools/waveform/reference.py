# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Binary64 oscillator references derived from the waveform specifications.

Constants restate the specifications and do not read production definitions or generated sources.
"""

from dataclasses import dataclass
from functools import lru_cache
from bisect import bisect_left
import cmath
import math
from operator import add, mul, sub

CORE_CLOCK_HZ = 168_000_000
FRAME_CYCLES = 3997
NATIVE_RATE_HZ = CORE_CLOCK_HZ / FRAME_CYCLES  # one native frame per 3,997 core cycles
PHASE_PERIOD = 1 << 32
INCREMENT_LIMIT_PERCENT = 45
INCREMENT_LIMIT = PHASE_PERIOD * INCREMENT_LIMIT_PERCENT // 100
SIGNED_INCREMENT_BOUND = (1 << 31) - 1
PCM_UNIT_CODES = 32767
FADE_FRAMES = 32
GRID_POINTS = 65_536
LEVEL_UP_NUMERATOR, LEVEL_UP_DENOMINATOR = 7, 8
LEVEL_DOWN_NUMERATOR, LEVEL_DOWN_DENOMINATOR = 3, 4
TAPER_KNEE_NUMERATOR, TAPER_KNEE_DENOMINATOR = 4, 5
SIGNIFICANT_HARMONIC_FRACTION = 0.001
BUILTIN_LIMIT_ROW = 17
BUILTIN_ROW_LENGTHS = (1024,) * 2 + (512,) * 2 + (256,) * 4 + (128,) * 4 + (64,) * 6


@dataclass(frozen=True)
class Row:
    upper: int
    length: int
    harmonics: int


def _ceiling(length, upper):
    return min(length // 2 - 1, SIGNED_INCREMENT_BOUND // upper)


def _builtin_row(index, length):
    upper = math.isqrt(1 << (44 + index)) if index < BUILTIN_LIMIT_ROW else INCREMENT_LIMIT
    return Row(upper, length, _ceiling(length, upper))


BUILTIN_ROWS = tuple(_builtin_row(index, length) for index, length in enumerate(BUILTIN_ROW_LENGTHS))
BANK_ROWS = (Row(1 << 24, 256, 127), Row(1 << 25, 128, 63), Row(1 << 26, 64, 31), Row(1 << 27, 64, 15),
             Row(1 << 28, 64, 7), Row(1 << 29, 32, 3), Row(INCREMENT_LIMIT, 32, 1))
BANK_FIRST_ROW = {256: 0, 128: 1}
ACID_ANCHORS = ((10.0, -0.4, 1.25), (85.0, 0.0, 12.5), (1000.0, 0.5, 25.0))  # hertz, threshold, reciprocal width


def increment_for_hz(frequency_hz):
    return round(frequency_hz / NATIVE_RATE_HZ * PHASE_PERIOD)


def hz_for_increment(increment):
    return increment / PHASE_PERIOD * NATIVE_RATE_HZ


def select_row(rows, magnitude):
    """First row whose inclusive upper bound covers the magnitude; the last row above the clamp."""
    return next((index for index, row in enumerate(rows) if magnitude <= row.upper), len(rows) - 1)


def coalesce(rows):
    """Merge adjacent rows with identical geometry and coefficients into one physical row."""
    merged = []
    for row in rows:
        if merged and (merged[-1].length, merged[-1].harmonics) == (row.length, row.harmonics):
            merged[-1] = row
        else:
            merged.append(row)
    return tuple(merged)


def crosses_up(magnitude, upper):
    return magnitude * LEVEL_UP_DENOMINATOR >= upper * LEVEL_UP_NUMERATOR


def below_down(magnitude, upper):
    return magnitude * LEVEL_DOWN_DENOMINATOR < upper * LEVEL_DOWN_NUMERATOR


class LevelSelector:
    """Row and fade state across decision intervals.

    A decision applies at the interval start with the maximum nominal increment magnitude. A row
    transition begins at 7/8 of the current bound, or below 3/4 of the bound of the richest row that
    qualifies; an unsafe row is dropped at once, and a fade of FADE_FRAMES frames is never reversed."""

    def __init__(self, rows, magnitude):
        self.rows = rows
        self.current = select_row(rows, magnitude)
        self.retiring = None
        self.progress = 0

    def _safe(self, row, magnitude):
        return magnitude <= self.rows[row].upper

    def decide(self, magnitude):
        rows, current = self.rows, self.current
        if not self._safe(current, magnitude):
            self.current, self.retiring = select_row(rows, magnitude), None
        elif self.retiring is not None:
            if not self._safe(self.retiring, magnitude):
                self.retiring = None
        elif current + 1 < len(rows) and crosses_up(magnitude, rows[current].upper):
            self.current, self.retiring, self.progress = current + 1, current, 0
        else:
            richer = [row for row in range(current) if below_down(magnitude, rows[row].upper)]
            if richer:
                self.current, self.retiring, self.progress = richer[0], current, 0

    def advance(self, frames):
        """(retiring row or None, current row, target weight) for each of the next frames."""
        states = []
        for _ in range(frames):
            if self.retiring is None:
                states.append((None, self.current, 1.0))
                continue
            states.append((self.retiring, self.current, self.progress / (FADE_FRAMES - 1)))
            self.progress += 1
            if self.progress == FADE_FRAMES:
                self.retiring = None
        return states


def round_away(value):
    return int(math.copysign(math.floor(abs(value) + 0.5), value))


@lru_cache(maxsize=None)
def _roots(size):
    return tuple(cmath.exp(2j * math.pi * k / size) for k in range(size))


def dft(samples):
    """Definitional forward transform divided by the length."""
    size = len(samples)
    roots = _roots(size)
    return [sum(sample * roots[-k * index % size] for index, sample in enumerate(samples)) / size
            for k in range(size)]


@lru_cache(maxsize=None)
def _twiddles(size):
    return tuple(cmath.exp(-2j * math.pi * k / size) for k in range(size // 2))


def fft(samples):
    """Unnormalized forward transform of a power-of-two length by recursive even/odd splitting."""
    size = len(samples)
    if size == 1:
        return [complex(samples[0])]
    if size == 4:
        a, b, c, d = samples
        even, odd, difference, turned = a + c, b + d, a - c, -1j * (b - d)
        return [even + odd, difference + turned, even - odd, difference - turned]
    even, odd = fft(samples[0::2]), fft(samples[1::2])
    rotated = list(map(mul, _twiddles(size), odd))
    return [*map(add, even, rotated), *map(sub, even, rotated)]


def inverse_fft(spectrum):
    return [value.conjugate().real / len(spectrum) for value in fft([value.conjugate() for value in spectrum])]


def spectrum_of(samples):
    """Length-normalized spectrum of a power-of-two cycle."""
    return [value / len(samples) for value in fft(samples)]


def synthesize(harmonics, samples):
    """Real zero-mean cycle of harmonics 1..H from length-normalized bins."""
    bins = [0j] * samples
    for k, value in enumerate(harmonics, 1):
        bins[k], bins[samples - k] = value * samples, value.conjugate() * samples
    return inverse_fft(bins)


def read_cycle(cycle, phase_word):
    """Cyclic linear interpolation of one stored cycle at an unsigned 32-bit phase word."""
    position = phase_word * len(cycle) / PHASE_PERIOD
    index = int(position)
    fraction = position - index
    return cycle[index] * (1 - fraction) + cycle[(index + 1) % len(cycle)] * fraction


def fade_weights(frames=FADE_FRAMES):
    return [frame / (frames - 1) for frame in range(frames)]


def blend_reference(retiring, target, phase_words, weights):
    """Phase-aligned blend of two exact lookups with the target weight per frame."""
    return [read_cycle(retiring, word) * (1 - weight) + read_cycle(target, word) * weight
            for word, weight in zip(phase_words, weights)]


def ideal_saw(phase):
    return 2 * phase - 1


def ideal_pulse(phase, duty):
    """Positive-first pulse: delayed saw minus current saw."""
    return ideal_saw((phase - duty) % 1) - ideal_saw(phase)


def saw_amplitude(harmonic, harmonics):
    """Fourier sine amplitude of the rising saw 2p-1 under the Fejér kernel through the ceiling."""
    return -2 / (math.pi * harmonic) * (1 - harmonic / (harmonics + 1))


def filtered_saw(phase, harmonics):
    return sum(saw_amplitude(k, harmonics) * math.sin(2 * math.pi * k * phase) for k in range(1, harmonics + 1))


def filtered_pulse(phase, duty, harmonics):
    return filtered_saw((phase - duty) % 1, harmonics) - filtered_saw(phase, harmonics)


def saw_codes(row):
    """Stored PCM16 cycle of one built-in saw row."""
    return [round_away(PCM_UNIT_CODES * filtered_saw(index / row.length, row.harmonics))
            for index in range(row.length)]


def acid_shape(frequency_hz):
    """Threshold and reciprocal transition width, smoothstep-interpolated between anchors with endpoint holds."""
    (first_hz, first_threshold, first_width), (second_hz, second_threshold, second_width) = (
        ACID_ANCHORS[:2] if frequency_hz <= ACID_ANCHORS[1][0] else ACID_ANCHORS[1:])
    position = _smoothstep((frequency_hz - first_hz) / (second_hz - first_hz))
    return (first_threshold + (second_threshold - first_threshold) * position,
            first_width + (second_width - first_width) * position)


def _smoothstep(value):
    unit = min(max(value, 0.0), 1.0)
    return unit * unit * (3 - 2 * unit)


def acid_square(saw, threshold, width):
    return 2 * _smoothstep(0.5 + (saw - threshold) * width) - 1 + threshold


def acid_render(increments, phase_word=0):
    """Unfiltered shaped ramp with the shape taken at each frame's attained pitch."""
    samples = []
    for increment in increments:
        threshold, width = acid_shape(hz_for_increment(increment))
        samples.append(acid_square(ideal_saw(phase_word / PHASE_PERIOD), threshold, width))
        phase_word = (phase_word + increment) % PHASE_PERIOD
    return samples


@lru_cache(maxsize=None)
def acid_cycle(frequency_hz, harmonics, points=GRID_POINTS):
    """Shaped cycle on a periodic grid, mean removed and Fejér-filtered through the harmonic ceiling."""
    threshold, width = acid_shape(frequency_hz)
    spectrum = fft([acid_square(ideal_saw(index / points), threshold, width) for index in range(points)])
    kept = [0j] * points
    for k in range(1, harmonics + 1):
        kept[k] = spectrum[k] * (1 - k / (harmonics + 1))
        kept[points - k] = kept[k].conjugate()
    return tuple(inverse_fft(kept))


def acid_knots():
    """Anchors and the semitone pitches 85 * 2^(j/12) strictly between them."""
    inner = [85.0 * 2 ** (j / 12) for j in range(-48, 48)]
    return [ACID_ANCHORS[0][0]] + [hz for hz in inner if ACID_ANCHORS[0][0] < hz < ACID_ANCHORS[2][0]]         + [ACID_ANCHORS[2][0]]


def acid_slide_reference(increments, phase_word=0, points=8192):
    """Filtered shaped cycle at each frame's attained pitch: adjacent semitone-knot cycles blended in
    log pitch through the row ceiling of the frame's increment, read at the accumulated phase."""
    knots = acid_knots()
    uppers = [row.upper for row in BUILTIN_ROWS]
    samples = []
    for increment in increments:
        harmonics = BUILTIN_ROWS[min(bisect_left(uppers, increment), len(uppers) - 1)].harmonics
        frequency = hz_for_increment(increment)
        upper = min(max(bisect_left(knots, frequency), 1), len(knots) - 1)
        weight = min(max(math.log(frequency / knots[upper - 1]) / math.log(knots[upper] / knots[upper - 1]), 0.0), 1.0)
        lower, higher = (acid_cycle(knots[index], harmonics, points) for index in (upper - 1, upper))
        samples.append(read_cycle(lower, phase_word) * (1 - weight) + read_cycle(higher, phase_word) * weight)
        phase_word = (phase_word + increment) % PHASE_PERIOD
    return samples


def sweep_increments(start_hz, end_hz, frames):
    """Geometric pitch sweep, one increment per native frame."""
    ratio = (end_hz / start_hz) ** (1 / (frames - 1))
    return [increment_for_hz(start_hz * ratio ** frame) for frame in range(frames)]


def bank_levels(frames, base_samples):
    """Rows stored for one bank of conditioned base cycles, from the darkest row holding every significant harmonic."""
    significant = 0
    for spectrum in map(spectrum_of, frames):
        magnitudes = [abs(spectrum[k]) for k in range(1, base_samples // 2)]
        peak = max(magnitudes)
        if peak:
            significant = max([significant] + [k for k, m in enumerate(magnitudes, 1)
                                               if m >= SIGNIFICANT_HARMONIC_FRACTION * peak])
    first = max(index for index in range(BANK_FIRST_ROW[base_samples], len(BANK_ROWS))
                if BANK_ROWS[index].harmonics >= significant)
    return range(first, len(BANK_ROWS))


def _taper(harmonic, harmonics):
    knee = max(1, harmonics * TAPER_KNEE_NUMERATOR // TAPER_KNEE_DENOMINATOR)
    if harmonic <= knee:
        return 1.0
    return (1 + math.cos(math.pi * (harmonic - knee) / (harmonics + 1 - knee))) / 2


def bank_rows(frames, base_samples):
    """Stored PCM16 codes per row index for conditioned base cycles under one common gain.

    The conditioned cycles have no mean, so the synthesis omits the DC bin."""
    spectra = [spectrum_of(frame) for frame in frames]
    rows = {}
    for index in bank_levels(frames, base_samples):
        row = BANK_ROWS[index]
        taper = [_taper(k, row.harmonics) for k in range(row.harmonics + 1)]
        rows[index] = [synthesize([spectrum[k] * taper[k] for k in range(1, row.harmonics + 1)], row.length)
                       for spectrum in spectra]
    peak = max(abs(sample) for frames_ in rows.values() for frame in frames_ for sample in frame)
    gain = PCM_UNIT_CODES / peak if peak > PCM_UNIT_CODES else 1.0
    return {index: [[round_away(gain * sample) for sample in frame] for frame in frames_]
            for index, frames_ in rows.items()}
