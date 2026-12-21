# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Bounded sequencer audio plans and offline semantic measurements."""

from array import array
from dataclasses import dataclass
from functools import lru_cache
from itertools import accumulate
import io
import math
from pathlib import Path
from statistics import median
import wave

from slate_tools.common.files import sha256_file
from slate_tools.generation import scales
from slate_tools.generation.parameter_validation import AMP_ENVELOPE_ENGINES
from slate_tools.generation.parameters import inputs


SAMPLE_RATE_HZ = 48_000
CHANNEL_COUNT = 2
CAPTURE_PREROLL_SECONDS = 1.0
CAPTURE_TAIL_SECONDS = 1.5
RELEASE_BOUND_SECONDS = 0.35
SEMANTIC_ATTACK_SECONDS = 0.005
BASS_ATTACK_SECONDS = 0.018
SEMANTIC_RELEASE_SECONDS = 0.12
SEMANTIC_SLIDE_SECONDS = 0.09
LINEAR_GATE_PERCENT = 50
MAXIMUM_LOOPS = 16
SLIDE_WRAP_LOOPS = 16
MAXIMUM_TAKE_SECONDS = 20.0
MAXIMUM_CAMPAIGN_SECONDS = 20.0 * 60.0
MAXIMUM_INCONCLUSIVE_REPEATS = 2
EXPECTED_DEFAULT_TAKES = 34
ENVELOPE_WINDOW_SECONDS = 0.005
ENVELOPE_HOP_SECONDS = 0.0025
PITCH_WINDOW_SECONDS = 0.016
MOVING_PITCH_WINDOW_SECONDS = 0.010
MINIMUM_PITCH_WINDOW_PERIODS = 2.2
BASS_PITCH_SMOOTH_PERIODS = 0.25
BASS_PITCH_SMOOTH_MAX_SECONDS = 0.003
PITCH_PROBE_INSET_SECONDS = 0.012
BASS_SLIDE_PROBE_INSET_SECONDS = 0.020
EVENT_TIMING_TOLERANCE_SECONDS = 0.010
RELEASE_LEVEL_TOLERANCE_DB = 6.0
MINIMUM_ATTACK_RISE_DB = 4.0
MAXIMUM_CONNECTED_DIP_DB = 12.0
MAXIMUM_BASS_CONTINUITY_DIP_DB = 8.0
TAIL_SCORE_SECONDS = 0.35
MINIMUM_SIGNAL_DBFS = -55.0
MINIMUM_SIGNAL_ABOVE_NOISE_DB = 12.0
MINIMUM_RELEASE_DROP_DB = 12.0
MINIMUM_ACCENT_LEVEL_DB = 1.0
MINIMUM_ACCENT_HARMONIC_DB = 0.75
MAXIMUM_PLAIN_ACCENT_DELTA_DB = 1.25
MINIMUM_SLIDE_CONTROL_DELTA_CENTS = 90.0
ACCENT_COMPARISON_WINDOW_SECONDS = 0.030
ACCENT_COMPARISON_INSET_SECONDS = 0.032
ACCENT_REST_WINDOW_SECONDS = 0.022
ACCENT_REST_INSET_SECONDS = 0.012
MAXIMUM_ALIGNMENT_OFFSET_SECONDS = 0.120
MINIMUM_ALIGNMENT_REFERENCE_ATTACKS = 3
MINIMUM_ALIGNMENT_RISE_DB = 5.0
MAXIMUM_PITCH_ERROR_CENTS = 45.0
MAXIMUM_CAPTURE_PEAK = 0.98
USB_CLOCK_LOSS_SECONDS = 0.25
MIDI_CLOCKS_PER_QUARTER = 24
MIDI_CLOCK_STATUS = 0xF8
MIDI_START_STATUS = 0xFA
MIDI_STOP_STATUS = 0xFC
SECONDS_PER_MINUTE = 60
MAXIMUM_CLOCK_TEMPO_BPM = 300
MIDI_CLOCK_CAPTURE_TOLERANCE_SECONDS = 0.001
MIDI_CLOCK_MINIMUM_INTERVAL_SECONDS = (
    SECONDS_PER_MINUTE / (MAXIMUM_CLOCK_TEMPO_BPM * MIDI_CLOCKS_PER_QUARTER) -
    MIDI_CLOCK_CAPTURE_TOLERANCE_SECONDS
)
MIDI_CLOCK_LOSS_INTERVAL_RATIO = 1.5
TRACE_TIMESTAMP_TOLERANCE_SECONDS = 0.000001
PREROLL_NOISE_FRACTION = 0.8
NATIVE_GATE_FRACTIONS = {"fraction_1_16": 24 / 48, "fraction_1_8_triplet": 40 / 64}
ACID_T95_RESIDUAL = 0.05
ACID_SETTLE_SEMITONES = 0.001
ACID_MAXIMUM_T95_INTERVALS = 5
CENTS_PER_OCTAVE = 1200.0
SEMITONES_PER_OCTAVE = 12
CENTS_PER_SEMITONE = CENTS_PER_OCTAVE / SEMITONES_PER_OCTAVE
MIDI_REFERENCE_NOTE = 69
MIDI_REFERENCE_HZ = 440.0
MINIMUM_PITCH_HZ = 45.0
MAXIMUM_PITCH_HZ = 1_500.0
PITCH_ANALYSIS_RATE_HZ = 24_000
MINIMUM_PITCH_CORRELATION = 0.55
PITCH_PEAK_SCORE_MARGIN = 0.08
DB_FLOOR = -160.0
ENGINES = AMP_ENVELOPE_ENGINES
SEMANTIC_CASES = ("notes_rests_ties", "slide", "accent", "musical", "pitch_shape", "slide_wrap")
BASS_PHRASES = ("musical", "tie_wrap", "slide_wrap")
MUSICAL_CONTROLS = ("full", "slide_clear", "accent_clear")
BASS_ROOT = 48
BASS_TEMPO_BPM = 132
DIAGNOSTIC_ROOT = 60
INTERNAL_CLOCK = "internal"
MIDI_KEY_MAX = 127
IDENTITY_PITCH_SHAPE = {
    "pitch.transpose_octave": 0, "pitch.transpose_semitone": 0,
    "pitch.scale_root": "c", "pitch.scale": "chromatic",
}
# D Dorian, one octave down and two semitones up: 60/64/67 shape to 50/53/57, 64 through a lower-key tie.
PITCH_SHAPE = {
    "pitch.transpose_octave": -1, "pitch.transpose_semitone": 2,
    "pitch.scale_root": "d", "pitch.scale": "dorian",
}


@dataclass(frozen=True)
class PhraseStep:
    value: int | str
    accent: bool = False
    slide_out: bool = False

    @property
    def pitch(self):
        return self.value if isinstance(self.value, int) else None

    @property
    def kind(self):
        return "note" if self.pitch is not None else self.value


