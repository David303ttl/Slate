# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Project periodic sources, prepare octave rows, author bank manifests and audition stored cycles."""

from hashlib import sha256
from io import BytesIO
import json
import math
from pathlib import Path
import random
import struct
import wave

from slate_tools.common.files import read_json
from slate_tools.common.paths import ROOT
from slate_tools.generation.wavetable_format import MAX_FRAMES
from slate_tools.images import wav_source, wavetable_bank
from slate_tools.images.wavetable_bank import Bank, MORPH, SINGLE, valid_name
from slate_tools.images.wavetable_mips import (
    MORPH_FRAMES, MORPH_SAMPLES, PCM_BYTES, PCM_MAX, SINGLE_SAMPLES, fft, mip_rows, single_pcm,
)

FACTORY = ROOT / "definitions/wavetables/factory.json"
KINDS = {"morph": MORPH, "single": SINGLE}
PCM_MIN = -PCM_MAX - 1
AUDITION_RATE_HZ = 48_000
AUDITION_CYCLES_PER_FRAME = 32


def factory_single_numbers():
    """Global selectors for the factory SINGLE banks, in panel order."""
    return sorted(row["number"] for row in read_json(FACTORY)["banks"] if row["kind"] == "single")


def _check(condition, message):
    if not condition:
        raise ValueError(message)


def source_frames(path, frame_count, cycle_samples):
    """Read an explicitly dimensioned mono PCM16 source."""
    if type(frame_count) is not int or frame_count < 1 or type(cycle_samples) is not int or cycle_samples < 1:
        raise ValueError("invalid wavetable source dimensions")
    data = path.read_bytes()
    if path.suffix.lower() == ".wav":
        try:
            with wave.open(BytesIO(data), "rb") as source:
                _check((source.getnchannels(), source.getsampwidth(), source.getcomptype()) == (1, PCM_BYTES, "NONE"),
                       f"{path}: expected mono PCM16 WAV")
                _check(source.getnframes() == frame_count * cycle_samples, f"{path}: WAV dimensions")
                pcm = source.readframes(source.getnframes() + 1)
        except (EOFError, wave.Error) as error:
            raise ValueError(f"{path}: invalid PCM WAV") from error
        _check(len(pcm) == frame_count * cycle_samples * PCM_BYTES, f"{path}: WAV PCM length")
        return [frame for frame in struct.iter_unpack(f"<{cycle_samples}h", pcm)]
    _check(path.suffix.lower() == ".json", f"{path}: expected WAV or JSON PCM16 frames")
    frames = json.loads(data.decode("utf-8"))
    _check(isinstance(frames, list) and len(frames) == frame_count
           and all(isinstance(frame, list) and len(frame) == cycle_samples
                   and all(type(sample) is int and PCM_MIN <= sample <= PCM_MAX for sample in frame)
                   for frame in frames), f"{path}: authored PCM16 dimensions or sample range")
    return frames


def prepare_morph(name, frames, *, retained_power=None):
    """Project the full sweep onto the fixed MORPH geometry."""
    _check(valid_name(name), "invalid bank name")
    start, rows = mip_rows(frames, MORPH_SAMPLES, retained_power=retained_power)
    return Bank(name, MORPH, MORPH_FRAMES, start, rows)


def _singles(name, frames, selection, split, retained_power=None):
    _check(valid_name(name), "invalid bank name")
    indices = range(len(frames)) if selection is None else selection
    _check(isinstance(indices, (list, tuple, range)) and indices
           and all(type(i) is int and 0 <= i < len(frames) for i in indices)
           and len(set(indices)) == len(indices), "expected distinct zero-based source indices")
    _check(split or len(indices) <= MAX_FRAMES, "select frames or split the SINGLE collection")
    start, rows = mip_rows(frames, SINGLE_SAMPLES, retained_power=retained_power)
    banks = []
    for offset in range(0, len(indices), MAX_FRAMES):
        group = indices[offset:offset + MAX_FRAMES]
        pcm = b"".join(single_pcm(rows, start, len(frames), i) for i in group)
        banks.append(Bank(name, SINGLE, len(group), start, pcm))
    return banks


def prepare_single(name, frames, selection=None):
    """Select whole cycles with their original mip rows in the requested order."""
    return _singles(name, frames, selection, False)[0]


def split_single(name, frames):
    """Split at the bank limit, preserving source order and common gain."""
    return _singles(name, frames, None, True)


