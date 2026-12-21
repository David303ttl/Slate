# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Sequencer semantic scorer regression and bounded-plan checks."""

import math
from pathlib import Path
from tempfile import TemporaryDirectory

from array import array

from generate_sequencer_audio_fixtures import FIXTURE_DIRECTORY, _render, fixture_take, generated_fixtures
from slate_tools.device import phase_lock
from slate_tools.device.sequencer_audio import (
    CAPTURE_PREROLL_SECONDS,
    EVENT_TIMING_TOLERANCE_SECONDS,
    EXPECTED_DEFAULT_TAKES,
    ENVELOPE_HOP_SECONDS,
    MAXIMUM_LOOPS,
    MAXIMUM_TAKE_SECONDS,
    MIDI_CLOCK_STATUS,
    MIDI_START_STATUS,
    MIDI_STOP_STATUS,
    IDENTITY_PITCH_SHAPE,
    MINIMUM_ALIGNMENT_REFERENCE_ATTACKS,
    PITCH_SHAPE,
    PitchMotion,
    SAMPLE_RATE_HZ,
    SEMANTIC_SLIDE_SECONDS,
    SLIDE_WRAP_LOOPS,
    _alignment_offsets,
    _note_articulation,
    _pitch_probe,
    expected_clock_times,
    expected_timeline,
    held_keys,
    phrase_for_take,
    midi_hz,
    rescore_report,
    score_take,
    score_pitch_shape,
    semantic_take_plan,
    stop_time,
)


def _clock_trace(take):
    timeline = expected_timeline(take)
    clock = expected_clock_times(take, timeline)
    start, stop = (
        {"status": status, "due_seconds": seconds, "sent_seconds": seconds,
         **({"transport": "realtime"} if clock else
            {"transport": "parameter", "acknowledged_seconds": seconds})}
        for status, seconds in ((MIDI_START_STATUS, 0.0), (MIDI_STOP_STATUS, stop_time(take, timeline)))
    )
    return [start, *({"status": MIDI_CLOCK_STATUS, "due_seconds": seconds, "sent_seconds": seconds}
                     for seconds in clock), stop]


def _report_case(take, path, midi):
    return {"take": take, "audio": {"path": str(path), "origin_seconds": 0.0},
            "attempts": [{"midi": midi}]}


def _score(name, midi=None):
    take = fixture_take(name)
    trace = _clock_trace(take) if midi is None else midi
    return score_take(FIXTURE_DIRECTORY / (name + ".wav"), take,
                      capture_origin_seconds=0.0, midi=trace)


def _requires_failure(action, text):
    try:
        action()
    except ValueError as error:
        if text not in str(error):
            raise AssertionError(f"unexpected scorer rejection: {error}") from error
        return
    raise AssertionError(f"scorer did not reject {text}")


def _alignment_fixture(first_offset, later_offset):
    event_times = (0.0, 0.3, 0.6, 0.9, 1.2)
    events = tuple({"kind": "note", "time_seconds": seconds} for seconds in event_times)
    articulations = tuple(
        (False, None if index == 0 else seconds - 0.14, None, None)
        for index, seconds in enumerate(event_times)
    )
    envelope = []
    for index in range(round(2.5 / ENVELOPE_HOP_SECONDS) + 1):
        seconds = index * ENVELOPE_HOP_SECONDS
        active = any(
            CAPTURE_PREROLL_SECONDS + event_time +
            (first_offset if event_index == 0 else later_offset) <= seconds <
            CAPTURE_PREROLL_SECONDS + event_time +
            (first_offset if event_index == 0 else later_offset) + 0.04
            for event_index, event_time in enumerate(event_times)
        )
        envelope.append((seconds, -10.0 if active else -60.0))
    return _alignment_offsets(envelope, -40.0, events, articulations)


def _lane_onsets(positions, skew=None, drop=None, extra=None):
    """Onset times a lane playing the condition model produces, with optional faults."""
    found = []
    for bar in range(phase_lock.TOTAL_BARS):
        for position in sorted(phase_lock.expected_positions(positions, bar)):
            found.append((bar, position))
    if drop is not None:
        found.remove(drop)
    if extra is not None:
        found.append(extra)
    times = []
    for bar, position in sorted(found):
        time = 1.0 + (bar * phase_lock.STEPS_PER_BAR + position) * phase_lock.STEP_SECONDS
        times.append(time + (skew(bar, position) if skew else 0.0))
    return times