REST, TIE = PhraseStep("rest"), PhraseStep("tie")
PHRASES = {
    "notes_rests_ties": (TIE, PhraseStep(60), TIE, REST, PhraseStep(64), REST, PhraseStep(67), TIE),
    "slide": (
        PhraseStep(60, slide_out=True), PhraseStep(67, slide_out=True), PhraseStep(60), REST,
        PhraseStep(67, slide_out=True), PhraseStep(60), REST, PhraseStep(60),
    ),
    "accent": (
        PhraseStep(60), PhraseStep(60, accent=True), REST, PhraseStep(60),
        PhraseStep(60, accent=True), REST, PhraseStep(60), REST,
    ),
    "diagnostic": (
        PhraseStep(60, accent=True, slide_out=True), PhraseStep(60, slide_out=True),
        PhraseStep(67), TIE, PhraseStep(65, accent=True), REST, PhraseStep(60, slide_out=True),
        PhraseStep(72, accent=True, slide_out=True), PhraseStep(67), TIE,
        PhraseStep(65, accent=True, slide_out=True), PhraseStep(64), REST,
        PhraseStep(60, accent=True, slide_out=True), PhraseStep(67), REST,
    ),
    "musical": (
        PhraseStep(48), PhraseStep(48, slide_out=True), PhraseStep(60, accent=True, slide_out=True),
        TIE, PhraseStep(48, slide_out=True), REST, PhraseStep(36, slide_out=True),
        PhraseStep(48, accent=True), PhraseStep(55, slide_out=True), TIE, PhraseStep(48),
        PhraseStep(48, accent=True), REST, TIE, PhraseStep(55, slide_out=True),
        PhraseStep(60, accent=True, slide_out=True),
    ),
    # Seven C steps, then C-sharp sliding into step 1 of the next loop.
    "slide_wrap": (*(PhraseStep(48),) * 7, PhraseStep(49, slide_out=True)),
    "tie_wrap": (
        PhraseStep(48), REST, PhraseStep(36, slide_out=True), PhraseStep(43, accent=True),
        REST, PhraseStep(55), PhraseStep(48, accent=True, slide_out=True), TIE,
    ),
    # Sixteen sounding steps: C and C-sharp in three octaves, four accents and one slide.
    # Four identical quarters: every 4-step filter matrix cell plays the same notes with one accent.
    "filter_cell": (
        PhraseStep(48), PhraseStep(48, accent=True), PhraseStep(55), PhraseStep(36),
        PhraseStep(48), PhraseStep(48, accent=True), PhraseStep(55), PhraseStep(36),
        PhraseStep(48), PhraseStep(48, accent=True), PhraseStep(55), PhraseStep(36),
        PhraseStep(48), PhraseStep(48, accent=True), PhraseStep(55), PhraseStep(36),
    ),
    "filter_gain": (
        PhraseStep(48), PhraseStep(48, accent=True), PhraseStep(49), PhraseStep(36),
        PhraseStep(36, accent=True), PhraseStep(49, slide_out=True), PhraseStep(48), PhraseStep(60),
        PhraseStep(48), PhraseStep(49, accent=True), PhraseStep(36), PhraseStep(48),
        PhraseStep(61), PhraseStep(60, accent=True), PhraseStep(37), PhraseStep(36),
    ),
}


def _db(value):
    return DB_FLOOR if value <= 0.0 else 20.0 * math.log10(value)


def midi_hz(note):
    return MIDI_REFERENCE_HZ * 2.0 ** ((note - MIDI_REFERENCE_NOTE) / 12.0)


@lru_cache(maxsize=None)
def _scale_roots():
    definition, _ = inputs()
    parameter = next(row for row in definition["parameters"] if row["name"] == "pitch.scale_root")
    return {choice["name"]: choice["nrpn_code"] for choice in parameter["choices"]}


@lru_cache(maxsize=None)
def _scale_masks():
    return {scale["name"]: scale["mask"] for scale in scales.load()}


def shaped_pitch(shape, pitch):
    """Mirror of the firmware timbre pitch shape: transpose, clamp, then nearest scale key, lower on a tie."""
    key = pitch + scales.PITCH_CLASSES * shape["pitch.transpose_octave"] + shape["pitch.transpose_semitone"]
    key = min(max(key, 0), MIDI_KEY_MAX)
    root = _scale_roots()[shape["pitch.scale_root"]]
    mask = _scale_masks()[shape["pitch.scale"]]
    members = [candidate for candidate in range(MIDI_KEY_MAX + 1)
               if mask >> ((candidate - root) % scales.PITCH_CLASSES) & 1]
    return min(members, key=lambda candidate: (abs(candidate - key), candidate))


def _take(label, case, engine, *, mode="native", control="full", tempo_bpm=120,
          division="fraction_1_16", loops=2, active_timbre="a", clock="usb",
          phrase=None, root=DIAGNOSTIC_ROOT, pitch_shape=None):
    if not 1 <= loops <= MAXIMUM_LOOPS:
        raise ValueError("sequencer take loop count is outside its bound")
    return {
        **({"patch": dict(pitch_shape)} if pitch_shape else {}),
        "label": label,
        "case": case,
        "engine": engine,
        "mode": mode,
        "control": control,
        "tempo_bpm": tempo_bpm,
        "division": division,
        "loops": loops,
        "active_timbre": active_timbre,
        "clock": clock,
        "phrase": phrase or case,
        "root": root,
    }


def semantic_take_plan(case=None):
    """Return the fixed full campaign or every repeated take for one core case."""
    if case is not None and case not in SEMANTIC_CASES:
        raise ValueError(f"unknown semantic case: {case}")
    takes = []
    for engine in ENGINES:
        takes.extend((
            _take(f"notes_rests_ties_{engine}_linear", "notes_rests_ties", engine,
                  mode="linear", loops=3),
            _take(f"notes_rests_ties_{engine}_native", "notes_rests_ties", engine, loops=3),
            _take(f"slide_{engine}", "slide", engine),
            _take(f"accent_{engine}", "accent", engine),
        ))
        for control in MUSICAL_CONTROLS:
            takes.append(_take(f"musical_{engine}_{control}", "musical", engine,
                               control=control, tempo_bpm=BASS_TEMPO_BPM, root=BASS_ROOT, loops=3))
    wrap_takes = [
        _take(f"tie_wrap_{engine}", "musical", engine, tempo_bpm=BASS_TEMPO_BPM,
              loops=3, clock=INTERNAL_CLOCK, phrase="tie_wrap", root=BASS_ROOT)
        for engine in ENGINES
    ]
    if case == "slide_wrap":
        return tuple(_take(f"slide_wrap_acid_{clock}", "slide_wrap", "acid", tempo_bpm=BASS_TEMPO_BPM,
                           loops=SLIDE_WRAP_LOOPS, clock=clock, root=BASS_ROOT)
                     for clock in ("usb", INTERNAL_CLOCK))
    if case == "pitch_shape":
        return (
            _take("pitch_shape_sub_linear", "pitch_shape", "sub", mode="linear",
                  phrase="notes_rests_ties", pitch_shape=PITCH_SHAPE),
            _take("pitch_shape_acid_native", "pitch_shape", "acid",
                  phrase="notes_rests_ties", pitch_shape=PITCH_SHAPE),
        )
    if case is not None:
        return tuple(take for take in takes + wrap_takes if take["case"] == case)
    for engine in ENGINES:
        takes.extend((
            _take(f"combined_{engine}_120_triplet", "musical", engine,
                  division="fraction_1_8_triplet", loops=3, phrase="diagnostic"),
            _take(f"combined_{engine}_300_straight", "musical", engine,
                  tempo_bpm=300, loops=3, phrase="diagnostic"),
        ))
    takes.append(_take("clock_loss_reacquisition", "notes_rests_ties", "sub",
                       mode="linear", clock="usb_loss_reacquisition", loops=3))
    for engine in ENGINES:
        takes.append(_take(f"b_active_{engine}", "notes_rests_ties", engine,
                           active_timbre="b", loops=3))
    takes.extend(wrap_takes)
    if len(takes) != EXPECTED_DEFAULT_TAKES:
        raise AssertionError("default sequencer take plan has the wrong size")
    return tuple(takes)