def prepare_banks(name, frames, kind, *, selection=None, split=False, retained_power=None):
    """Prepare one MORPH sweep or SINGLE collection of the selected cycles; a split collection continues in further
    banks at the frame limit."""
    _check(kind in KINDS, "unsupported wavetable bank kind")
    if KINDS[kind] == MORPH:
        _check(not split, "a MORPH bank holds one sweep")
        sweep = frames if selection is None else [frames[i] for i in selection]
        return [prepare_morph(name, sweep, retained_power=retained_power)]
    return _singles(name, frames, selection, split, retained_power)


RECIPE_PEAK = 0.95
RECIPE_HARMONICS = SINGLE_SAMPLES // 2 - 1
SOURCE_POINTS = 8 * SINGLE_SAMPLES
RECIPE_SEED = 0x51A7E
BRIGHT_TILT_HARMONIC = 6  # partials above it fall at least as 1/n, as flatter spectra alias under linear lookup
TURN = 2.0 * math.pi
VOWEL_FUNDAMENTAL_HZ = 110.0
CHOIR_FUNDAMENTAL_HZ = 165.0
VOICE_FUNDAMENTALS_HZ = (98.0, 131.0, 175.0, 233.0)
FORMANT_CEILING_HZ = 4200.0
VOWEL_FORMANTS_HZ = {  # (centre Hz, bandwidth Hz, relative level)
    "u": ((300, 70, 1.0), (870, 90, 0.4), (2240, 160, 0.1)),
    "o": ((570, 80, 1.0), (840, 90, 0.6), (2410, 160, 0.15)),
    "a": ((730, 90, 1.0), (1090, 110, 0.5), (2440, 160, 0.25)),
    "e": ((530, 70, 1.0), (1840, 120, 0.4), (2480, 160, 0.25)),
    "i": ((270, 60, 1.0), (2290, 130, 0.3), (3010, 200, 0.2)),
    "er": ((490, 70, 1.0), (1350, 110, 0.6), (1690, 140, 0.4)),
}
MORPH_VOWELS = ("u", "o", "a", "e", "i")
MORPH_BANDWIDTH_SCALE = 1.8
CHOIR_VOWELS = ("u", "o", "a", "e")
SINGER_FORMANTS_HZ = ((2900, 220, 0.45), (3350, 180, 0.6))
DRAWBAR_HARMONICS = (1, 2, 3, 4, 6, 8, 10, 12, 16)


def _phases(n=SINGLE_SAMPLES):
    return [TURN * i / n for i in range(n)]


def _partials(amplitudes, phases=None):
    """Sum harmonic sines; amplitudes maps harmonic number to level."""
    offsets = phases or {}
    rows = [(h, a, offsets.get(h, 0.0)) for h, a in amplitudes.items() if a]
    return [sum(a * math.sin(h * x + p) for h, a, p in rows) for x in _phases()]


def _series(level, harmonics=RECIPE_HARMONICS):
    return _partials({h: level(h) for h in range(1, harmonics + 1)})


def _spectrum(frame):
    """Complex sine-series coefficients of harmonics 1..RECIPE_HARMONICS."""
    scale = 2j / len(frame)
    return [scale * value for value in fft(frame)[1:RECIPE_HARMONICS + 1]]


def _resynthesized(coefficients):
    return _partials({h: abs(c) for h, c in enumerate(coefficients, 1)},
                     {h: math.atan2(c.imag, c.real) for h, c in enumerate(coefficients, 1)})


def _sampled(function):
    """Band-limit a time-domain shape of one period."""
    return _resynthesized(_spectrum([function(x) for x in _phases(SOURCE_POINTS)]))


def _tilted(frame):
    coefficients = _spectrum(frame)
    ceiling = BRIGHT_TILT_HARMONIC * max(map(abs, coefficients))
    return _resynthesized([c * min(1.0, ceiling / (h * abs(c))) if c else c for h, c in enumerate(coefficients, 1)])


def _bump(h, centre, width):
    return math.exp(-((h - centre) / width) ** 2)


def _saw_level(h):
    return 1.0 / h


def _square_level(h):
    return 1.0 / h if h % 2 else 0.0


