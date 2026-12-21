# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Waveform references and scorers, and production oscillator signals scored against them."""

from functools import lru_cache
import math
import random
from tempfile import TemporaryDirectory

from slate_tools.waveform import reference, scoring
from slate_tools.waveform.production import Signals, WORK_DIRECTORY

MIDI_96_HZ = 440.0 * 2 ** ((96 - 69) / 12)
MIDI_96_DUTIES = (0.05, 0.5, 0.95)
ACID_ANCHOR_HZ = (10.0, 85.0, 1000.0)
SLIDE_FRAMES = 1 << 18
SLIDE_HZ = (8.0, 1500.0)
SLIDE_WINDOW_CYCLES = 4
BLOCK_FRAMES = 32
SELECTOR_STEP = 1.01
SHAPE_ERROR_LIMIT = 1.0e-4
TRIANGLE_ERROR_LIMIT = 1.0e-6
FUNDAMENTAL_TOLERANCE_DB = 0.5
RANDOM_SEED = 20261205


def _expect(condition, message):
    if not condition:
        raise AssertionError(message)


def _geometry():
    rows = reference.BUILTIN_ROWS
    _expect(len(rows) == 18 and rows[0].upper == 1 << 22 and rows[16].upper == 1 << 30
            and rows[17].upper == 1_932_735_283, "built-in row bounds")
    for index, row in enumerate(rows[:17]):
        _expect(row.upper ** 2 <= 1 << (44 + index) < (row.upper + 1) ** 2, f"row {index} bound is not the floor")
    _expect([rows[i].harmonics for i in (0, 1, 11, 15, 16, 17)] == [511, 362, 11, 2, 1, 1]
            and [row.length for row in rows] == [1024] * 2 + [512] * 2 + [256] * 4 + [128] * 4 + [64] * 6,
            "built-in row lengths and harmonic ceilings")
    for index, row in enumerate(rows[:-1]):
        _expect(reference.select_row(rows, 0) == 0 and reference.select_row(rows, row.upper) == index
                and reference.select_row(rows, row.upper + 1) == index + 1, f"row {index} selection at its bound")
    _expect(reference.select_row(rows, reference.INCREMENT_LIMIT) == 17
            and reference.select_row(rows, reference.PHASE_PERIOD) == 17, "selection at the clamp")
    upper = 1 << 24
    _expect(not reference.crosses_up(14_680_063, upper) and reference.crosses_up(14_680_064, upper)
            and reference.below_down(12_582_911, upper) and not reference.below_down(12_582_912, upper),
            "hysteresis thresholds are exact cross-products")
    _expect([row.harmonics for row in reference.BANK_ROWS] == [127, 63, 31, 15, 7, 3, 1], "bank row ceilings")


def _transforms():
    generator = random.Random(RANDOM_SEED)
    samples = [generator.uniform(-1, 1) for _ in range(64)]
    direct, fast = reference.dft(samples), reference.fft(samples)
    _expect(max(abs(a - b / 64) for a, b in zip(direct, fast)) < 1e-12, "fft disagrees with the definition")
    _expect(max(abs(a - b) for a, b in zip(reference.inverse_fft(fast), samples)) < 1e-12, "inverse fft")