def _step_quarters(division):
    values = {
        "fraction_1_16": 0.25,
        "fraction_1_8_triplet": 1.0 / 3.0,
    }
    try:
        return values[division]
    except KeyError as error:
        raise ValueError(f"unsupported audio-score division: {division}") from error


def phrase_for_take(take):
    phrase = PHRASES[take["phrase"]]
    return tuple(PhraseStep(step.value,
                            step.accent and take["control"] != "accent_clear",
                            step.slide_out and take["control"] != "slide_clear")
                 for step in phrase)


def attack_seconds(take):
    return BASS_ATTACK_SECONDS if take["phrase"] in BASS_PHRASES else SEMANTIC_ATTACK_SECONDS


def expected_timeline(take):
    """Build one loop-expanded event timeline relative to transport start."""
    phrase = phrase_for_take(take)
    step_seconds = (SECONDS_PER_MINUTE / take["tempo_bpm"]) * _step_quarters(take["division"])
    events = []
    loss_step = len(phrase) * take["loops"] // 2
    slide_pending = accent_latched = False
    for loop in range(take["loops"]):
        for index, step in enumerate(phrase):
            ordinal = loop * len(phrase) + index
            event_seconds = ordinal * step_seconds
            if take["clock"] == "usb_loss_reacquisition" and ordinal >= loss_step:
                event_seconds += USB_CLOCK_LOSS_SECONDS
            slide_in = step.kind == "note" and slide_pending
            if step.kind == "note":
                slide_pending, accent_latched = step.slide_out, step.accent
            elif step.kind == "rest":
                slide_pending = False
            next_kind = phrase[(index + 1) % len(phrase)].kind
            events.append({
                "time_seconds": event_seconds,
                "duration_seconds": step_seconds,
                "loop": loop + 1,
                "step": index + 1,
                "kind": step.kind,
                "pitch": None if step.pitch is None else shaped_pitch({**IDENTITY_PITCH_SHAPE, **take.get("patch", {})}, step.pitch),
                "slide": slide_in,
                "slide_out": step.slide_out,
                "accent": step.accent,
                "accent_latched": accent_latched,
                "holds_gate": next_kind == "tie" or (slide_pending and next_kind == "note"),
            })
    playback_seconds = len(phrase) * take["loops"] * step_seconds
    if take["clock"] == "usb_loss_reacquisition":
        playback_seconds += USB_CLOCK_LOSS_SECONDS
    total_seconds = (CAPTURE_PREROLL_SECONDS + playback_seconds + RELEASE_BOUND_SECONDS +
                     CAPTURE_TAIL_SECONDS)
    if total_seconds > take.get("capture_limit_seconds", MAXIMUM_TAKE_SECONDS):
        raise ValueError(f"take {take['label']} exceeds the capture duration bound")
    return {
        "events": events,
        "step_seconds": step_seconds,
        "playback_seconds": playback_seconds,
        "release_bound_seconds": RELEASE_BOUND_SECONDS,
        "capture_seconds": total_seconds,
    }


def expected_clock_times(take, timeline):
    """Place the deliberate clock gap inside the REST preceding the midpoint."""
    if take["clock"] == INTERNAL_CLOCK:
        return ()
    step_pulses = round(_step_quarters(take["division"]) * MIDI_CLOCKS_PER_QUARTER)
    pulse_count = len(timeline["events"]) * step_pulses
    pulse_seconds = timeline["step_seconds"] / step_pulses
    gap_at = pulse_count // 2 - step_pulses // 2
    return tuple(index * pulse_seconds +
                 (USB_CLOCK_LOSS_SECONDS if take["clock"] == "usb_loss_reacquisition" and
                  index >= gap_at else 0.0) for index in range(pulse_count))


def stop_time(take, timeline):
    """Stop after the last step and before the next loop's first tick."""
    pulse_seconds = SECONDS_PER_MINUTE / (take["tempo_bpm"] * MIDI_CLOCKS_PER_QUARTER)
    return timeline["playback_seconds"] - pulse_seconds / 2


def _clock_probe(take, timeline, midi):
    planned = expected_clock_times(take, timeline)
    source = take["clock"]
    internal = source == INTERNAL_CLOCK
    transport = "parameter" if internal else "realtime"
    commands = [(0.0, MIDI_START_STATUS), (stop_time(take, timeline), MIDI_STOP_STATUS)]
    boundaries = [midi[0], midi[-1]] if len(midi) >= 2 else []
    transport_matches = len(boundaries) == len(commands) and all(
        row.get("transport") == transport and row["status"] == status and
        abs(row["due_seconds"] - due) <= TRACE_TIMESTAMP_TOLERANCE_SECONDS and
        abs(row["sent_seconds"] - due) <= EVENT_TIMING_TOLERANCE_SECONDS and
        (not internal or row["acknowledged_seconds"] >= row["sent_seconds"])
        for row, (due, status) in zip(boundaries, commands))
    pulses = midi[1:-1]
    pulse_status_matches = all(row["status"] == MIDI_CLOCK_STATUS for row in pulses)
    deviations = [abs(row["sent_seconds"] - row["due_seconds"]) for row in pulses]
    short = long = 0
    previous_interval = None
    for first, second in zip(pulses, pulses[1:]):
        planned_interval = second["due_seconds"] - first["due_seconds"]
        interval = second["sent_seconds"] - first["sent_seconds"]
        if planned_interval > USB_CLOCK_LOSS_SECONDS:
            previous_interval = None
            continue
        short += interval < MIDI_CLOCK_MINIMUM_INTERVAL_SECONDS
        if previous_interval is not None:
            long += interval > previous_interval * MIDI_CLOCK_LOSS_INTERVAL_RATIO
        previous_interval = interval
    schedule_matches = pulse_status_matches and len(planned) == len(pulses) and all(
        abs(seconds - row["due_seconds"]) <= TRACE_TIMESTAMP_TOLERANCE_SECONDS
        for seconds, row in zip(planned, pulses))
    maximum_deviation = max(deviations, default=None)
    return {"source": source, "pulse_count": len(pulses), "schedule_matches": schedule_matches,
            "transport_matches": transport_matches,
            "short_intervals": short, "unplanned_loss_intervals": long,
            "maximum_send_deviation_seconds": maximum_deviation,
            "passed": (transport_matches and schedule_matches and not short and not long and
                       (internal or (maximum_deviation is not None and
                                     maximum_deviation <= EVENT_TIMING_TOLERANCE_SECONDS)))}


