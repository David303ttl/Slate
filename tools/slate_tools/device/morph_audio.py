# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Morph amount of a MORPH-modulated capture located on the spectral path of static captures from A to B."""

import cmath
import math

from slate_tools.common.files import sha256_file
from slate_tools.device.reaper_capture import stereo_pcm
from slate_tools.waveform.reference import fft

FRAME_SAMPLES = 1024
HOP_SAMPLES = 512
BAND_COUNT = 24
BAND_LOW_HZ = 80.0
BAND_HIGH_HZ = 16000.0
ENERGY_FLOOR = 1.0e-12
DECIBELS_PER_DECADE = 10.0
VOICED_DBFS = -60.0
MINIMUM_VOICED_FRACTION = 0.9
MINIMUM_AXIS_DB = 6.0
ONSET_ENVELOPE_SAMPLES = 64
ONSET_RISE_DB = 12.0
ONSET_REFRACTORY_FRACTION = 0.6
PATH_SEARCH_STEPS = 200
REACH_PERCENTILES = (0.05, 0.95)
REACH_A_MAXIMUM = 0.1
REACH_B_MINIMUM = 0.9
RATE_TOLERANCE = 0.1
RATE_SCAN_MINIMUM_HZ = 0.2
RATE_SCAN_STEP_HZ = 0.01
RATE_SCAN_NYQUIST_FRACTION = 0.9
TRIANGLE_SLOPE_PER_CYCLE = 4.0
STEP_SLOPE_FACTOR = 2.0
STEP_MARGIN = 0.15
PEAK_MARGIN_DB = 1.0
CLIP_LEVEL = 0.999
CLICK_PERCENTILE = 0.9999
CLICK_RATIO = 1.35


def _hann(size):
    return [0.5 - 0.5 * math.cos(2.0 * math.pi * index / size) for index in range(size)]


def _band_of_bins(rate):
    ratio = BAND_HIGH_HZ / BAND_LOW_HZ
    bands = []
    for index in range(FRAME_SAMPLES // 2):
        frequency = index * rate / FRAME_SAMPLES
        if BAND_LOW_HZ <= frequency < BAND_HIGH_HZ:
            bands.append(min(BAND_COUNT - 1, int(BAND_COUNT * math.log(frequency / BAND_LOW_HZ) / math.log(ratio))))
        else:
            bands.append(None)
    return bands


def read_mono(path, window_seconds):
    samples, scale, rate, frames, channels = stereo_pcm(path)
    first, last = (round(seconds * rate) for seconds in window_seconds)
    if not 0 <= first < last <= frames:
        raise ValueError(f"score window is outside the capture {path}")
    return [samples[index * channels] / scale for index in range(first, last)], rate


def _level_db(chunk):
    return DECIBELS_PER_DECADE * math.log10(sum(value * value for value in chunk) / len(chunk) + ENERGY_FLOOR)


def onsets(signal, interval_samples):
    """Starts of retriggered hits: envelope rises above the preceding envelope by ONSET_RISE_DB."""
    envelope = [_level_db(signal[start:start + ONSET_ENVELOPE_SAMPLES])
                for start in range(0, len(signal) - ONSET_ENVELOPE_SAMPLES + 1, ONSET_ENVELOPE_SAMPLES)]
    refractory = ONSET_REFRACTORY_FRACTION * interval_samples / ONSET_ENVELOPE_SAMPLES
    found, last = [], -refractory
    for index in range(1, len(envelope)):
        if envelope[index] - envelope[index - 1] >= ONSET_RISE_DB and index - last >= refractory:
            found.append(index * ONSET_ENVELOPE_SAMPLES)
            last = index
    return found


def band_frames(signal, rate, starts=None):
    """Band levels in dB and level in dBFS of frames at starts, or of every hop."""
    window, bands = _hann(FRAME_SAMPLES), _band_of_bins(rate)
    if starts is None:
        starts = range(0, len(signal) - FRAME_SAMPLES + 1, HOP_SAMPLES)
    frames = []
    for start in starts:
        chunk = signal[start:start + FRAME_SAMPLES]
        if len(chunk) < FRAME_SAMPLES:
            continue
        spectrum = fft([value * weight for value, weight in zip(chunk, window)])
        energy = [0.0] * BAND_COUNT
        for value, band in zip(spectrum, bands):
            if band is not None:
                energy[band] += abs(value) ** 2
        frames.append(([DECIBELS_PER_DECADE * math.log10(level + ENERGY_FLOOR) for level in energy],
                       _level_db(chunk)))
    return frames


def _mean(vectors):
    return [sum(column) / len(vectors) for column in zip(*vectors)]


def _distance(left, right):
    return math.sqrt(sum((a - b) ** 2 for a, b in zip(left, right)))


def _percentile(values, fraction):
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(fraction * len(ordered)))]


def path_points(references):
    """Mean voiced feature of each static capture, ordered from A to B."""
    return [_mean([vector for vector, level in frames if level > VOICED_DBFS]) for frames in references]