def _waves():
    rows = reference.BUILTIN_ROWS
    _expect(abs(sum(reference.ideal_pulse(i / 1000, 0.3) for i in range(1000)) / 1000) < 1e-12
            and math.isclose(reference.ideal_pulse(0.0, 0.3), 1.4) and math.isclose(reference.ideal_pulse(0.3, 0.3), -0.6),
            "ideal pulse is zero mean and positive first")
    for index in (0, 11, 17):
        row = rows[index]
        codes = reference.saw_codes(row)
        spectrum = reference.dft(codes)
        _expect(max(abs(code) for code in codes) <= reference.PCM_UNIT_CODES, f"row {index} exceeds PCM16")
        expected = reference.PCM_UNIT_CODES * 2 / math.pi * (1 - 1 / (row.harmonics + 1))
        _expect(abs(2 * abs(spectrum[1]) - expected) < 1, f"row {index} fundamental")
        _expect(max((2 * abs(spectrum[k]) for k in range(row.harmonics + 1, row.length // 2)), default=0) < 1,
                f"row {index} content above its ceiling")


def _spiky_frames(count, samples):
    return [[round(32000 * math.copysign(1, math.sin(2 * math.pi * (frame + 1) * j / samples)))
             for j in range(samples)] for frame in range(count)]


def _bank():
    def partials_frames(count, samples, partials):
        return [[round(8000 * sum(math.sin(2 * math.pi * k * (j / samples + frame / 16)) / k
                                  for k in range(1, partials + 1))) for j in range(samples)]
                for frame in range(count)]
    cases = ((256, 8, 20, range(2, 7)), (128, 8, 5, range(4, 7)), (128, 8, 63, range(1, 7)))
    for samples, count, partials, expected in cases:
        frames = partials_frames(count, samples, partials)
        _expect(reference.bank_levels(frames, samples) == expected, f"{samples}-sample bank with {partials} harmonics")
    frames = partials_frames(8, 128, 5)
    rows = reference.bank_rows(frames, 128)
    base = reference.dft(frames[0])
    for index, row_frames in rows.items():
        row = reference.BANK_ROWS[index]
        spectrum = reference.dft(row_frames[0])
        _expect(abs(2 * abs(spectrum[1]) - 2 * abs(base[1])) <= 1.0, f"row {index} fundamental")
        _expect(max((2 * abs(spectrum[k]) for k in range(row.harmonics + 1, row.length // 2)), default=0) <= 1.0,
                f"row {index} content above its ceiling")
        _expect(all(len(frame) == row.length for frame in row_frames), f"row {index} length")
    clipped = reference.bank_rows(_spiky_frames(8, 128), 128)
    _expect(max(abs(code) for frames_ in clipped.values() for frame in frames_ for code in frame)
            == reference.PCM_UNIT_CODES, "overshoot is scaled to full scale")
    silent = reference.bank_rows([[0] * 128] * 8, 128)
    _expect(list(silent) == [6] and not any(any(frame) for frame in silent[6]), "silence stores row 6 only")


def _scorers():
    bin_index = scoring.coherent_bin(MIDI_96_HZ)
    _expect(bin_index == 3263 and scoring.coherent_increment(bin_index) == 3263 << 16, "coherent bin")
    words = scoring.coherent_phase_words(bin_index)
    saw = scoring.score_cycle([reference.ideal_saw(word / reference.PHASE_PERIOD) for word in words], bin_index)
    _expect(abs(saw.fundamental - 2 / math.pi) < 1e-4 and abs(saw.crossing - 0.5) < 1e-3 and saw.residual > 0,
            "ideal saw score")
    tone = [math.sin(2 * math.pi * 5 * n / 4096) for n in range(4096)]
    leak = [math.sin(2 * math.pi * 7 * n / 4096) for n in range(4096)]
    clean = scoring.score_cycle([a + 0.001 * b for a, b in zip(tone, leak)], 5)
    dirty = scoring.score_cycle([2 * (a + 0.01 * b) for a, b in zip(tone, leak)], 5)
    _expect(abs(scoring.residual_reduction_db(clean, dirty) - 20) < 1e-6, "residual reduction is fundamental matched")
    cycle = reference.acid_cycle(85.0, reference.BUILTIN_ROWS[2].harmonics)
    bin_index = 3
    target = scoring.score_cycle(scoring.coherent_signal(cycle, bin_index), bin_index)
    _expect(not scoring.acid_failures(target, target), "reference passes its own criteria")
    for change, name in ((lambda s: [x + 0.002 for x in s], "mean"), (lambda s: [x * 1.3 for x in s], "fundamental"),
                         (lambda s: s[len(s) // 20:] + s[:len(s) // 20], "crossing"),
                         (lambda s: [x * 1.7 for x in s], "peak")):
        shifted = scoring.score_cycle(change(scoring.coherent_signal(cycle, bin_index)), bin_index)
        _expect(name in scoring.acid_failures(shifted, target), f"scorer misses a {name} defect")


def _selector():
    rows = reference.coalesce(reference.BUILTIN_ROWS)
    _expect(len(rows) == 17 and rows[-1].upper == reference.INCREMENT_LIMIT and rows[-1].harmonics == 1,
            "coalesced rows")
    _expect(reference.LevelSelector(rows, 0).current == 0, "silent adoption selects the richest row")

    def blocks(selector, magnitudes):
        """Run one decision per block; return the frame states and the block of each fade start."""
        states, starts = [], []
        for block, magnitude in enumerate(magnitudes):
            was_idle = selector.retiring is None
            selector.decide(magnitude)
            if was_idle and selector.retiring is not None:
                starts.append((block, selector.retiring, selector.current))
            block_states = selector.advance(BLOCK_FRAMES)
            _expect(all(rows[row].upper >= magnitude for state in block_states for row in state[:2]
                        if row is not None), f"unsafe row contributes at {magnitude}")
            states.extend(block_states)
        return states, starts

    ramp, magnitude = [], 1
    while magnitude < reference.INCREMENT_LIMIT:
        ramp.append(magnitude)
        magnitude = max(magnitude + 1, int(magnitude * SELECTOR_STEP))
    selector = reference.LevelSelector(rows, ramp[0])
    states, starts = blocks(selector, ramp)
    _expect([(old, new) for _, old, new in starts] == [(row, row + 1) for row in range(len(rows) - 1)],
            "upward sweep moves one row at a time")
    for (block, old, _), expected in zip(starts, rows):
        _expect(ramp[block] * 8 >= 7 * rows[old].upper
                and not ramp[block - 1] * 8 >= 7 * rows[old].upper, f"row {old} fade start")
    fades = [state[2] for state in states if state[0] is not None]
    _expect(len(fades) == BLOCK_FRAMES * len(starts)
            and fades[:BLOCK_FRAMES] == reference.fade_weights(), "fades run 0/31 through 31/31 once per row")
    _expect(selector.current == len(rows) - 1 and selector.retiring is None, "terminal row")
    states, starts = blocks(selector, ramp[::-1])
    _expect([(old, new) for _, old, new in starts] == [(row + 1, row) for row in reversed(range(len(rows) - 1))],
            "downward sweep restores one row at a time")
    for block, old, new in starts:
        _expect(ramp[::-1][block] * 4 < 3 * rows[new].upper, f"row {new} restoration")
        _expect(not ramp[::-1][block - 1] * 4 < 3 * rows[new].upper, f"row {new} restoration start")

    upper = rows[5].upper
    steady = reference.LevelSelector(rows, upper * 4 // 5)
    _expect(not blocks(steady, [upper * 4 // 5] * 100)[1], "no switching at stationary pitch")
    vibrato = reference.LevelSelector(rows, upper * 4 // 5)
    _expect(len(blocks(vibrato, [upper * 19 // 25, upper * 9 // 10] * 100)[1]) == 1
            and vibrato.current == 6, "boundary vibrato switches once")
    jump = reference.LevelSelector(rows, rows[3].upper // 2)
    jump.decide(rows[9].upper * 9 // 10)
    _expect(jump.current == reference.select_row(rows, rows[9].upper * 9 // 10) and jump.retiring is None,
            "multi-row jump adopts the safe row")
    fading = reference.LevelSelector(rows, rows[4].upper * 7 // 8)
    fading.decide(rows[4].upper * 7 // 8)
    _expect(fading.retiring == 4, "fade begins")
    fading.decide(rows[4].upper + 1)
    _expect(fading.retiring is None and fading.current == 5, "unsafe retiring row is dropped")


def _drift():
    increment = 1 << 24
    words, word = [], 0
    for step in range(1001):
        words.append(word)
        word = (word + increment + (1 << 20) * (1 if step % 2 else -1)) % reference.PHASE_PERIOD
    _expect(abs(scoring.carrier_drift(words, increment)) < 1e-9, "zero-mean deviation does not drift")
    faster = [(index * increment * 1005 // 1000) % reference.PHASE_PERIOD for index in range(1000)]
    _expect(abs(scoring.carrier_drift(faster, increment) - 0.005) < 1e-4, "half a percent is measured")
    _expect(scoring.carrier_drift([(-index * increment) % reference.PHASE_PERIOD for index in range(100)],
                                  -increment) < 1e-9, "signed increment drifts like unsigned")


@lru_cache(maxsize=None)
def _slide(start, end):
    """Increments, cycle windows and filtered reference of one pitch sweep."""
    increments = reference.sweep_increments(start, end, SLIDE_FRAMES)
    return increments, scoring.cycle_windows(increments, SLIDE_WINDOW_CYCLES), reference.acid_slide_reference(increments)


@lru_cache(maxsize=None)
def _anchor(hz):
    """Coherent bin, its increment and the filtered reference cycle score at an Acid anchor."""
    bin_index = scoring.coherent_bin(hz)
    increment = scoring.coherent_increment(bin_index)
    row = reference.BUILTIN_ROWS[reference.select_row(reference.BUILTIN_ROWS, increment)]
    frequency = reference.hz_for_increment(increment)
    cycle = reference.acid_cycle(frequency, row.harmonics)
    return bin_index, increment, scoring.score_cycle(scoring.coherent_signal(cycle, bin_index), bin_index)


def _acid_reference():
    for hz in ACID_ANCHOR_HZ:
        _expect(reference.acid_shape(hz) == {10.0: (-0.4, 1.25), 85.0: (0.0, 12.5), 1000.0: (0.5, 25.0)}[hz],
                f"{hz} Hz anchor shape")
    _expect(reference.acid_shape(1.0) == reference.acid_shape(10.0)
            and reference.acid_shape(5000.0) == reference.acid_shape(1000.0), "endpoint holds")
    for hz in ACID_ANCHOR_HZ:
        _, _, score = _anchor(hz)
        _expect(not scoring.acid_failures(score, score) and score.peak <= scoring.ACID_PEAK_LIMIT
                and abs(score.mean) < 1e-9, f"{hz} Hz reference cycle bounds")


def _words(frames=reference.GRID_POINTS):
    step = reference.PHASE_PERIOD // frames
    return [index * step for index in range(frames)]


def _triangle(phase):
    return 4 * (phase if phase <= 0.25 else 0.5 - phase if phase < 0.75 else phase - 1)


def _folded_waves(signals):
    for mode, analytic, limit in (("sine", lambda p: math.sin(2 * math.pi * p), scoring.SINE_ERROR_LIMIT),
                                  ("triangle", _triangle, TRIANGLE_ERROR_LIMIT)):
        error = scoring.max_abs_error(signals.folded(mode, _words()),
                                      [analytic(word / reference.PHASE_PERIOD) for word in _words()])
        _expect(error <= limit, f"production {mode} error {error}")
        print(f"  {mode} maximum error {error:.3g}")


def _reader(signals):
    generator = random.Random(RANDOM_SEED)
    cycle = [generator.randint(-32768, 32767) for _ in range(256)]
    boundary = [0, reference.PHASE_PERIOD - 1, reference.PHASE_PERIOD // 2] + [index << 24 for index in range(256)]
    words = boundary + [generator.getrandbits(32) for _ in range(20_000)]
    codes = signals.pcm16(cycle, words)
    error = scoring.max_abs_error(codes, [reference.read_cycle(cycle, word) for word in words])
    _expect(error <= scoring.PCM_CODE_TOLERANCE, f"production PCM16 reader error {error} codes")
    _expect(codes[3:259] == [float(code) for code in cycle], "exact sample positions")
    print(f"  PCM16 reader maximum error {error:.3g} codes")


def _bandlimited(signals):
    """MIDI 96 saw and pulses through the production span path against the ideal and filtered references."""
    bin_index = scoring.coherent_bin(MIDI_96_HZ)
    increments = [scoring.coherent_increment(bin_index)] * reference.GRID_POINTS
    index = reference.select_row(reference.BUILTIN_ROWS, increments[0])
    harmonics = reference.BUILTIN_ROWS[index].harmonics
    phases = [word / reference.PHASE_PERIOD for word in scoring.coherent_phase_words(bin_index)]
    for duty in (None, *MIDI_96_DUTIES):
        saw, pulse, _ = signals.spans(round((duty or 0.5) * reference.PHASE_PERIOD), increments)
        if duty is None:
            candidate, raw, filtered = (saw, [reference.ideal_saw(p) for p in phases],
                                        [reference.filtered_saw(p, harmonics) for p in phases])
        else:
            candidate, raw, filtered = (pulse, [reference.ideal_pulse(p, duty) for p in phases],
                                        [reference.filtered_pulse(p, duty, harmonics) for p in phases])
        scores = [scoring.score_cycle(signal, bin_index) for signal in (candidate, raw, filtered)]
        reduction = scoring.residual_reduction_db(scores[0], scores[1])
        level = scoring.decibels(scores[0].fundamental / scores[2].fundamental)
        label = "saw" if duty is None else f"{duty:.0%} pulse"
        _expect(reduction >= scoring.RESIDUAL_REDUCTION_DB_MINIMUM, f"{label} residual reduction {reduction:.1f} dB")
        _expect(abs(level) <= FUNDAMENTAL_TOLERANCE_DB, f"{label} fundamental {level:.2f} dB from the reference")
        print(f"  MIDI 96 {label}: row {index}, residual reduction {reduction:.1f} dB, fundamental {level:+.3f} dB")


def _builtin_rows(signals):
    physical = reference.coalesce(reference.BUILTIN_ROWS)
    generator = random.Random(RANDOM_SEED)
    words = [generator.getrandbits(32) for _ in range(256)]
    worst = 0.0
    for index, row in enumerate(physical):
        codes = reference.saw_codes(row)
        measured = signals.saw([index] * len(words), words)
        worst = max(worst, scoring.max_abs_error([sample * reference.PCM_UNIT_CODES for sample in measured],
                                                 [reference.read_cycle(codes, word) for word in words]))
    _expect(worst <= scoring.PCM_CODE_TOLERANCE, f"built-in row reader error {worst} codes")
    magnitudes = _decisions(physical)
    states = signals.levels(magnitudes)
    selector = reference.LevelSelector(physical, magnitudes[0])
    expected = []
    for magnitude in magnitudes:
        selector.decide(magnitude)
        fading = selector.retiring is not None
        expected.append((selector.current, selector.retiring if fading else 255, selector.progress if fading else 0))
        selector.advance(BLOCK_FRAMES)
    _expect(states == expected, "production selector differs from the model")
    print(f"  built-in rows: reader within {worst:.2g} codes; selector equals the model over {len(states)} decisions")


def _decisions(rows):
    """Rising and falling sweeps through every bound, boundary vibrato, stationary spans and multi-row jumps."""
    sweep = []
    magnitude = 1
    while magnitude < reference.INCREMENT_LIMIT:
        sweep.append(magnitude)
        magnitude = max(magnitude + 1, int(magnitude * SELECTOR_STEP))
    decisions = sweep + sweep[::-1]
    for row in rows[:-1]:
        decisions += [row.upper * 19 // 25, row.upper * 9 // 10] * 20 + [row.upper + 1, row.upper, row.upper - 1]
    decisions += [rows[3].upper // 2, rows[12].upper * 9 // 10, 0, reference.PHASE_PERIOD - 1, rows[8].upper]
    return decisions


def _blend(signals):
    rows = reference.BUILTIN_ROWS
    index = reference.select_row(rows, scoring.coherent_increment(scoring.coherent_bin(MIDI_96_HZ)))
    retiring, target = reference.saw_codes(rows[index]), reference.saw_codes(rows[index + 1])
    generator = random.Random(RANDOM_SEED)
    words = [generator.getrandbits(32) for _ in range(reference.FADE_FRAMES)]
    weights = reference.fade_weights()
    first, second = signals.pcm16(retiring, words), signals.pcm16(target, words)
    measured = [a * (1 - w) + b * w for a, b, w in zip(first, second, weights)]
    error = scoring.max_abs_error(measured, reference.blend_reference(retiring, target, words, weights))
    _expect(weights[0] == 0 and weights[-1] == 1 and error <= scoring.PCM_CODE_TOLERANCE, f"blend error {error}")
    print(f"  32-frame level blend maximum error {error:.3g} codes")


def _native_acid(signals):
    render = signals.acid

    for hz in ACID_ANCHOR_HZ:
        bin_index, increment, target = _anchor(hz)
        increments = [increment] * reference.GRID_POINTS
        native = render(increments)
        error = scoring.max_abs_error(native, reference.acid_render(increments))
        _expect(error <= SHAPE_ERROR_LIMIT, f"native shaper at {hz} Hz differs from the analytic shape by {error}")
        score = scoring.score_cycle(native, bin_index)
        print(f"  native Acid {hz:g} Hz: peak {score.peak:.3f}, mean {score.mean:+.4f}, fundamental "
              f"{scoring.decibels(score.fundamental / target.fundamental):+.2f} dB, midpoint error "
              f"{scoring.phase_error(score.crossing, target.crossing):.4f} cycle, "
              f"out-of-harmonic power {score.residual:.3g} (filtered reference {target.residual:.1g}); "
              f"misses {scoring.acid_failures(score, target) or 'none'}")
    for start, end in (SLIDE_HZ, SLIDE_HZ[::-1]):
        increments, spans, sweep = _slide(start, end)
        native = render(increments)
        error = scoring.max_abs_error(native, reference.acid_render(increments))
        _expect(error <= SHAPE_ERROR_LIMIT, f"native shaper sweep {start:g}-{end:g} Hz error {error}")
        target = scoring.window_scores(sweep, increments, spans)
        louder = scoring.window_scores([2 * sample for sample in sweep], increments, spans)
        _expect(len(spans) > 100 and not scoring.slide_failures(target, target)
                and {"peak", "fundamental"} <= scoring.slide_failures(louder, target).keys(),
                "slide scorer sensitivity")
        misses = scoring.slide_failures(scoring.window_scores(native, increments, spans), target)
        print(f"  native Acid slide {start:g} to {end:g} Hz: {len(spans)} windows of {SLIDE_WINDOW_CYCLES} cycles, "
              f"misses {misses or 'none'}")


def _acid_square(signals):
    """Band-limited Acid square at the anchors and MIDI 96 against the filtered reference and the unshaped-edge shaper."""
    for hz in (*ACID_ANCHOR_HZ, MIDI_96_HZ):
        bin_index, increment, target = _anchor(hz)
        increments = [increment] * reference.GRID_POINTS
        _, _, square = signals.spans(0, increments)
        score = scoring.score_cycle(square, bin_index)
        shaped = scoring.score_cycle(signals.acid(increments), bin_index)
        misses = scoring.acid_failures(score, target)
        _expect(not misses and score.residual <= shaped.residual,
                f"band-limited Acid at {hz:g} Hz misses {misses} or adds out-of-harmonic power")
        print(f"  band-limited Acid {hz:,.0f} Hz: peak {score.peak:.3f}, mean {score.mean:+.4f}, fundamental "
              f"{scoring.decibels(score.fundamental / target.fundamental):+.2f} dB, midpoint error "
              f"{scoring.phase_error(score.crossing, target.crossing):.4f} cycle, out-of-harmonic power "
              f"{score.residual:.3g} (shaper alone {shaped.residual:.3g}, filtered reference {target.residual:.1g}); "
              f"misses {misses or 'none'}")
    for start, end in (SLIDE_HZ, SLIDE_HZ[::-1]):
        increments, spans, sweep = _slide(start, end)
        _, _, square = signals.spans(0, increments)
        target = scoring.window_scores(sweep, increments, spans)
        misses = scoring.slide_failures(scoring.window_scores(square, increments, spans), target)
        _expect(not {"peak", "fundamental", "phase"} & misses.keys(),
                f"band-limited Acid slide {start:g}-{end:g} Hz misses {misses}")
        print(f"  band-limited Acid slide {start:g} to {end:g} Hz: {len(spans)} windows, misses {misses or 'none'}")


def run_references():
    _geometry()
    _transforms()
    _waves()
    _bank()
    _scorers()
    _acid_reference()
    _selector()
    _drift()
    print("PASS waveform references: row geometry, level selection, transforms, band-limited and analytic "
          "waves, bank rows, scorers, FM carrier drift and Acid shapes")


def _score_signals(*checks):
    WORK_DIRECTORY.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=WORK_DIRECTORY) as scratch:
        signals = Signals(scratch)
        for check in checks:
            check(signals)


def run_signals():
    run_references()
    _score_signals(_folded_waves, _reader, _bandlimited, _blend, _builtin_rows)
    print("PASS production oscillator signals: folded sine/triangle, PCM16 cycle reader, MIDI 96 band-limited "
          "saw and pulse and level blend against the binary64 references")


def run_acid():
    _score_signals(_native_acid, _acid_square)
    print("PASS production Acid signals: native and band-limited shapes against the binary64 references")


def run():
    run_signals()
    run_acid()
