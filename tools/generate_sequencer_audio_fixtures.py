# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Generate deterministic independent WAVs for sequencer audio checks."""

import argparse
import io
import math
from pathlib import Path
import sys
import wave

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit("Run with the pinned Python using -I -S")
sys.path.insert(0, str(Path(__file__).resolve().parent))

from slate_tools.common.paths import ROOT
from slate_tools.device.sequencer_audio import (
    BASS_PHRASES,
    CAPTURE_PREROLL_SECONDS,
    CHANNEL_COUNT,
    SAMPLE_RATE_HZ,
    attack_seconds,
    expected_timeline,
    midi_hz,
    semantic_take_plan,
)


FIXTURE_DIRECTORY = ROOT / "tests/fixtures/sequencer_audio"
PCM_SCALE = 32_767
BASE_AMPLITUDE = 0.10
ACCENT_AMPLITUDE_SCALE = 1.45
PLAIN_HARMONIC_SCALE = 0.03
ACCENT_HARMONIC_SCALE = 0.28
SLIDE_T95_SECONDS = 0.09
RELEASE_SECONDS = 0.12
STRAIGHT_GATE_FRACTION = 24.0 / 48.0
TRIPLET_GATE_FRACTION = 40.0 / 64.0
FIXTURE_NAMES = (
    "valid_reference",
    "note_as_tie",
    "zero_time_slide",
    "same_pitch_slide",
    "pitch_c5",
    "missing_pitch",
    "wrong_pitch",
    "standalone_slide",
    "fast_acid_music",
    "musical_full",
    "musical_slide_clear",
    "musical_accent_clear",
    "plain_as_accented",
    "missing_release",
    "truncated_capture",
)


def fixture_take(name):
    label = {
        "valid_reference": "accent_sub",
        "note_as_tie": "notes_rests_ties_sub_linear",
        "zero_time_slide": "slide_sub",
        "same_pitch_slide": "tie_wrap_sub",
        "pitch_c5": "combined_sub_120_triplet",
        "missing_pitch": "combined_sub_120_triplet",
        "wrong_pitch": "combined_sub_120_triplet",
        "standalone_slide": "slide_sub",
        "fast_acid_music": "combined_acid_300_straight",
        "slide_wrap": "slide_wrap_acid_internal",
        "musical_full": "musical_sub_full",
        "musical_slide_clear": "musical_sub_slide_clear",
        "musical_accent_clear": "musical_sub_accent_clear",
        "plain_as_accented": "accent_sub",
        "missing_release": "notes_rests_ties_sub_linear",
        "truncated_capture": "notes_rests_ties_sub_linear",
    }[name]
    take = next(row for row in (*semantic_take_plan(), *semantic_take_plan("slide_wrap"))
                if row["label"] == label)
    if take["phrase"] not in BASS_PHRASES:
        take["loops"] = 1
    if name in ("pitch_c5", "missing_pitch", "wrong_pitch"):
        take["control"] = "slide_clear"
    return take


def _gate_fraction(take):
    if take["mode"] == "native" and take["division"] == "fraction_1_8_triplet":
        return TRIPLET_GATE_FRACTION
    return STRAIGHT_GATE_FRACTION


def _envelope_value(stage, stage_start, start_value, seconds, attack):
    if stage == "attack":
        return min(1.0, max(0.0, (seconds - stage_start) / attack))
    if stage == "release":
        progress = min(1.0, max(0.0, (seconds - stage_start) / RELEASE_SECONDS))
        return start_value * (1.0 - progress) ** 2
    if stage == "sustain":
        return 1.0
    return 0.0