def _read_wav(path):
    """Decoded mono samples, rate and frame count. Repeated scores of one capture decode it once."""
    return _decode_wav(Path(path).read_bytes())


@lru_cache(maxsize=2)
def _decode_wav(data):
    with wave.open(io.BytesIO(data), "rb") as stream:
        channels = stream.getnchannels()
        width = stream.getsampwidth()
        rate = stream.getframerate()
        frames = stream.getnframes()
        raw = stream.readframes(frames)
    if rate != SAMPLE_RATE_HZ or channels != CHANNEL_COUNT or width not in (2, 3, 4):
        raise ValueError("sequencer capture format differs from 48 kHz stereo PCM")
    scale = float(1 << (width * 8 - 1))
    if width == 3:
        values = [int.from_bytes(raw[offset:offset + width], "little", signed=True)
                  for offset in range(0, len(raw), width)]
    else:
        values = array("h" if width == 2 else "i")
        values.frombytes(raw)
    mono = [(left + right) / (CHANNEL_COUNT * scale) for left, right in zip(values[0::2], values[1::2])]
    return mono, rate, frames


def _rms(samples):
    return math.sqrt(math.sumprod(samples, samples) / max(1, len(samples)))


def _window(samples, rate, center, seconds):
    radius = max(1, round(seconds * rate / 2.0))
    middle = round(center * rate)
    start, stop = max(0, middle - radius), min(len(samples), middle + radius)
    if stop - start < radius:
        raise ValueError("audio score window is outside the capture")
    return samples[start:stop]


def _envelope(samples, rate):
    width = round(ENVELOPE_WINDOW_SECONDS * rate)
    hop = round(ENVELOPE_HOP_SECONDS * rate)
    result = []
    for start in range(0, max(1, len(samples) - width + 1), hop):
        result.append((start / rate + ENVELOPE_WINDOW_SECONDS / 2.0,
                       _db(_rms(samples[start:start + width]))))
    return result