def locate(path, vector):
    """Morph amount of the nearest point on the piecewise-linear path."""
    best = (math.inf, 0.0)
    segments = len(path) - 1
    for step in range(PATH_SEARCH_STEPS + 1):
        amount = step / PATH_SEARCH_STEPS
        segment = min(segments - 1, int(amount * segments))
        local = amount * segments - segment
        point = [a + local * (b - a) for a, b in zip(path[segment], path[segment + 1])]
        distance = _distance(point, vector)
        if distance < best[0]:
            best = (distance, amount)
    return best[1]


def dominant_rate(positions, frame_rate):
    centre = sum(positions) / len(positions)
    best, best_magnitude = 0.0, -1.0
    frequency = RATE_SCAN_MINIMUM_HZ
    while frequency < RATE_SCAN_NYQUIST_FRACTION * frame_rate / 2.0:
        turn = -2j * math.pi * frequency / frame_rate
        magnitude = abs(sum((value - centre) * cmath.exp(turn * index) for index, value in enumerate(positions)))
        if magnitude > best_magnitude:
            best, best_magnitude = frequency, magnitude
        frequency += RATE_SCAN_STEP_HZ
    return best


def _signal_checks(signal):
    peak = max(abs(value) for value in signal)
    steps = sorted(abs(right - left) for left, right in zip(signal, signal[1:]))
    return {"peak_dbfs": 20.0 * math.log10(peak + ENERGY_FLOOR),
            "clipped_samples": sum(abs(value) >= CLIP_LEVEL for value in signal),
            "click_step": steps[min(len(steps) - 1, int(CLICK_PERCENTILE * len(steps)))]}


def score_signals(references, modulated, rate, lfo_hz, check_steps, hit_interval_seconds=None):
    """references are static captures from A to B; with hit_interval_seconds, one frame per detected hit."""
    if hit_interval_seconds is None:
        def frames_of(signal):
            return band_frames(signal, rate)
        frame_rate = rate / HOP_SAMPLES
    else:
        interval = hit_interval_seconds * rate

        def frames_of(signal):
            return band_frames(signal, rate, onsets(signal, interval))
        frame_rate = 1.0 / hit_interval_seconds
    path = path_points([frames_of(signal) for signal in references])
    axis_db = _distance(path[0], path[-1])
    frames = frames_of(modulated)
    voiced = [vector for vector, level in frames if level > VOICED_DBFS]
    positions = [locate(path, vector) for vector in voiced]
    low, high = (_percentile(positions, fraction) for fraction in REACH_PERCENTILES)
    rate_hz = dominant_rate(positions, frame_rate)
    largest_step = max(abs(right - left) for left, right in zip(positions, positions[1:]))
    step_limit = STEP_SLOPE_FACTOR * TRIANGLE_SLOPE_PER_CYCLE * lfo_hz / frame_rate + STEP_MARGIN
    signals = {"modulated": _signal_checks(modulated)}
    reference_checks = [_signal_checks(signal) for signal in references]
    reference_peak = max(item["peak_dbfs"] for item in reference_checks)
    reference_click = max(item["click_step"] for item in reference_checks)
    checks = {
        "voiced": len(voiced) >= MINIMUM_VOICED_FRACTION * max(1, len(frames)),
        "axis": axis_db >= MINIMUM_AXIS_DB,
        "reaches_a": low <= REACH_A_MAXIMUM,
        "reaches_b": high >= REACH_B_MINIMUM,
        "rate": abs(rate_hz - lfo_hz) <= RATE_TOLERANCE * lfo_hz,
        "steps": not check_steps or largest_step <= step_limit,
        "no_clipping": signals["modulated"]["clipped_samples"] == 0,
        "peak": signals["modulated"]["peak_dbfs"] <= reference_peak + PEAK_MARGIN_DB,
        "clicks": signals["modulated"]["click_step"] <= CLICK_RATIO * reference_click,
    }
    return {"axis_db": axis_db, "frames": len(frames),
            "position_low": low, "position_high": high, "rate_hz": rate_hz, "largest_step": largest_step,
            "step_limit": step_limit if check_steps else None, "reference_peak_dbfs": reference_peak,
            "reference_click_step": reference_click, "signals": signals, "checks": checks,
            "positions": [round(value, 4) for value in positions], "passed": all(checks.values())}


def score_captures(references, modulated, window_seconds, lfo_hz, check_steps, hit_interval_seconds=None):
    """Score the modulated WAV against static WAVs ordered from A to B."""
    signals, rate = [], None
    for path in (*references, modulated):
        signal, rate = read_mono(path, window_seconds)
        signals.append(signal)
    scored = score_signals(signals[:-1], signals[-1], rate, lfo_hz, check_steps, hit_interval_seconds)
    scored["captures"] = [{"path": str(path), "sha256": sha256_file(path)} for path in (*references, modulated)]
    return scored