def _render(name, *, fault=None, fault_loops=None):
    take = fixture_take(name)
    attack = attack_seconds(take)
    timeline = expected_timeline(take)
    duration = timeline["capture_seconds"]
    if name == "truncated_capture":
        duration -= 0.75
    frames = round(duration * SAMPLE_RATE_HZ)
    events = timeline["events"]
    gate_fraction = _gate_fraction(take)

    event_index = 0
    gate_open = False
    release_deadline = None
    outgoing_slide = False
    current_pitch = None
    current_frequency = 0.0
    slide_started = None
    slide_source_hz = 0.0
    slide_target_hz = 0.0
    accented = False
    envelope_stage = "inactive"
    envelope_started = 0.0
    envelope_start_value = 0.0
    phase = 0.0
    output = bytearray()

    def pitch_at(seconds):
        if slide_started is None:
            return current_frequency
        elapsed = max(0.0, seconds - slide_started)
        if take["engine"] == "acid":
            remaining = math.exp(-math.log(20.0) * elapsed / SLIDE_T95_SECONDS)
            return slide_target_hz * (slide_source_hz / slide_target_hz) ** remaining
        movement = min(1.0, elapsed / SLIDE_T95_SECONDS)
        return slide_source_hz + (slide_target_hz - slide_source_hz) * movement

    def freeze_pitch(seconds):
        nonlocal current_frequency, slide_started
        current_frequency = pitch_at(seconds)
        slide_started = None

    def begin_release(seconds):
        nonlocal envelope_stage, envelope_started, envelope_start_value, gate_open
        if not gate_open:
            return
        envelope_start_value = _envelope_value(
            envelope_stage, envelope_started, envelope_start_value, seconds, attack)
        envelope_started = seconds
        envelope_stage = "release" if envelope_start_value > 0.0 else "inactive"
        gate_open = False
        freeze_pitch(seconds)

    def expire_deadline(seconds):
        nonlocal release_deadline
        if release_deadline is None or release_deadline > seconds:
            return
        deadline = release_deadline
        release_deadline = None
        begin_release(deadline)

    def schedule_deadline(event, index, active_slide):
        if name == "missing_release" and index == len(events) - 1:
            return None
        next_kind = events[(index + 1) % len(events)]["kind"]
        if next_kind == "tie" or (take["mode"] == "native" and
                                   active_slide and next_kind == "note"):
            return None
        if event["kind"] == "tie" and not gate_open:
            return None
        return event["time_seconds"] + event["duration_seconds"] * gate_fraction

    def process_event(event, index):
        nonlocal gate_open, release_deadline, outgoing_slide, current_pitch
        nonlocal current_frequency, slide_started, slide_source_hz, slide_target_hz
        nonlocal accented, envelope_stage, envelope_started, envelope_start_value

        event_time = event["time_seconds"]
        expire_deadline(event_time)
        if event["kind"] == "rest":
            release_deadline = None
            begin_release(event_time)
            outgoing_slide = False
            if fault == "rest_clears_accent":
                accented = False
            return
        if event["kind"] == "tie":
            if gate_open:
                release_deadline = schedule_deadline(event, index, outgoing_slide)
            return

        wrap = (event["loop"] > 1 and event["step"] == 1 and
                (fault_loops is None or event["loop"] in fault_loops))
        connected = gate_open
        previous_frequency = pitch_at(event_time)
        expected_pitch = event["pitch"]
        heard_pitch = expected_pitch
        if name == "wrong_pitch" and expected_pitch == 72:
            heard_pitch += 1
        target_frequency = midi_hz(heard_pitch)
        current_pitch = expected_pitch
        if not (wrap and fault == "wrap_accent_retained"):
            accented = event["accent"] and name != "plain_as_accented"
        if name == "missing_pitch" and expected_pitch == 72:
            release_deadline = None
            begin_release(event_time)
            return
        if name == "note_as_tie" and current_pitch == 60 and not gate_open:
            if not any(row["kind"] == "note" for row in events[:index]):
                return

        if connected and outgoing_slide and previous_frequency != target_frequency and name != "zero_time_slide":
            slide_started = event_time
            slide_source_hz = previous_frequency
            slide_target_hz = target_frequency
            current_frequency = previous_frequency
        else:
            slide_started = None
            current_frequency = target_frequency
        if not connected or (wrap and fault == "wrap_retrigger"):
            envelope_stage = "attack"
            envelope_started = event_time
            envelope_start_value = 0.0
        gate_open = True
        outgoing_slide = event["slide_out"]
        release_deadline = schedule_deadline(event, index, outgoing_slide)

    for frame in range(frames):
        capture_seconds = frame / SAMPLE_RATE_HZ
        playback_seconds = capture_seconds - CAPTURE_PREROLL_SECONDS
        if playback_seconds >= 0.0:
            expire_deadline(playback_seconds)
            while (event_index < len(events) and
                   events[event_index]["time_seconds"] <= playback_seconds):
                process_event(events[event_index], event_index)
                event_index += 1
            if playback_seconds >= timeline["playback_seconds"] and name != "missing_release":
                begin_release(timeline["playback_seconds"])

        amplitude = _envelope_value(
            envelope_stage, envelope_started, envelope_start_value, playback_seconds, attack)
        frequency = pitch_at(playback_seconds) if current_pitch is not None else 0.0
        if amplitude > 0.0 and frequency > 0.0:
            phase += math.tau * frequency / SAMPLE_RATE_HZ
            harmonic = ACCENT_HARMONIC_SCALE if accented else PLAIN_HARMONIC_SCALE
            accent_gain = ACCENT_AMPLITUDE_SCALE if accented else 1.0
            value = BASE_AMPLITUDE * accent_gain * amplitude * (
                math.sin(phase) + harmonic * math.sin(phase * 2.0))
        else:
            value = 0.0
        sample = max(-PCM_SCALE, min(PCM_SCALE, round(value * PCM_SCALE)))
        output.extend(sample.to_bytes(2, "little", signed=True) * CHANNEL_COUNT)

    stream = io.BytesIO()
    with wave.open(stream, "wb") as capture:
        capture.setnchannels(CHANNEL_COUNT)
        capture.setsampwidth(2)
        capture.setframerate(SAMPLE_RATE_HZ)
        capture.writeframes(output)
    return stream.getvalue()


def generated_fixtures():
    return {name + ".wav": _render(name) for name in FIXTURE_NAMES}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--output", type=Path, default=FIXTURE_DIRECTORY)
    arguments = parser.parse_args()
    expected = generated_fixtures()
    stale = []
    for name, data in expected.items():
        path = arguments.output / name
        if arguments.check:
            if not path.is_file() or path.read_bytes() != data:
                stale.append(str(path))
        else:
            arguments.output.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
    if stale:
        raise SystemExit("stale sequencer audio fixtures: " + ", ".join(stale))
    print(f"PASS sequencer audio fixtures: {len(expected)} deterministic WAVs")


if __name__ == "__main__":
    main()