def _estimate_pitch(samples, rate):
    if _rms(samples) <= 10.0 ** (MINIMUM_SIGNAL_DBFS / 20.0):
        return None
    decimation = max(1, rate // PITCH_ANALYSIS_RATE_HZ)
    if decimation > 1:
        samples = [sum(samples[index:index + decimation]) / decimation
                   for index in range(0, len(samples) - decimation + 1, decimation)]
        rate /= decimation
    minimum_lag = max(2, int(rate / MAXIMUM_PITCH_HZ))
    maximum_lag = min(len(samples) // 2, int(rate / MINIMUM_PITCH_HZ))
    mean = math.fsum(samples) / len(samples)
    centered = [value - mean for value in samples]
    scores = []
    energy = [0.0, *accumulate(value * value for value in centered)]
    for lag in range(minimum_lag, maximum_lag + 1):
        numerator = math.sumprod(centered[:-lag], centered[lag:])
        denominator = math.sqrt(energy[-1 - lag] * (energy[-1] - energy[lag]))
        score = numerator / denominator if denominator else -1.0
        scores.append(score)
    peaks = []
    for index in range(1, len(scores) - 1):
        left, peak, right = scores[index - 1:index + 2]
        if peak >= MINIMUM_PITCH_CORRELATION and peak > left and peak >= right:
            delta = (left - right) / (2.0 * (left - 2.0 * peak + right))
            peaks.append((minimum_lag + index + delta, peak - (left - right) * delta / 4.0))
    if not peaks:
        return None
    # Choose the shortest well-supported period. A later peak can be a multiple.
    threshold = max(score for _, score in peaks) - PITCH_PEAK_SCORE_MARGIN
    return next(rate / lag for lag, score in peaks if score >= threshold)


@dataclass(frozen=True)
class PitchMotion:
    onset_seconds: float
    source_hz: float
    target_hz: float
    acid: bool

    @property
    def settle_seconds(self):
        if self.source_hz == self.target_hz:
            return self.onset_seconds
        duration = SEMANTIC_SLIDE_SECONDS
        if self.acid:
            span_semitones = 12.0 * abs(math.log2(self.target_hz / self.source_hz))
            intervals = (math.log(ACID_SETTLE_SEMITONES / span_semitones) /
                         math.log(ACID_T95_RESIDUAL))
            duration *= max(0.0, min(ACID_MAXIMUM_T95_INTERVALS, intervals))
        return self.onset_seconds + duration

    def frequency(self, seconds):
        if seconds >= self.settle_seconds:
            return self.target_hz
        fraction = max(0.0, seconds - self.onset_seconds) / SEMANTIC_SLIDE_SECONDS
        if self.acid:
            return self.target_hz * (self.source_hz / self.target_hz) ** (
                ACID_T95_RESIDUAL ** fraction)
        return self.source_hz + (self.target_hz - self.source_hz) * fraction


HELD_KEY_WINDOW_SECONDS = 0.04
HELD_KEY_HOP_SECONDS = 0.05
MINIMUM_HELD_KEY_SHARE = 0.15


def held_keys(path, start_seconds, stop_seconds):
    """Count in-tune pitch windows by nearest MIDI key; keys above the share threshold are dominant."""
    path = Path(path)
    samples, rate, _ = _read_wav(path)
    counts = {}
    voiced = 0
    width = round(HELD_KEY_WINDOW_SECONDS * rate)
    hop = round(HELD_KEY_HOP_SECONDS * rate)
    for start in range(round(start_seconds * rate), round(stop_seconds * rate) - width + 1, hop):
        frequency = _estimate_pitch(samples[start:start + width], rate)
        if frequency is None:
            continue
        exact = MIDI_REFERENCE_NOTE + SEMITONES_PER_OCTAVE * math.log2(frequency / MIDI_REFERENCE_HZ)
        key = round(exact)
        if abs(exact - key) * CENTS_PER_SEMITONE <= MAXIMUM_PITCH_ERROR_CENTS:
            counts[key] = counts.get(key, 0) + 1
            voiced += 1
    dominant = sorted(key for key, count in counts.items() if count >= MINIMUM_HELD_KEY_SHARE * voiced)
    return {"path": str(path), "sha256": sha256_file(path), "voiced_windows": voiced,
            "key_windows": {str(key): counts[key] for key in sorted(counts)}, "dominant_keys": dominant}


ONSET_HOP_SECONDS = 0.01
ONSET_CONFIRM_WINDOWS = 3


def first_held_key_time(path, keys, start_seconds, stop_seconds):
    """Return the start of the first run of in-tune pitch windows whose keys all lie in `keys`, or None."""
    samples, rate, _ = _read_wav(Path(path))
    width = round(HELD_KEY_WINDOW_SECONDS * rate)
    hop = round(ONSET_HOP_SECONDS * rate)
    run = []
    for start in range(round(start_seconds * rate), round(stop_seconds * rate) - width + 1, hop):
        frequency = _estimate_pitch(samples[start:start + width], rate)
        key = None
        if frequency is not None:
            exact = MIDI_REFERENCE_NOTE + SEMITONES_PER_OCTAVE * math.log2(frequency / MIDI_REFERENCE_HZ)
            if abs(exact - round(exact)) * CENTS_PER_SEMITONE <= MAXIMUM_PITCH_ERROR_CENTS:
                key = round(exact)
        run = run + [start] if key in keys else []
        if len(run) == ONSET_CONFIRM_WINDOWS:
            return run[0] / rate
    return None


def score_pitch_shape(identity_path, shaped_path, shape, start_seconds, stop_seconds, expected_keys=None):
    """The shaped take's dominant keys must equal the identity take's keys mapped through the pitch shape."""
    identity = held_keys(identity_path, start_seconds, stop_seconds)
    shaped = held_keys(shaped_path, start_seconds, stop_seconds)
    mapped = sorted({shaped_pitch({**IDENTITY_PITCH_SHAPE, **shape}, key) for key in identity["dominant_keys"]})
    passed = (bool(identity["dominant_keys"]) and shaped["dominant_keys"] == mapped and
              (expected_keys is None or identity["dominant_keys"] == sorted(expected_keys)))
    return {"shape": dict(shape), "window_seconds": [start_seconds, stop_seconds],
            "expected_keys": None if expected_keys is None else sorted(expected_keys),
            "identity": identity, "shaped": shaped, "expected_shaped_keys": mapped, "passed": passed}


def _articulations(take, timeline):
    events = timeline["events"]
    native = take["mode"] == "native"
    gate_fraction = (NATIVE_GATE_FRACTIONS[take["division"]] if native
                     else LINEAR_GATE_PERCENT / 100.0)
    release = None
    motion = None
    for event in events:
        time = event["time_seconds"]
        stop = time + event["duration_seconds"]
        connected = (release is not None and motion is not None and
                     (time <= release or math.isclose(time, release)))
        previous_release = release
        if event["kind"] == "note":
            target = midi_hz(event["pitch"])
            sliding = native and connected and event["slide"]
            if not sliding or target != motion.target_hz:
                source = motion.frequency(time) if sliding else target
                motion = PitchMotion(time, source, target, take["engine"] == "acid")
        if event["kind"] == "note" or (event["kind"] == "tie" and connected):
            release = stop if event["holds_gate"] else time + event["duration_seconds"] * gate_fraction
        yield connected, previous_release, release, motion


def _pitch_error(observed_hz, expected_hz):
    return (None if observed_hz is None
            else CENTS_PER_OCTAVE * math.log2(observed_hz / expected_hz))


def _pitch_window_seconds(seconds, motion, release):
    moving = seconds < min(motion.settle_seconds, release)
    expected = motion.frequency(min(seconds, release))
    base = MOVING_PITCH_WINDOW_SECONDS if moving else PITCH_WINDOW_SECONDS
    return max(base, MINIMUM_PITCH_WINDOW_PERIODS / max(expected, MINIMUM_PITCH_HZ))


def _pitch_smoothing_seconds(frequency):
    return min(BASS_PITCH_SMOOTH_MAX_SECONDS, BASS_PITCH_SMOOTH_PERIODS / frequency)


def _pitch_probe(samples, rate, origin, seconds, motion, release):
    width = _pitch_window_seconds(seconds, motion, release)
    expected = motion.frequency(min(seconds, release))
    if seconds < min(motion.settle_seconds, release) and width > MOVING_PITCH_WINDOW_SECONDS:
        # Center both passes on the probe. Fast changes in upper harmonics obscure the bass period.
        span = round(_pitch_smoothing_seconds(expected) * rate)
        window = _window(samples, rate, origin + seconds, width + 2 * span / rate)
        for _ in range(2):
            sums = list(accumulate(window, initial=0.0))
            window = [(right - left) / span for left, right in zip(sums, sums[span:])]
    else:
        window = _window(samples, rate, origin + seconds, width)
    observed = _estimate_pitch(window, rate)
    cents = _pitch_error(observed, expected)
    # Bound the pitch error from one take offset and the clock/capture timing uncertainty.
    earliest, latest = (motion.frequency(min(seconds + direction *
                                             EVENT_TIMING_TOLERANCE_SECONDS, release))
                        for direction in (-1, 1))
    uncertainty = max(abs(_pitch_error(bound, expected)) for bound in (earliest, latest))
    tolerance = MAXIMUM_PITCH_ERROR_CENTS + uncertainty
    return {"time_seconds": seconds, "window_seconds": width,
            "expected_hz": expected, "pitch_hz": observed,
            "pitch_error_cents": cents, "tolerance_cents": tolerance,
            "passed": cents is not None and abs(cents) <= tolerance}


def _slide_probes(samples, rate, origin, time, stop, release, motion, early_inset):
    moving_until = min(motion.settle_seconds, release)
    early_width = _pitch_window_seconds(time, motion, release)
    early_radius = early_width / 2
    if time < moving_until and early_width > MOVING_PITCH_WINDOW_SECONDS:
        early_radius += _pitch_smoothing_seconds(motion.frequency(time))
    early = time + max(early_inset, early_radius)
    end = min(release, stop)
    late = max(early, end - max(PITCH_PROBE_INSET_SECONDS,
                                _pitch_window_seconds(end, motion, release) / 2))
    probes = [_pitch_probe(samples, rate, origin, early, motion, release)]
    if late > early:
        probes.append(_pitch_probe(samples, rate, origin, late, motion, release))
    held_inset = max(PITCH_PROBE_INSET_SECONDS,
                     _pitch_window_seconds(moving_until, motion, release) / 2)
    held = moving_until + held_inset
    if held > late and held <= stop - held_inset:
        probes.append(_pitch_probe(samples, rate, origin, held, motion, release))
    return probes


def _level(samples, rate, center, seconds=ENVELOPE_WINDOW_SECONDS):
    return _db(_rms(_window(samples, rate, center, seconds)))


def _note_articulation(audible, connected, dip_db, before_db, level_db, threshold_db,
                       maximum_dip_db=MAXIMUM_CONNECTED_DIP_DB):
    if connected:
        continuous = dip_db >= max(threshold_db, min(before_db, level_db) - maximum_dip_db)
        return audible, continuous
    return audible and level_db - dip_db >= MINIMUM_ATTACK_RISE_DB, None


def _boundary_minimum(envelope, center, before_db):
    return min((level for seconds, level in envelope
                if abs(seconds - center) <= EVENT_TIMING_TOLERANCE_SECONDS), default=before_db)


def _rest_probe(samples, rate, origin, stop, release, threshold):
    center = stop - PITCH_PROBE_INSET_SECONDS
    level = _level(samples, rate, origin + center)
    allowed = threshold
    if release is not None:
        # Include timing uncertainty and the early edge of the energy window.
        elapsed = center - release - EVENT_TIMING_TOLERANCE_SECONDS - ENVELOPE_WINDOW_SECONDS / 2
        remaining = max(0.0, 1.0 - elapsed / SEMANTIC_RELEASE_SECONDS)
        if remaining > 0.0:
            reference = _level(samples, rate, origin + release - PITCH_PROBE_INSET_SECONDS,
                               PITCH_WINDOW_SECONDS)
            allowed = max(threshold, reference + _db(remaining ** 2) + RELEASE_LEVEL_TOLERANCE_DB)
    return {"level_dbfs": level, "allowed_level_dbfs": allowed,
            "release_seconds": release, "passed": level < allowed}


def _harmonic_energy(samples):
    if len(samples) < 2:
        return 0.0
    return _rms([right - left for left, right in zip(samples, samples[1:])])


def _accent_features(samples, rate, center, kind):
    if kind != "rest":
        window = _window(samples, rate, center + ACCENT_COMPARISON_INSET_SECONDS,
                         ACCENT_COMPARISON_WINDOW_SECONDS)
        return {"level_dbfs": _db(_rms(window)), "harmonic_dbfs": _db(_harmonic_energy(window))}
    # Taper the short release window to reduce phase sensitivity as the signal decays.
    window = _window(samples, rate, center + ACCENT_REST_INSET_SECONDS, ACCENT_REST_WINDOW_SECONDS)
    weights = [0.5 - 0.5 * math.cos(math.tau * index / (len(window) - 1))
               for index in range(len(window))]
    weight = math.fsum(weights)
    level = math.fsum(value * value * taper for value, taper in zip(window, weights))
    harmonics = math.fsum((right - left) ** 2 * taper
                          for left, right, taper in zip(window, window[1:], weights))
    return {"level_dbfs": _db(math.sqrt(level / weight)),
            "harmonic_dbfs": _db(math.sqrt(harmonics / weight))}


def _alignment_offsets(envelope, threshold_db, events, articulations,
                       maximum_offset_seconds=MAXIMUM_ALIGNMENT_OFFSET_SECONDS):
    attacks = []
    rising_attacks = []
    active = False
    previous_level = DB_FLOOR
    for time, level_db in envelope:
        above_threshold = level_db >= threshold_db
        if above_threshold and not active:
            attacks.append(time)
        if above_threshold and level_db - previous_level >= MINIMUM_ALIGNMENT_RISE_DB:
            rising_attacks.append(time)
        active = above_threshold
        previous_level = level_db
    first = next(event for event in events if event["kind"] == "note")
    expected = CAPTURE_PREROLL_SECONDS + first["time_seconds"]
    offset = next((time - expected for time in attacks
                   if abs(time - expected) <= maximum_offset_seconds), None)
    if offset is None:
        return None, None
    references = []
    for event, (_, previous_release, _, _) in zip(events, articulations):
        time = event["time_seconds"]
        if event["kind"] != "note" or previous_release is None:
            continue
        released_for = time - previous_release
        if released_for < SEMANTIC_RELEASE_SECONDS / 2:
            continue
        landmarks = (attacks if released_for >= SEMANTIC_RELEASE_SECONDS + ENVELOPE_WINDOW_SECONDS
                     else rising_attacks)
        expected = CAPTURE_PREROLL_SECONDS + time
        candidates = [attack - expected for attack in landmarks
                      if abs(attack - expected) <= maximum_offset_seconds]
        if candidates:
            references.append(candidates)
    if len(references) < MINIMUM_ALIGNMENT_REFERENCE_ATTACKS:
        return offset, None

    def matching_attacks(candidate):
        nearest = [min(reference, key=lambda value: abs(value - candidate))
                   for reference in references]
        return [value for value in nearest if abs(value - candidate) <= EVENT_TIMING_TOLERANCE_SECONDS]

    best = max((matching_attacks(candidate) for reference in references for candidate in reference),
               key=lambda values: (len(values), -abs(median(values) - offset)))
    return offset, median(best) if len(best) >= MINIMUM_ALIGNMENT_REFERENCE_ATTACKS else None


@dataclass(frozen=True)
class AlignedCapture:
    samples: list
    rate: int
    frames: int
    envelope: list
    noise_db: float
    signal_threshold_db: float
    alignment_offset: float | None
    later_offset: float | None
    aligned: bool
    origin: float
    articulations: tuple


def align_capture(path, take, timeline, maximum_offset_seconds=MAXIMUM_ALIGNMENT_OFFSET_SECONDS):
    """Read a capture and locate the take origin from its first note attack."""
    samples, rate, frames = _read_wav(Path(path))
    if frames / rate < timeline["capture_seconds"] - ENVELOPE_WINDOW_SECONDS:
        raise ValueError("sequencer capture is truncated")
    envelope = _envelope(samples, rate)
    preroll = samples[:round(CAPTURE_PREROLL_SECONDS * rate * PREROLL_NOISE_FRACTION)]
    noise_db = _db(_rms(preroll))
    signal_threshold_db = max(MINIMUM_SIGNAL_DBFS, noise_db + MINIMUM_SIGNAL_ABOVE_NOISE_DB)
    articulations = tuple(_articulations(take, timeline))
    alignment_offset, later_offset = _alignment_offsets(
        envelope, signal_threshold_db, timeline["events"], articulations, maximum_offset_seconds)
    aligned = (alignment_offset is not None and
               (later_offset is None or
                abs(alignment_offset - later_offset) <= EVENT_TIMING_TOLERANCE_SECONDS))
    origin = CAPTURE_PREROLL_SECONDS + (alignment_offset if alignment_offset is not None else 0.0)
    return AlignedCapture(samples, rate, frames, envelope, noise_db, signal_threshold_db,
                          alignment_offset, later_offset, aligned, origin, articulations)


def score_take(path, take, *, midi, capture_origin_seconds=0.0):
    """Measure one capture against its single unwarped event timeline."""
    path = Path(path)
    timeline = expected_timeline(take)
    capture = align_capture(path, take, timeline)
    samples, rate, frames = capture.samples, capture.rate, capture.frames
    seconds = frames / rate
    envelope, noise_db = capture.envelope, capture.noise_db
    signal_threshold_db = capture.signal_threshold_db
    events = timeline["events"]
    articulations = capture.articulations
    alignment_offset, later_offset = capture.alignment_offset, capture.later_offset
    aligned, origin = capture.aligned, capture.origin
    event_rows = []
    pitch_errors = []
    accent_levels, plain_levels = [], []
    accent_harmonics, plain_harmonics = [], []
    onset_failures = continuity_failures = silence_failures = pitch_failures = 0
    slide_rows = []
    musical = take["phrase"] in BASS_PHRASES
    attack = attack_seconds(take)
    for event, articulation in zip(events, articulations):
        connected, previous_release, release, motion = articulation
        time = event["time_seconds"]
        stop = time + event["duration_seconds"]
        center = origin + time
        row = {key: event[key] for key in ("time_seconds", "loop", "step", "kind", "pitch",
                                          "slide", "slide_out", "accent", "accent_latched")}
        if event["kind"] == "note":
            before_db = _level(samples, rate, center - PITCH_PROBE_INSET_SECONDS)
            gate_midpoint = (attack + release - time) / 2
            early = time + min(gate_midpoint, 2 * PITCH_PROBE_INSET_SECONDS)
            window = _window(samples, rate, origin + early, PITCH_WINDOW_SECONDS)
            level_db = _db(_rms(window))
            audible = level_db >= signal_threshold_db
            dip = _boundary_minimum(envelope, center, before_db)
            maximum_dip = (MAXIMUM_BASS_CONTINUITY_DIP_DB if musical and event["step"] == 1
                           else MAXIMUM_CONNECTED_DIP_DB)
            onset, continuous = _note_articulation(
                audible, connected, dip, before_db, level_db, signal_threshold_db, maximum_dip)
            if not onset:
                onset_failures += 1
            if continuous is False:
                continuity_failures += 1
            sliding = connected and event["slide"]
            moving = sliding and time < motion.settle_seconds
            steady_at = max(early, motion.settle_seconds + PITCH_PROBE_INSET_SECONDS)
            if not moving or steady_at <= min(stop, release) - (
                    _pitch_window_seconds(steady_at, motion, release) / 2):
                probe = _pitch_probe(samples, rate, origin, steady_at, motion, release)
                if not probe["passed"]:
                    pitch_failures += 1
                if probe["pitch_error_cents"] is not None:
                    pitch_errors.append(abs(probe["pitch_error_cents"]))
                row["steady_pitch"] = probe
            harmonic_db = _db(_harmonic_energy(window))
            (accent_levels if event["accent"] else plain_levels).append(level_db)
            (accent_harmonics if event["accent"] else plain_harmonics).append(harmonic_db)
            row.update(level_dbfs=level_db, before_dbfs=before_db, boundary_minimum_dbfs=dip,
                       harmonic_dbfs=harmonic_db, audible=audible, onset=onset,
                       connected=connected, continuous=continuous,
                       gate_release_seconds=release)
            if sliding:
                early_inset = BASS_SLIDE_PROBE_INSET_SECONDS if musical and moving else PITCH_PROBE_INSET_SECONDS
                probes = _slide_probes(samples, rate, origin, time, stop, release, motion, early_inset)
                slide_rows.append({"time_seconds": time, "loop": event["loop"], "step": event["step"],
                                   "source_hz": motion.frequency(time),
                                   "destination_hz": motion.target_hz, "motion_expected": moving,
                                   "gate_release_seconds": release, "probes": probes,
                                   "passed": continuous and all(probe["passed"] for probe in probes)})
        elif event["kind"] == "tie":
            if connected:
                probe_time = time + min(event["duration_seconds"], release - time) / 2
                level_db = _level(samples, rate, origin + probe_time)
                probe = _pitch_probe(samples, rate, origin, probe_time, motion, release)
                continuous = level_db >= signal_threshold_db and probe["passed"]
                row.update(level_dbfs=level_db, tied_pitch=probe)
                if musical:
                    before_db = _level(samples, rate, center - PITCH_PROBE_INSET_SECONDS)
                    dip = _boundary_minimum(envelope, center, before_db)
                    _, retained_gate = _note_articulation(
                        True, True, dip, before_db, level_db, signal_threshold_db,
                        MAXIMUM_BASS_CONTINUITY_DIP_DB)
                    continuous = continuous and retained_gate
                    row.update(before_dbfs=before_db, boundary_minimum_dbfs=dip)
            else:
                probe = _rest_probe(samples, rate, origin, stop, previous_release,
                                    signal_threshold_db)
                continuous = probe["passed"]
                row.update(probe)
            if not continuous:
                continuity_failures += 1
            row.update(continuous=continuous, cold=not connected)
        elif event["kind"] == "rest":
            probe = _rest_probe(samples, rate, origin, stop, previous_release, signal_threshold_db)
            if not probe["passed"]:
                silence_failures += 1
            row.update(probe)
        if take["phrase"] == "musical" and (event["kind"] != "tie" or connected):
            row["accent_features"] = _accent_features(samples, rate, center, event["kind"])
        event_rows.append(row)
    loop_entries = []
    if musical:
        slides_by_time = {row["time_seconds"]: row for row in slide_rows}
        for row in event_rows:
            if row["step"] != 1:
                continue
            slide = slides_by_time.get(row["time_seconds"])
            passed = (slide["passed"] if row["slide"] else
                      row["onset"] and not row["connected"] and row["steady_pitch"]["passed"])
            loop_entries.append({"loop": row["loop"], "time_seconds": row["time_seconds"],
                                 "cold_start": row["loop"] == 1, "connected": row["connected"],
                                 "slide_in": row["slide"], "pitch": row["pitch"], "passed": passed})
    clock_gap_level_dbfs = None
    if take["clock"] == "usb_loss_reacquisition":
        resume = timeline["events"][len(timeline["events"]) // 2]["time_seconds"]
        clock_gap_level_dbfs = _level(samples, rate, origin + resume - PITCH_PROBE_INSET_SECONDS)
    tail = samples[max(0, len(samples) - round(TAIL_SCORE_SECONDS * rate)):]
    active_levels = [row["level_dbfs"] for row in event_rows
                     if row["kind"] == "note" and row.get("audible")]
    active_db = sum(active_levels) / len(active_levels) if active_levels else DB_FLOOR
    tail_db = _db(_rms(tail))
    peak = max((abs(value) for value in samples), default=0.0)
    release_drop_db = active_db - tail_db
    accent_level_db = (sum(accent_levels) / len(accent_levels) -
                       sum(plain_levels) / len(plain_levels)) if accent_levels and plain_levels else None
    accent_harmonic_db = (sum(accent_harmonics) / len(accent_harmonics) -
                          sum(plain_harmonics) / len(plain_harmonics)) \
        if accent_harmonics and plain_harmonics else None
    checks = {
        "alignment": aligned,
        "onsets": onset_failures == 0,
        "continuity": continuity_failures == 0,
        "rests": (silence_failures == 0 and
                  (clock_gap_level_dbfs is None or clock_gap_level_dbfs < signal_threshold_db)),
        "release": tail_db < signal_threshold_db and release_drop_db >= MINIMUM_RELEASE_DROP_DB,
        "pitch": bool(pitch_errors) and pitch_failures == 0,
        "slide": all(row["passed"] for row in slide_rows),
        "accent": take["case"] != "accent" or (accent_level_db >= MINIMUM_ACCENT_LEVEL_DB and
                                                  accent_harmonic_db >= MINIMUM_ACCENT_HARMONIC_DB),
        "peak": peak < MAXIMUM_CAPTURE_PEAK,
    }
    if loop_entries:
        checks["loop_entries"] = all(row["passed"] for row in loop_entries)
    clock = _clock_probe(take, timeline, midi)
    checks["clock_stimulus"] = clock["passed"]
    if peak == 0.0:
        reason = "capture contains only digital silence"
    elif not checks["alignment"]:
        reason = ("alignment offset unavailable or outside tolerance" if alignment_offset is None else
                  "first attack disagrees with the later alignment reference")
    elif not clock["passed"]:
        reason = "transport or clock trace differs from the required stimulus"
    else:
        reason = next((f"{name} check failed" for name, passed in checks.items() if not passed), None)
    inconclusive = not checks["alignment"] or not clock["passed"]
    return {
        "path": str(path),
        "sha256": sha256_file(path),
        "frames": frames,
        "seconds": seconds,
        "capture_origin_seconds": capture_origin_seconds,
        "alignment_offset_seconds": alignment_offset,
        "later_alignment_offset_seconds": later_offset,
        "alignment_tolerance_seconds": MAXIMUM_ALIGNMENT_OFFSET_SECONDS,
        "noise_dbfs": noise_db,
        "signal_threshold_dbfs": signal_threshold_db,
        "active_dbfs": active_db,
        "tail_dbfs": tail_db,
        "release_drop_db": release_drop_db,
        "peak": peak,
        "maximum_pitch_error_cents": max(pitch_errors) if pitch_errors else None,
        "accent_level_delta_db": accent_level_db,
        "accent_harmonic_delta_db": accent_harmonic_db,
        "events": event_rows,
        "slides": slide_rows,
        "loop_entries": loop_entries,
        "clock": clock,
        "clock_gap_level_dbfs": clock_gap_level_dbfs,
        "health": {"onset_failures": onset_failures, "pitch_failures": pitch_failures,
                   "continuity_failures": continuity_failures,
                   "rest_failures": silence_failures},
        "checks": checks,
        "inconclusive": inconclusive,
        "reason": reason,
        "passed": not inconclusive and all(checks.values()),
    }


def _musical_contrasts(full, slide_clear, accent_clear):
    slide_rows = []
    slide_control_events = {(row["loop"], row["step"]): row for row in slide_clear["events"]}
    for slide in full["slides"]:
        probe = slide["probes"][0]
        target = slide["destination_hz"]
        expected_delta = _pitch_error(probe["expected_hz"], target)
        if abs(expected_delta) < MINIMUM_SLIDE_CONTROL_DELTA_CENTS:
            continue
        control = slide_control_events[slide["loop"], slide["step"]]
        control_hz = control["steady_pitch"]["pitch_hz"]
        delta = _pitch_error(probe["pitch_hz"], control_hz) if control_hz is not None else None
        slide_rows.append({"loop": slide["loop"], "step": slide["step"], "delta_cents": delta,
                           "passed": (delta is not None and
                                      delta * math.copysign(1, expected_delta) >=
                                      MINIMUM_SLIDE_CONTROL_DELTA_CENTS)})

    accent_rows = []
    for event, control in zip(full["events"], accent_clear["events"], strict=True):
        accented = event["accent_latched"]
        if "accent_features" not in event or (event["kind"] == "rest" and not accented):
            continue
        features, reference = event["accent_features"], control["accent_features"]
        level = features["level_dbfs"] - reference["level_dbfs"]
        harmonic = features["harmonic_dbfs"] - reference["harmonic_dbfs"]
        minimum_level = 0.0 if event["kind"] == "rest" else MINIMUM_ACCENT_LEVEL_DB
        passed = (level >= minimum_level and harmonic >= MINIMUM_ACCENT_HARMONIC_DB if accented
                  else abs(level) <= MAXIMUM_PLAIN_ACCENT_DELTA_DB)
        accent_rows.append({"loop": event["loop"], "step": event["step"], "kind": event["kind"],
                            "connected": event.get("connected", event["kind"] == "tie"),
                            "accent_latched": accented, "level_delta_db": level,
                            "harmonic_delta_db": harmonic, "passed": passed})
    return {"slides": slide_rows, "accent": accent_rows,
            "passed": bool(slide_rows and accent_rows) and
            all(row["passed"] for row in slide_rows + accent_rows)}


def score_musical_controls(cases):
    """Apply the same matched-control verdict to live and disconnected scores."""
    for row in cases:
        take = row["take"]
        if take["phrase"] != "musical" or take["control"] != "full" or "score" not in row:
            continue
        matched_keys = set(take) - {"label", "control"}
        controls = {other["take"]["control"]: other.get("score")
                    for other in cases
                    if all(other["take"][key] == take[key] for key in matched_keys)}
        score = row["score"]
        if all(control in controls and controls[control] is not None and controls[control]["passed"]
               for control in MUSICAL_CONTROLS):
            comparison = _musical_contrasts(score, controls["slide_clear"], controls["accent_clear"])
        else:
            comparison = {"passed": False, "reason": "a matched musical take is missing or failed"}
        score["musical_controls"] = comparison
        score["checks"]["musical_controls"] = comparison["passed"]
        if not comparison["passed"]:
            score["reason"] = score["reason"] or comparison.get("reason", "matched musical controls failed")
            score["passed"] = row["passed"] = False


def rescore_report(report):
    """Score the retained WAVs and MIDI stimulus from a live report."""
    scored = []
    for row in report.get("cases", ()):
        take = row.get("take")
        audio = row.get("audio", {})
        path = audio.get("path")
        attempts = row.get("attempts", ())
        if take is None or path is None or not attempts or "midi" not in attempts[-1]:
            raise ValueError("sequencer report case lacks take, WAV identity or MIDI trace")
        score = score_take(path, take, capture_origin_seconds=audio["origin_seconds"],
                           midi=attempts[-1]["midi"])
        scored.append({"take": take, "score": score, "passed": score["passed"]})
    score_musical_controls(scored)
    return [row["score"] for row in scored]