def _triangle_level(h):
    return (-1.0) ** (h // 2) / h ** 2 if h % 2 else 0.0


def _pulse_level(duty):
    return lambda h: math.sin(math.pi * h * duty) / h


def _saw(x):
    return 1.0 - 2.0 * (x / TURN % 1.0)


def _linear(first, last, t):
    return first + (last - first) * t


def _geometric(first, last, t):
    return first * (last / first) ** t


def _segment(count, t):
    position = t * (count - 1)
    index = min(int(position), count - 2)
    return index, position - index


def _through(keys, t):
    """Piecewise-linear blend through harmonic amplitude maps."""
    index, part = _segment(len(keys), t)
    a, b = keys[index], keys[index + 1]
    return {h: _linear(a.get(h, 0.0), b.get(h, 0.0), part) for h in sorted(a.keys() | b.keys())}


def _random_phases(seed):
    rng = random.Random(seed)
    return {h: rng.uniform(0.0, TURN) if h > 1 else 0.0 for h in range(1, RECIPE_HARMONICS + 1)}


def _formant_level(formants, fundamental, tilt):
    def level(h):
        f = h * fundamental
        if f > FORMANT_CEILING_HZ:
            return 0.0
        return sum(g * _bump(f, c, b) for c, b, g in formants) / h ** tilt
    return level


def _sine_saw(t):
    harmonics = range(1, RECIPE_HARMONICS + 1)
    return _partials(_through([{1: 1.0}, {h: _triangle_level(h) for h in harmonics},
                               {h: _saw_level(h) for h in harmonics}], t))


def _sub_bass(t):
    rounded = {h: math.exp(-(h - 1) / 7.0) / h for h in range(1, 33)}
    return _partials(_through([{1: 1.0, 3: 0.16}, {1: 1.0, 2: 0.55, 3: 0.35}, rounded], t))


def _growl_bass(t):
    saturated = _spectrum(_sampled(lambda x: math.tanh(2.5 * _saw(x))))
    notch_depth, notch = max(0.0, 1.0 - max(0.0, t - 0.5) * 3.0), _linear(2.0, 8.0, min(1.0, t / 0.6))
    mouth = max(0.0, t - 0.4) / 0.6
    return _resynthesized([c * (1.0 - 0.95 * notch_depth * _bump(h, notch, 1.1) + 4.0 * mouth * _bump(h, 7.0, 2.0))
                           for h, c in enumerate(saturated, 1)])


def _pulse_width(t):
    return _series(_pulse_level(_linear(0.5, 0.05, t)))


def _resonant_sweep(t):
    cutoff = _geometric(2.0, 40.0, t)
    return _series(lambda h: (1.0 + 4.0 * _bump(h, cutoff, 0.12 * cutoff + 0.6))
                   * min(1.0, (cutoff / h) ** 4) / h)


def _hard_sync(t):
    ratio = _geometric(1.25, 8.0, t)
    return _sampled(lambda x: _saw(ratio * x))


def _fold_depth(t):
    gain, bias = _linear(1.0, 8.0, t), _linear(0.6, 0.0, t)
    return _sampled(lambda x: math.sin(gain * math.sin(x) + bias))


def _phase_bend(t):
    resonance = _linear(1.0, 12.0, t)
    return _sampled(lambda x: 1.0 - (1.0 - x / TURN) * (1.0 - math.cos(resonance * x)))


def _drawbar_levels(registration):
    return {h: int(level) / 8.0 for h, level in zip(DRAWBAR_HARMONICS, registration)}


def _drawbars(t):
    return _partials(_through([_drawbar_levels(row) for row in
                               ("830000000", "888000000", "868600000", "886645433", "888888888")], t))


def _tine_keys(t):
    return _partials(_through([{1: 1.0, 2: 0.1, 14: 0.1}, {1: 1.0, 2: 0.35, 7: 0.18, 8: 0.22},
                               {1: 0.8, 2: 0.9, 3: 0.3, 7: 0.45, 8: 0.55, 9: 0.4}], t))


def _plucked_string(t):
    position = _geometric(0.5, 0.03, t)
    return _series(lambda h: math.sin(math.pi * h * position) / h ** 1.3)


def _bowed_string(t):
    tilt = _linear(2.0, 0.9, t)

    def level(h):
        body = 1.0 + 1.6 * _bump(h, 4.0, 1.0) + 1.3 * _bump(h, 9.0, 1.4) + _bump(h, 15.0, 2.0)
        return body / h ** tilt
    return _series(level, 48)


def _brass(t):
    decay = _geometric(1.1, 14.0, t)
    return _series(lambda h: math.exp(-(h - 1) / decay) * (1.0 + 1.5 * t * _bump(h, 5.0, 3.0)))


def _reed(t):
    even = _linear(0.03, 1.0, t)
    return _series(lambda h: (1.0 if h % 2 else even) / h * (1.0 + 1.5 * _bump(h, 7.0, 2.0) + 2.5 * t * _bump(h, 4.0, 1.5)), 40)


def _vowel_sweep(t):
    index, part = _segment(len(MORPH_VOWELS), t)
    moving = [tuple(_linear(a, b, part) for a, b in zip(first, second)) for first, second in
              zip(VOWEL_FORMANTS_HZ[MORPH_VOWELS[index]], VOWEL_FORMANTS_HZ[MORPH_VOWELS[index + 1]])]
    formants = [(centre, MORPH_BANDWIDTH_SCALE * width, level) for centre, width, level in moving]
    return _series(_formant_level(formants, VOWEL_FUNDAMENTAL_HZ, 0.3))


def _choir(t):
    formants = ((600, 150, 1.0), (1040, 180, 0.6), (_linear(2000.0, 3600.0, t), 260, 0.55))
    voiced = _formant_level(formants, CHOIR_FUNDAMENTAL_HZ, 0.4)
    return _series(lambda h: voiced(h) + (0.35 if h == 1 else 0.02 / h))


def _bell_metal(t):
    chime = {1: 1.0, 5: 0.35, 9: 0.2}
    struck = {1: 0.6, 3: 0.25, 7: 0.65, 11: 0.55, 14: 0.45, 19: 0.35, 23: 0.3, 29: 0.25}
    return _partials(_through([chime, struck], t), _random_phases(RECIPE_SEED))


def _glass_mallet(t):
    marimba = {1: 1.0, 4: 0.5, 10: 0.18}
    vibraphone = {1: 1.0, 4: 0.22, 9: 0.14}
    glass = {1: 0.7, 6: 0.5, 9: 0.35, 15: 0.3, 22: 0.22}
    return _partials(_through([marimba, vibraphone, glass], t))


def _chord_stack(t):
    stacks = ((1, 2, 4, 8, 16), (2, 3, 4, 6, 8, 12), (4, 5, 6, 8, 10, 12), (10, 12, 15, 20, 24, 30),
              (6, 8, 9, 12, 16, 18), (8, 10, 12, 15, 16, 20, 24, 30))
    return _partials(_through([{h: (stack[0] / h) ** 0.5 for h in stack} for stack in stacks], t))


def _comb_sweep(t):
    spacing = _linear(2.0, 9.0, t)
    return _series(lambda h: (0.5 + 0.5 * math.cos(TURN * h / spacing)) ** 4 / h ** 0.8 if h > 1 else 1.0, 40)


def _noise_bloom(t):
    rng = random.Random(RECIPE_SEED + 1)
    noise = {h: rng.uniform(0.15, 0.6) for h in range(3, 25)}
    noise[1] = 0.3
    keys = [{1: 1.0, 2: 0.25, 3: 0.4}, noise, {2: 0.7, 5: 1.0, 9: 0.8, 14: 0.6}]
    return _partials(_through(keys, t), _random_phases(RECIPE_SEED + 1))


def _fm_operators():
    s = math.sin
    sums = ({2: 0.75}, {3: 0.5}, {4: 0.5}, {5: 0.4}, {7: 0.35}, {2: 0.6, 3: 0.4}, {3: 0.5, 5: 0.3},
            {4: 0.45, 8: 0.25}, {2: 0.3, 9: 0.35})
    shapes = (
        lambda x: max(s(x), 0.0), lambda x: abs(s(x)), lambda x: s(x) if x % math.pi < math.pi / 2 else 0.0,
        lambda x: s(2 * x) if x < math.pi else 0.0, lambda x: abs(s(2 * x)) if x < math.pi else 0.0,
        lambda x: s(x) ** 5, lambda x: s(x) * abs(s(3 * x)), lambda x: math.copysign(abs(s(x)) ** 0.25, s(x)),
    )
    modulators = ((1, 0.9), (1, 1.4), (1, 2.0), (2, 0.8), (2, 1.6), (3, 0.7), (3, 1.4), (4, 1.0), (5, 0.9),
                  (7, 0.8), (9, 0.6))
    frames = [_partials({1: 1.0})] + [_partials({1: 1.0} | row) for row in sums]
    frames += [_sampled(shape) for shape in shapes]
    frames += [_sampled(lambda x, r=r, i=i: s(x + i * s(r * x))) for r, i in modulators]
    frames += [_sampled(lambda x: s(2 * x + 1.2 * s(x))), _sampled(lambda x: s(3 * x + 1.5 * s(x))),
               _sampled(lambda x: s(x + 1.2 * s(2 * x + s(x))))]
    return frames


def _analog():
    frames = [_series(_saw_level, top) for top in (4, 8, 16, RECIPE_HARMONICS)]
    frames += [_series(_square_level, top) for top in (5, 9, 17, RECIPE_HARMONICS)]
    frames += [_series(_triangle_level)]
    frames += [_series(_pulse_level(duty)) for duty in (0.43, 0.36, 0.3, 0.25, 0.18, 0.11, 0.05)]
    frames += [_series(_saw_level, top) for top in (2, 3, 6, 11, 28)]
    frames += [_series(_square_level, 3)]
    frames += [_series(lambda h, c=c: _saw_level(h) * (1.0 + 3.0 * _bump(h, c, 0.2 * c)) * min(1.0, (c / h) ** 2))
               for c in (5, 11, 20)]
    frames += [
        _series(lambda h: _saw_level(h) + _square_level(h)),
        _series(lambda h: _saw_level(h) + (2.0 / h if h % 2 == 0 else 0.0)),
        _series(lambda h: _saw_level(h) + (3.0 / h if h % 3 == 0 else 0.0)),
        _series(lambda h: _saw_level(h) + _pulse_level(0.25)(h)),
        _series(lambda h: _triangle_level(h) + 1.2 * _square_level(h) * (h > 4)),
        _series(lambda h: _saw_level(h) / (1.0 + (h / 6.0) ** 2)),
        _series(lambda h: _saw_level(h) * h ** 2 / (h ** 2 + 16.0)),
    ]
    return frames


def _keys_pads():
    tines = [_partials({1: 1.0, 2: body, 3: body / 4, 7: tine / 2, 8: tine}) for body, tine in
             ((0.1, 0.08), (0.25, 0.14), (0.45, 0.1), (0.7, 0.22))]
    reeds = [_series(lambda h, k=k: math.exp(-(h - 1) / k) / h ** 0.5 * (1.0 if h % 2 else 0.35), 24)
             for k in (1.5, 3.0, 5.0, 8.0)]
    clavi = [_series(lambda h, d=d, p=p: math.sin(math.pi * h * d) * math.sin(math.pi * h * p) / h ** 0.7, 48)
             for d, p in ((0.07, 0.5), (0.07, 0.2), (0.12, 0.35), (0.12, 0.13), (0.2, 0.28), (0.04, 0.42))]
    organ = [_partials(_drawbar_levels(row)) for row in
             ("800800000", "808040000", "008800400", "800000860", "860088000", "080808080")]
    strings = [_series(lambda h, k=k, b=b: math.exp(-h / k) / h * (1.0 + 3.0 * _bump(h, b, 1.2)), 48)
               for k, b in ((6.0, 3), (10.0, 5), (16.0, 3), (16.0, 8), (28.0, 6), (28.0, 12))]
    chorus = [_partials({h: (1.0 + math.cos(h * detune)) / h ** tilt for h in range(1, 33)},
                        _random_phases(RECIPE_SEED + 2))
              for detune, tilt in ((0.5, 1.6), (0.9, 1.6), (1.4, 1.4), (1.9, 1.4), (2.4, 1.2), (2.9, 1.2))]
    return tines + reeds + clavi + organ + strings + chorus


def _vocal():
    frames = [_series(_formant_level(formants, f0, 0.3))
              for f0 in VOICE_FUNDAMENTALS_HZ for formants in VOWEL_FORMANTS_HZ.values()]
    for fundamental in VOICE_FUNDAMENTALS_HZ[1:3]:
        for vowel in CHOIR_VOWELS:
            voiced = _formant_level(VOWEL_FORMANTS_HZ[vowel][:2] + SINGER_FORMANTS_HZ, fundamental, 0.15)
            frames.append(_series(lambda h: voiced(h) + (0.5 if h == 1 else 0.0)))
    return frames


def _acoustic():
    plucks = [_series(lambda h, p=p, k=k: math.sin(math.pi * h * p) / h ** 2 * math.exp(-h / k) * (1 + h / 4), 48)
              for p, k in ((0.4, 6.0), (0.3, 12.0), (0.22, 8.0), (0.16, 20.0), (0.1, 30.0), (0.06, 48.0))]
    reeds = [_series(lambda h, e=e, f=f: (1.0 if h % 2 else e) / h * (1.0 + 4.0 * _bump(h, f, 1.2)), 32)
             for e, f in ((0.05, 3), (0.1, 7), (0.2, 11), (0.6, 4), (0.8, 6), (0.9, 9))]
    brass = [_series(lambda h, m=m: (h / m) ** 0.5 * math.exp(-((h - m) / m) ** 2) + 0.4 / h ** 2, 32)
             for m in (2, 3, 4, 5, 7, 10)]
    flutes = [_partials({1: 1.0, 2: a, 3: b, 4: c, 5: c / 2, 9: 0.07, 11: 0.05}) for a, b, c in
              ((0.22, 0.04, 0.0), (0.45, 0.1, 0.02), (0.1, 0.25, 0.03), (0.6, 0.3, 0.08), (0.05, 0.08, 0.14),
               (0.8, 0.12, 0.1))]
    mallets = [_partials({1: 1.0, h: a}) for h, a in ((5, 0.75), (4, 0.4), (6, 0.45), (10, 0.35))]
    mallets += [_partials({1: 1.0, 3: 0.3, 6: 0.2}), _partials({1: 1.0, 4: 0.35, 10: 0.2}),
                _partials({1: 0.6, 2: 1.0, 5: 0.35, 9: 0.2}), _partials({1: 1.0, 2: 0.2, 3: 0.45, 8: 0.3, 13: 0.15})]
    return plucks + reeds + brass + flutes + mallets


def _quantized(value, bits):
    levels = 2 ** bits
    return (min(int((value + 1.0) / 2.0 * levels), levels - 1) + 0.5) * 2.0 / levels - 1.0


def _held(function, steps):
    return lambda x: function((int(x / TURN * steps) + 0.5) * TURN / steps)


def _table(levels):
    return lambda x: levels[int(x / TURN * len(levels)) % len(levels)]


def _triangle(x):
    return math.asin(math.sin(x)) * 2.0 / math.pi


def _digital():
    pulse = lambda x, duty: 1.0 if x / TURN % 1.0 < duty else -1.0
    shapes = [lambda x, b=b: _quantized(math.sin(x), b) for b in (2, 3)]
    shapes += [lambda x, b=b: _quantized(_saw(x), b) for b in (2, 3)]
    shapes += [lambda x, b=b: _quantized(_triangle(x), b) for b in (2, 3)]
    shapes += [_held(math.sin, steps) for steps in (5, 7, 11, 16)]
    shapes += [_held(_saw, steps) for steps in (3, 5, 7)]
    shapes += [
        lambda x: pulse(x, 0.125) + 0.6 * pulse(2 * x, 0.5),
        lambda x: pulse(x, 0.5) + 0.7 * pulse(3 * x, 0.25),
        lambda x: pulse(x, 0.25) + 0.7 * pulse(4 * x, 0.125),
        lambda x: pulse(x, 0.5) * pulse(5 * x, 0.5) + 0.5 * pulse(x, 0.5),
        _table((1.0, 0.2, -0.6, 0.6, -1.0, -0.2)),
    ]
    shapes += [_table([((i >> a) ^ (i & b)) % 16 / 7.5 - 1.0 for i in range(32)])
               for a, b in ((3, 11), (2, 7), (2, 13), (3, 21), (2, 27))]
    shapes += [_table([(i * m % n) / (n - 1) * 2.0 - 1.0 for i in range(n)])
               for m, n in ((3, 16), (5, 16), (7, 32), (11, 32))]
    rng = random.Random(RECIPE_SEED + 3)
    shapes += [_table([rng.uniform(-1.0, 1.0) for _ in range(steps)]) for steps in (6, 9, 12, 24, 48)]
    return [_sampled(shape) for shape in shapes]


def _centroid(frame):
    magnitudes = [abs(c) for c in _spectrum(frame)]
    return sum(h * a for h, a in enumerate(magnitudes, 1)) / sum(magnitudes)


def _by_brightness(frames):
    return sorted(frames, key=_centroid)


def _bells():
    rng = random.Random(RECIPE_SEED + 4)
    frames = []
    for index in range(MAX_FRAMES):
        top = 9 + 2 * index
        chosen = rng.sample(range(3, top + 1), 2 + index % 4)
        rows = {h: rng.uniform(0.3, 0.9) * min(1.0, BRIGHT_TILT_HARMONIC / h) for h in chosen}
        rows[1] = rng.uniform(0.5, 1.0)
        frames.append(_partials(rows, {h: rng.uniform(0.0, TURN) for h in rows}))
    return _by_brightness(frames)


def _noise(seed, lowest, highest, tilt):
    rng = random.Random(seed)
    band = range(lowest, highest + 1)
    return _partials({h: rng.uniform(0.2, 1.0) / h ** tilt for h in band}, {h: rng.uniform(0.0, TURN) for h in band})


def _grit():
    crushed = []
    for index, (bits, top, tilt) in enumerate((bits, top, tilt) for bits in (1, 2, 3)
                                              for top, tilt in ((8, 0.5), (20, 0.8), (40, 1.0), (60, 0.6))):
        source = _noise(RECIPE_SEED + 100 + index, 1, top, tilt)
        peak = max(map(abs, source))
        crushed.append(_resynthesized(_spectrum([_quantized(v / peak, bits) for v in source])))
    ringed = [_sampled(lambda x, a=a, b=b: _saw(a * x) * math.sin(b * x) + 0.25 * math.sin(x))
              for a, b in ((1, 3), (1, 7), (2, 5), (3, 4), (3, 11), (5, 8), (4, 13), (7, 9), (2, 17), (5, 23))]
    combed = []
    for index, spacing in enumerate((2, 3, 4, 5, 6, 7, 9, 11, 13, 16)):
        rng = random.Random(RECIPE_SEED + 200 + index)
        teeth = range(1 + index % 3, 64, spacing)
        combed.append(_partials({h: rng.uniform(0.3, 1.0) / h ** 0.7 for h in teeth},
                                {h: rng.uniform(0.0, TURN) for h in teeth}))
    return _by_brightness(crushed + ringed + combed)


def _bass_cycles():
    saw = lambda x, drive: math.tanh(drive * (_saw(x) + 0.5 * math.sin(x)))
    frames = [_partials(row) for row in ({1: 1.0, 2: 0.1}, {1: 1.0, 2: 1.0}, {1: 1.0, 2: 0.3, 3: 0.3},
                                          {1: 1.0, 2: 0.14, 4: 0.34})]
    frames += [_sampled(lambda x, g=g, b=b: math.tanh(g * (math.sin(x) + b)))
               for g, b in ((1.5, 0.85), (2.2, 0.3), (3.0, 0.7), (4.0, 0.45), (6.0, 0.9))]
    frames += [_sampled(lambda x, g=g: saw(x, g)) for g in (0.6, 1.8, 4.5, 16.0)]
    frames += [_series(lambda h, d=d: (_pulse_level(d)(h) + (2.0 * math.sin(math.pi * d) if h == 1 else 0.0))
                       * math.exp(-(h - 1) / 14.0)) for d in (0.42, 0.3, 0.2, 0.12, 0.07)]
    frames += [_series(lambda h, n=n: _saw_level(h) * (1.0 - 0.97 * _bump(h, n, 0.8)), 32) for n in (2, 3, 4, 5, 7, 9)]
    frames += [_series(lambda h, f=f: math.exp(-h / 10.0) / h * (1.0 + 9.0 * _bump(h, f, 0.9)), 32)
               for f in (2, 3, 4, 5, 6, 8, 10, 13)]
    return frames


MORPH_RECIPES = {
    "sine-saw": _sine_saw, "sub-bass": _sub_bass, "growl-bass": _growl_bass, "pulse-width": _pulse_width,
    "resonant-sweep": _resonant_sweep, "hard-sync": _hard_sync, "fold-depth": _fold_depth,
    "phase-bend": _phase_bend, "drawbars": _drawbars, "tine-keys": _tine_keys, "plucked-string": _plucked_string,
    "bowed-string": _bowed_string, "brass": _brass, "reed": _reed, "vowels": _vowel_sweep, "choir": _choir,
    "bell-metal": _bell_metal, "glass-mallet": _glass_mallet, "chord-stack": _chord_stack, "comb-sweep": _comb_sweep,
    "noise-bloom": _noise_bloom,
}
SINGLE_RECIPES = {
    "fm-operators": _fm_operators, "analog": _analog, "keys-pads": _keys_pads, "vocal-formants": _vocal,
    "acoustic": _acoustic, "digital": _digital, "bells": _bells, "grit": _grit, "bass-cycles": _bass_cycles,
}


def _pcm(frame):
    mean = sum(frame) / len(frame)
    centred = [v - mean for v in frame]
    peak = max(abs(v) for v in centred)
    _check(peak > 0.0, "silent recipe frame")
    return [round(v * RECIPE_PEAK * PCM_MAX / peak) for v in centred]


def recipe_frames(name, count):
    """Return the PCM16 cycles of a named factory recipe: a MORPH sweep or a SINGLE collection."""
    if name in MORPH_RECIPES:
        _check(count == MORPH_FRAMES, f"recipe {name!r}: a sweep holds {MORPH_FRAMES} cycles")
        shapes = [_tilted(MORPH_RECIPES[name](index / (count - 1))) for index in range(count)]
    else:
        _check(name in SINGLE_RECIPES, f"unknown wavetable recipe {name!r}")
        shapes = SINGLE_RECIPES[name]()
        _check(len(shapes) == count == MAX_FRAMES, f"recipe {name!r}: expected {MAX_FRAMES} cycles")
    frames = [_pcm(shape) for shape in shapes]
    _check(len({tuple(f) for f in frames}) == len(frames), f"recipe {name!r}: duplicate cycle")
    return frames


def _manifest_source(directory, name, spec):
    if isinstance(spec, dict) and "recipe" in spec:
        _check(spec.keys() == {"recipe", "provenance", "frames", "cycle_samples"}
               and spec["cycle_samples"] == SINGLE_SAMPLES and isinstance(spec["provenance"], str)
               and spec["provenance"].strip(), f"wavetable source {name!r}: recipe fields")
        return recipe_frames(spec["recipe"], spec["frames"])
    _check(isinstance(spec, dict) and spec.keys() == {"file", "sha256", "provenance", "frames", "cycle_samples"},
           f"wavetable source {name!r}: fields")
    _check(isinstance(spec["file"], str) and spec["file"] == Path(spec["file"]).name,
           f"wavetable source {name!r}: filename")
    path = directory / spec["file"]
    _check(isinstance(spec["provenance"], str) and spec["provenance"].strip(), f"{path}: source provenance")
    _check(sha256(path.read_bytes()).hexdigest() == spec["sha256"], f"{path}: source SHA-256")
    return source_frames(path, spec["frames"], spec["cycle_samples"])


def load_sources(manifest):
    """Return the bank rows of a manifest and the PCM16 frames of each verified source by name."""
    sheet = read_json(manifest)
    _check(isinstance(sheet, dict) and sheet.keys() == {"sources", "banks"} and isinstance(sheet["sources"], dict)
           and isinstance(sheet["banks"], list) and sheet["banks"], f"{manifest}: expected sources and banks")
    return sheet["banks"], {name: _manifest_source(manifest.parent, name, spec)
                            for name, spec in sheet["sources"].items()}


def load_manifest(manifest):
    """Prepare the banks of a manifest, keyed by global bank number. SINGLE cycles are one-based source frames."""
    rows, sources = load_sources(Path(manifest))
    banks, used = {}, set()
    for row in rows:
        required = {"number", "name", "kind", "source"}
        _check(isinstance(row, dict) and required <= row.keys() <= required | {"cycles"}
               and row["kind"] in KINDS and row["source"] in sources, f"{manifest}: invalid bank {row!r}")
        number, frames = row["number"], sources[row["source"]]
        wavetable_bank.bank_file(number)
        _check(number not in banks, f"{manifest}: duplicate bank number {number}")
        if row["kind"] == "morph":
            _check("cycles" not in row, f"{manifest}: bank {number} projects its complete source sweep")
            banks[number] = prepare_morph(row["name"], frames)
        else:
            selection = wav_source.parse_selection(row["cycles"], len(frames)) if "cycles" in row else None
            banks[number] = prepare_single(row["name"], frames, selection)
        used.add(row["source"])
    _check(used == sources.keys(), f"{manifest}: unused sources {sorted(sources.keys() - used)}")
    return dict(sorted(banks.items()))


def audition_wav(bank):
    """Render each frame of the richest stored row repeated for listening at the audition sample rate."""
    buffer = BytesIO()
    with wave.open(buffer, "wb") as stream:
        stream.setparams((1, PCM_BYTES, AUDITION_RATE_HZ, 0, "NONE", "not compressed"))
        for frame in bank.row_frames():
            stream.writeframesraw(struct.pack(f"<{len(frame)}h", *frame) * AUDITION_CYCLES_PER_FRAME)
    return buffer.getvalue()
