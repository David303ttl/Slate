# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Morph-path scorer checks on synthetic low-pass saw captures."""

import math

from slate_tools.device.morph_audio import score_signals

RATE_HZ = 48000
SECONDS = 2.5
FUNDAMENTAL_HZ = 110.0
HARMONICS = 24
CUTOFF_A_HZ = 300.0
CUTOFF_B_HZ = 3000.0
LEVEL = 0.3
PATH_AMOUNTS = (0.0, 0.25, 0.5, 0.75, 1.0)
SLOW_LFO_HZ = 1.0
FAST_LFO_HZ = 8.0
CAPPED_AMOUNT = 0.6
WRONG_RATE_FACTOR = 2.0
HOLD_SECONDS = 0.25
CLIPPING_GAIN = 4.0
HIT_INTERVAL_SECONDS = 0.125
HIT_DECAY_SECONDS = 0.03


def _triangle(time_seconds, lfo_hz):
    phase = (time_seconds * lfo_hz) % 1.0
    return 4.0 * phase - 1.0 if phase < 0.5 else 3.0 - 4.0 * phase


def _render(amount, hits=False):
    """Low-pass saw whose log cutoff follows amount(t) from A (0) to B (1), held or as decaying hits."""
    samples = []
    for index in range(int(SECONDS * RATE_HZ)):
        time_seconds = index / RATE_HZ
        cutoff = CUTOFF_A_HZ * (CUTOFF_B_HZ / CUTOFF_A_HZ) ** amount(time_seconds)
        value = 0.0
        for harmonic in range(1, HARMONICS + 1):
            frequency = harmonic * FUNDAMENTAL_HZ
            value += math.sin(2.0 * math.pi * frequency * time_seconds) / (
                harmonic * math.sqrt(1.0 + (frequency / cutoff) ** 4))
        if hits:
            value *= math.exp(-(time_seconds % HIT_INTERVAL_SECONDS) / HIT_DECAY_SECONDS)
        samples.append(LEVEL * value)
    return samples


def _morph(lfo_hz, ceiling=1.0):
    return lambda time_seconds: min(ceiling, max(0.0, 0.5 + _triangle(time_seconds, lfo_hz)))


def run():
    references = [_render(lambda _, amount=amount: amount) for amount in PATH_AMOUNTS]

    def score(signal, lfo_hz, check_steps=False):
        return score_signals(references, signal, RATE_HZ, lfo_hz, check_steps)

    for lfo_hz in (SLOW_LFO_HZ, FAST_LFO_HZ):
        result = score(_render(_morph(lfo_hz)), lfo_hz, lfo_hz == SLOW_LFO_HZ)
        assert result["passed"], result["checks"]
    capped = score(_render(_morph(SLOW_LFO_HZ, CAPPED_AMOUNT)), SLOW_LFO_HZ)
    assert not capped["checks"]["reaches_b"] and capped["checks"]["reaches_a"]
    assert not score(_render(_morph(FAST_LFO_HZ)), FAST_LFO_HZ * WRONG_RATE_FACTOR)["checks"]["rate"]
    held = _morph(SLOW_LFO_HZ)
    stepped = score(_render(lambda t: held(HOLD_SECONDS * math.floor(t / HOLD_SECONDS))), SLOW_LFO_HZ, True)
    assert not stepped["checks"]["steps"]
    clean = _render(_morph(FAST_LFO_HZ))
    loud = score([max(-1.0, min(1.0, CLIPPING_GAIN * value)) for value in clean], FAST_LFO_HZ)
    assert not loud["checks"]["no_clipping"] and not loud["checks"]["peak"]
    hit_references = [_render(lambda _, amount=amount: amount, True) for amount in PATH_AMOUNTS]
    hits = score_signals(hit_references, _render(_morph(SLOW_LFO_HZ), True), RATE_HZ, SLOW_LFO_HZ, True,
                         HIT_INTERVAL_SECONDS)
    assert hits["passed"], hits["checks"]
    print("PASS morph audio scorer: path position, reach, rate, steps, clipping and hits on synthetic morphs")
