# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Scorers for coherent oscillator signals and sample-wise comparisons."""

import cmath
from collections import Counter
from dataclasses import dataclass
import math

from slate_tools.waveform.reference import GRID_POINTS, NATIVE_RATE_HZ, PHASE_PERIOD, fft

ACID_PEAK_LIMIT = 1.5
ACID_MEAN_LIMIT = 0.001
ACID_FUNDAMENTAL_DB_LIMIT = 1.0
ACID_CROSSING_LIMIT_CYCLES = 0.02
RESIDUAL_REDUCTION_DB_MINIMUM = 40.0
PCM_CODE_TOLERANCE = 2.0
SINE_ERROR_LIMIT = 5.0e-6


@dataclass(frozen=True)
class CycleScore:
    mean: float
    peak: float
    fundamental: float
    crossing: float
    residual: float


def coherent_bin(frequency_hz, frames=GRID_POINTS):
    """Nearest whole number of cycles over the capture."""
    return round(frequency_hz * frames / NATIVE_RATE_HZ)


def coherent_increment(bin_index, frames=GRID_POINTS):
    return bin_index * (PHASE_PERIOD // frames)


def coherent_phase_words(bin_index, frames=GRID_POINTS):
    """Unsigned phase word of each frame for an exactly periodic capture."""
    return [frame * coherent_increment(bin_index, frames) % PHASE_PERIOD for frame in range(frames)]


def coherent_signal(cycle, bin_index):
    """Capture of a grid cycle played at an exact whole number of cycles per capture."""
    return [cycle[frame * bin_index % len(cycle)] for frame in range(len(cycle))]


def _circular_median(phases):
    first = phases[0]
    offsets = sorted((phase - first + 0.5) % 1 - 0.5 for phase in phases)
    return (first + offsets[len(offsets) // 2]) % 1


def phase_error(first, second):
    return abs((first - second + 0.5) % 1 - 0.5)


def _rising_midpoint(signal, bin_index):
    """Median cycle phase where the signal crosses the midpoint of its extremes upward."""
    frames = len(signal)
    level = (max(signal) + min(signal)) / 2
    phases = []
    for index, current in enumerate(signal):
        following = signal[(index + 1) % frames]
        if current < level <= following:
            phases.append((index + (level - current) / (following - current)) * bin_index / frames % 1)
    return _circular_median(phases) if phases else math.nan


def score_cycle(signal, bin_index):
    """Mean, peak, fundamental amplitude, rising midpoint and power outside the harmonic bins."""
    frames = len(signal)
    spectrum = fft(signal)
    nyquist = frames // 2
    residual = sum((1 if k == nyquist else 2) * abs(spectrum[k]) ** 2
                   for k in range(1, nyquist + 1) if k % bin_index) / frames ** 2
    return CycleScore(spectrum[0].real / frames, max(abs(sample) for sample in signal),
                      2 * abs(spectrum[bin_index]) / frames, _rising_midpoint(signal, bin_index), residual)


def decibels(ratio):
    return 20 * math.log10(ratio)


def residual_reduction_db(candidate, comparator):
    """Residual power reduction against a comparator scaled to the candidate's fundamental."""
    scale = candidate.fundamental / comparator.fundamental
    return 10 * math.log10(scale * scale * comparator.residual / candidate.residual)


def acid_failures(candidate, reference):
    """Anchor criteria that the candidate cycle misses against the filtered reference cycle."""
    failures = []
    if candidate.peak > ACID_PEAK_LIMIT:
        failures.append("peak")
    if abs(candidate.mean) > ACID_MEAN_LIMIT:
        failures.append("mean")
    if abs(decibels(candidate.fundamental / reference.fundamental)) > ACID_FUNDAMENTAL_DB_LIMIT:
        failures.append("fundamental")
    if not phase_error(candidate.crossing, reference.crossing) <= ACID_CROSSING_LIMIT_CYCLES:
        failures.append("crossing")
    return failures


def carrier_drift(phase_words, nominal_increment):
    """Relative error of the long-run signed phase advance against the nominal increment."""
    advance = sum((word - previous + (1 << 31)) % (1 << 32) - (1 << 31)
                  for previous, word in zip(phase_words, phase_words[1:]))
    return advance / ((len(phase_words) - 1) * nominal_increment) - 1


@dataclass(frozen=True)
class WindowScore:
    mean: float
    peak: float
    fundamental: float
    phase: float


def cycle_windows(increments, cycles):
    """Frame spans each covering whole accumulated cycles of the phase trajectory."""
    spans, start, phase = [], 0, 0
    for index, increment in enumerate(increments, 1):
        phase += increment
        if phase >= cycles * PHASE_PERIOD:
            spans.append((start, index))
            start, phase = index, 0
    return spans


def window_scores(signal, increments, spans, phase_word=0):
    """Mean, peak, fundamental amplitude and phase per span, demodulated at the exact accumulated phase."""
    words = []
    for increment in increments:
        words.append(phase_word)
        phase_word = (phase_word + increment) % PHASE_PERIOD
    scores = []
    for start, end in spans:
        frames = end - start
        carrier = sum(signal[n] * cmath.exp(-2j * math.pi * words[n] / PHASE_PERIOD) for n in range(start, end))
        scores.append(WindowScore(sum(signal[start:end]) / frames, max(abs(x) for x in signal[start:end]),
                                  2 * abs(carrier) / frames, cmath.phase(carrier) / (2 * math.pi) % 1))
    return scores


def slide_failures(candidate, reference):
    """Count of windows missing each anchor criterion; mean and phase are differences from the reference."""
    failures = Counter()
    for score, target in zip(candidate, reference, strict=True):
        failures["peak"] += score.peak > ACID_PEAK_LIMIT
        failures["mean"] += abs(score.mean - target.mean) > ACID_MEAN_LIMIT
        failures["fundamental"] += abs(decibels(score.fundamental / target.fundamental)) > ACID_FUNDAMENTAL_DB_LIMIT
        failures["phase"] += not phase_error(score.phase, target.phase) <= ACID_CROSSING_LIMIT_CYCLES
    return {name: count for name, count in failures.items() if count}


def max_abs_error(candidate, reference):
    return max(abs(a - b) for a, b in zip(candidate, reference, strict=True))