def _phase_lock_checks():
    euclid = (0, 3, 5, 7, 10, 12, 14)
    every = tuple(range(phase_lock.STEPS_PER_BAR))
    lanes = ("linear", "euclid_direct")
    perfect = [_lane_onsets(every), _lane_onsets(euclid)]
    assert phase_lock.score(perfect, lanes)["passed"]
    late = _lane_onsets(every, skew=lambda bar, position: 0.02 if (bar, position) == (13, 8) else 0.0)
    assert not phase_lock.score([late, perfect[1]], lanes)["passed"]
    wrong_bar = _lane_onsets(euclid, extra=(1, 3))
    assert not phase_lock.score([perfect[0], wrong_bar], lanes)["passed"]
    lost = _lane_onsets(euclid, drop=(14, 0))
    assert not phase_lock.score([perfect[0], lost], lanes)["passed"]
    offset = [_lane_onsets(every), [time + 0.003 for time in perfect[1]]]
    assert phase_lock.score(offset, lanes)["passed"]
    wobble = _lane_onsets(euclid, skew=lambda bar, position: 0.003 * ((bar + position) % 2))
    assert not phase_lock.score([perfect[0], wobble], lanes)["pair"]["passed"]
    assert phase_lock.passes("loop_2_of_4", 6) and not phase_lock.passes("loop_2_of_4", 7)
    assert phase_lock.passes("loop_1_of_1", 5)
    schedule = phase_lock.edit_schedule((1,))
    assert len(schedule) == 2 * len(phase_lock.EDITS) and schedule[-1][0] < phase_lock.POST_FIRST_BAR * phase_lock.BAR_SECONDS
    assert all(row[2] == restored for row, (_, _, restored) in zip(schedule[1::2], phase_lock.EDITS))

    scale = 1 << 23
    samples = array("i", [0]) * (phase_lock.SAMPLE_RATE_HZ * 2 * 2)
    clicks = (0.5, 0.625, 1.25)
    for click in clicks:
        start = round(click * phase_lock.SAMPLE_RATE_HZ) * 2
        for offset in range(0, 40, 2):
            samples[start + offset] = scale // 4 * (1 if offset % 4 == 0 else -1)
    found = phase_lock.onsets(samples, 0, 2, scale)
    assert len(found) == len(clicks) and all(abs(time - click) < 0.002 for time, click in zip(found, clicks))
    assert not phase_lock.onsets(samples, 1, 2, scale)


def run():
    _phase_lock_checks()
    expected = generated_fixtures()
    for name, data in expected.items():
        path = FIXTURE_DIRECTORY / name
        if not path.is_file() or path.read_bytes() != data:
            raise RuntimeError(f"sequencer audio fixture is stale: {path}")

    plans = {name: semantic_take_plan(name)
             for name in ("notes_rests_ties", "slide", "accent", "musical")}
    shaped = semantic_take_plan("pitch_shape")
    assert [take["mode"] for take in shaped] == ["linear", "native"]
    assert all([row["pitch"] for row in expected_timeline(take)["events"][:8] if row["pitch"] is not None] ==
               [50, 53, 57] for take in shaped)
    unshaped = plans["notes_rests_ties"][0]
    phrase_pitches = [step.pitch for step in phrase_for_take(unshaped)]
    assert [row["pitch"] for row in expected_timeline(unshaped)["events"]][:len(phrase_pitches)] == phrase_pitches
    default = semantic_take_plan()
    assert len(default) == EXPECTED_DEFAULT_TAKES
    assert sum(len(rows) for rows in plans.values()) == 24
    for take in default:
        timeline = expected_timeline(take)
        assert 1 <= take["loops"] <= MAXIMUM_LOOPS
        assert timeline["capture_seconds"] <= MAXIMUM_TAKE_SECONDS

    valid_take = fixture_take("valid_reference")
    valid_path = FIXTURE_DIRECTORY / "valid_reference.wav"
    held = held_keys(valid_path, 0.0, expected_timeline(valid_take)["capture_seconds"])
    assert held["dominant_keys"]
    window = (0.0, expected_timeline(valid_take)["capture_seconds"])
    assert score_pitch_shape(valid_path, valid_path, IDENTITY_PITCH_SHAPE, *window)["passed"]
    assert not score_pitch_shape(valid_path, valid_path, PITCH_SHAPE, *window)["passed"]
    valid_trace = _clock_trace(valid_take)
    valid = score_take(valid_path, valid_take, capture_origin_seconds=0.0,
                       midi=valid_trace)
    assert valid["passed"]
    rescored = rescore_report({"cases": [_report_case(valid_take, valid_path, valid_trace)]})
    assert len(rescored) == 1 and rescored[0]["passed"]

    same_pitch = _score("same_pitch_slide")
    assert same_pitch["passed"]
    same_pitch_rows = [row for row in same_pitch["slides"]
                       if row["step"] == 1 and row["source_hz"] == row["destination_hz"]]
    assert [row["loop"] for row in same_pitch_rows] == [2, 3]
    assert all(row["passed"] and not row["motion_expected"] and len(row["probes"]) >= 2
               for row in same_pitch_rows)
    assert same_pitch["clock"]["source"] == "internal" and not same_pitch["clock"]["pulse_count"]
    internal_take = fixture_take("same_pitch_slide")
    internal_trace = _clock_trace(internal_take)
    extra_pulse = {"status": MIDI_CLOCK_STATUS, "due_seconds": 0.01, "sent_seconds": 0.01}
    assert not _score("same_pitch_slide", [internal_trace[0], extra_pulse,
                                         internal_trace[-1]])["checks"]["clock_stimulus"]

    musical = []
    for name in ("musical_full", "musical_slide_clear", "musical_accent_clear"):
        take = fixture_take(name)
        musical.append(_report_case(take, FIXTURE_DIRECTORY / (name + ".wav"), _clock_trace(take)))
    full, slide_clear, accent_clear = rescore_report({"cases": musical})
    assert all(score["passed"] for score in (full, slide_clear, accent_clear))
    assert [row["connected"] for row in full["loop_entries"]] == [False, True, True]
    assert all(row["passed"] for row in full["loop_entries"])
    assert not any(row["connected"] for row in slide_clear["loop_entries"])
    first_loop = full["events"][:16]
    assert first_loop[4]["slide_out"] and first_loop[5]["kind"] == "rest"
    bass = first_loop[6]
    assert bass["pitch"] == 36 and bass["steady_pitch"]["passed"] and not bass["slide"]
    assert first_loop[13]["cold"] and first_loop[13]["continuous"]
    accents = full["musical_controls"]["accent"]
    for step, accent in ((1, False), (3, True), (4, True), (5, False), (8, True), (13, True)):
        matched = [row for row in accents if row["step"] == step]
        assert len(matched) == 3 and all(row["accent_latched"] == accent and row["passed"]
                                         for row in matched)
    for fault in ("wrap_retrigger", "wrap_accent_retained", "rest_clears_accent"):
        with TemporaryDirectory() as temporary:
            path = Path(temporary) / (fault + ".wav")
            path.write_bytes(_render("musical_full", fault=fault))
            take = musical[0]["take"]
            corrupted = _report_case(take, path, _clock_trace(take))
            faulty = rescore_report({"cases": [corrupted, *musical[1:]]})[0]
        check = "loop_entries" if fault == "wrap_retrigger" else "musical_controls"
        assert not faulty["passed"] and not faulty["checks"][check]

    slide_wrap = semantic_take_plan("slide_wrap")
    assert [take["clock"] for take in slide_wrap] == ["usb", "internal"]
    assert all(take["loops"] == SLIDE_WRAP_LOOPS == MAXIMUM_LOOPS and take["engine"] == "acid"
               for take in slide_wrap)
    wrap_timeline = expected_timeline(slide_wrap[0])
    assert wrap_timeline["capture_seconds"] <= MAXIMUM_TAKE_SECONDS
    wrap_events = wrap_timeline["events"]
    assert [row["pitch"] for row in wrap_events[:8]] == [48] * 7 + [49]
    assert [row["slide"] for row in wrap_events if row["step"] == 1] == [False] + [True] * 15
    assert sum(row["slide_out"] for row in wrap_events) == SLIDE_WRAP_LOOPS
    wrap_take = fixture_take("slide_wrap")
    with TemporaryDirectory() as temporary:
        for fault, loops in ((None, None), ("wrap_retrigger", {5, 12})):
            path = Path(temporary) / "slide_wrap.wav"
            path.write_bytes(_render("slide_wrap", fault=fault, fault_loops=loops))
            score = score_take(path, wrap_take, capture_origin_seconds=0.0, midi=_clock_trace(wrap_take))
            failed = {row["loop"] for row in score["loop_entries"] if not row["passed"]}
            assert len(score["loop_entries"]) == SLIDE_WRAP_LOOPS
            assert failed == (loops or set()) and score["passed"] == (fault is None)

    c5 = _score("pitch_c5")
    c5_rows = [row for row in c5["events"] if row["kind"] == "note" and row["pitch"] == 72]
    assert c5["passed"] and c5_rows
    assert all(row["steady_pitch"]["passed"] for row in c5_rows)
    assert all(abs(row["steady_pitch"]["pitch_hz"] - midi_hz(72)) < 1.0
               for row in c5_rows)

    sample_rate = SAMPLE_RATE_HZ
    slide_duration = SEMANTIC_SLIDE_SECONDS
    slide_audio_seconds = 0.18
    harmonic_amplitudes = (0.04, 0.02, 0.03, 0.08, 0.12, 0.15, 0.12, 0.10, 0.06)
    for source, destination, probe_seconds in ((60, 72, 0.012), (48, 60, 0.012), (36, 48, 0.020)):
        slide_motion = PitchMotion(0.0, midi_hz(source), midi_hz(destination), False)
        slide_samples = []
        for index in range(round(sample_rate * slide_audio_seconds)):
            seconds = index / sample_rate
            glide_seconds = min(seconds, slide_duration)
            phase = math.tau * (
                slide_motion.source_hz * glide_seconds +
                (slide_motion.target_hz - slide_motion.source_hz) *
                glide_seconds * glide_seconds / (2.0 * slide_duration) +
                max(0.0, seconds - slide_duration) * slide_motion.target_hz
            )
            slide_samples.append(sum(amplitude * math.sin(harmonic * phase)
                                     for harmonic, amplitude in enumerate(harmonic_amplitudes, 1)))
        moving_probe = _pitch_probe(slide_samples, sample_rate, 0.0, probe_seconds,
                                    slide_motion, slide_audio_seconds)
        settled_probe = _pitch_probe(slide_samples, sample_rate, 0.0, 0.13,
                                     slide_motion, slide_audio_seconds)
        assert moving_probe["passed"] and abs(moving_probe["pitch_error_cents"]) < 45.0
        assert settled_probe["passed"] and abs(settled_probe["pitch_error_cents"]) < 5.0

    initial_offset, later_offset = _alignment_fixture(0.057, 0.002)
    assert MINIMUM_ALIGNMENT_REFERENCE_ATTACKS >= 3
    assert abs(initial_offset - 0.057) <= ENVELOPE_HOP_SECONDS
    assert abs(later_offset - 0.002) <= ENVELOPE_HOP_SECONDS
    assert abs(initial_offset - later_offset) > EVENT_TIMING_TOLERANCE_SECONDS
    matched_initial, matched_later = _alignment_fixture(0.002, 0.002)
    assert abs(matched_initial - matched_later) <= EVENT_TIMING_TOLERANCE_SECONDS

    slide = _score("standalone_slide")
    assert slide["passed"] and slide["slides"]
    assert all(row["passed"] for row in slide["slides"])

    fast_acid = _score("fast_acid_music")
    assert fast_acid["passed"]
    rests = [row for row in fast_acid["events"] if row["kind"] == "rest"]
    assert rests and all(row["passed"] for row in rests)
    assert any(row["level_dbfs"] >= fast_acid["signal_threshold_dbfs"] for row in rests)
    held = [row for row in fast_acid["slides"]
            if row["probes"][-1]["time_seconds"] > row["gate_release_seconds"]]
    assert held and all(row["probes"][-1]["passed"] and
                        row["probes"][-1]["expected_hz"] != row["destination_hz"]
                        for row in held)

    connected = _note_articulation(True, True, -30.0, -30.0, -30.0, -55.0)
    disconnected = _note_articulation(True, False, -30.0, -30.0, -30.0, -55.0)
    assert connected == (True, True)
    assert disconnected == (False, None)

    note = _score("note_as_tie")
    assert not note["checks"]["onsets"] and not note["passed"]
    zero_slide = _score("zero_time_slide")
    assert not zero_slide["checks"]["slide"] and not zero_slide["passed"]
    missing_pitch = _score("missing_pitch")
    assert not missing_pitch["checks"]["pitch"] and not missing_pitch["passed"]
    wrong_pitch = _score("wrong_pitch")
    assert not wrong_pitch["checks"]["pitch"] and not wrong_pitch["passed"]
    accent = _score("plain_as_accented")
    assert not accent["checks"]["accent"] and not accent["passed"]
    release = _score("missing_release")
    assert not release["checks"]["release"] and not release["passed"]

    bad_trace = [dict(row) for row in valid_trace]
    bad_trace[6]["sent_seconds"] = bad_trace[5]["sent_seconds"]
    bad_clock = score_take(valid_path, valid_take, capture_origin_seconds=0.0,
                           midi=bad_trace)
    assert not bad_clock["checks"]["clock_stimulus"] and bad_clock["inconclusive"]
    assert all(value for name, value in bad_clock["checks"].items()
               if name != "clock_stimulus")

    _requires_failure(
        lambda: _score("truncated_capture"),
        "truncated",
    )
    print("PASS sequencer audio scorer: 34-take plan, calibrated WAVs, event checks, clock trace and phase-lock model")
