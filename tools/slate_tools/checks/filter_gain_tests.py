# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Filter gain plan, Drive automation and per-bar scorer checks."""

from array import array
import math
from pathlib import Path
import re
from tempfile import TemporaryDirectory
import wave

from slate_tools.device import filter_gain
from slate_tools.device.midi_automation import CONTROL_CHANGE, automation_map, nrpn_wire_value, wire_for_position
from slate_tools.device.sequencer_audio import (
    CAPTURE_PREROLL_SECONDS,
    CHANNEL_COUNT,
    MIDI_START_STATUS,
    MIDI_STOP_STATUS,
    SAMPLE_RATE_HZ,
    expected_timeline,
    phrase_for_take,
)

LABEL_PATTERN = re.compile(r"[A-Za-z0-9_-]+")
LIVE_RUN_LIMIT_SECONDS = 300
CASE_OVERHEAD_SECONDS = 10
TEST_TONE_HZ = 220.0
TEST_PLAIN_AMPLITUDE = 0.1
TEST_ACCENT_RATIO = 1.5
TEST_LEVEL_TOLERANCE_DB = 0.2
TEST_RISING_GAINS_DB = (0.0, 1.0, 2.0, 4.0, 6.0, 8.0, 10.0, 12.0)
TEST_CLIPPING_GAIN_DB = 30.0
TEST_GATE_FRACTION = 0.5
TEST_LATE_START_SECONDS = 0.3
TEST_PREROLL_NOISE_AMPLITUDE = 0.01
FULL_SCALE = 32767


def _write_capture(path, take, bar_gains_db, *, extra_seconds=0.0, delay_seconds=0.0,
                   preroll_amplitude=0.0, offsets=None):
    """Render each step as a gated tone whose level follows its bar's gain."""
    timeline = expected_timeline(take)
    frames = round((timeline["capture_seconds"] + extra_seconds) * SAMPLE_RATE_HZ)
    samples = array("h", bytes(2 * CHANNEL_COUNT * frames))
    for frame in range(round(CAPTURE_PREROLL_SECONDS * SAMPLE_RATE_HZ)):
        samples[frame * CHANNEL_COUNT] = samples[frame * CHANNEL_COUNT + 1] = round(
            preroll_amplitude * FULL_SCALE * math.sin(math.tau * TEST_TONE_HZ * frame / SAMPLE_RATE_HZ))
    for index, event in enumerate(timeline["events"]):
        gain = 10.0 ** (bar_gains_db[index // filter_gain.CELL_STEPS] / 20.0)
        amplitude = TEST_PLAIN_AMPLITUDE * gain * (TEST_ACCENT_RATIO if event["accent"] else 1.0)
        first = round((CAPTURE_PREROLL_SECONDS + delay_seconds + event["time_seconds"]) * SAMPLE_RATE_HZ)
        length = round(event["duration_seconds"] * TEST_GATE_FRACTION * SAMPLE_RATE_HZ)
        for frame in range(first, min(frames, first + length)):
            offset = 0.0 if offsets is None else offsets[index // filter_gain.CELL_STEPS]
            value = offset + amplitude * math.sin(math.tau * TEST_TONE_HZ * (frame - first) / SAMPLE_RATE_HZ)
            clipped = max(-1.0, min(1.0, value))
            samples[frame * CHANNEL_COUNT] = samples[frame * CHANNEL_COUNT + 1] = round(clipped * FULL_SCALE)
    with wave.open(str(path), "wb") as stream:
        stream.setnchannels(CHANNEL_COUNT)
        stream.setsampwidth(2)
        stream.setframerate(SAMPLE_RATE_HZ)
        stream.writeframes(samples.tobytes())


def _trace(take, events):
    rows = []
    for due, status, data1, data2 in events:
        row = {"due_seconds": due, "status": status, "data1": data1, "data2": data2, "sent_seconds": due}
        if status in (MIDI_START_STATUS, MIDI_STOP_STATUS):
            row["transport"] = "realtime"
        rows.append(row)
    return rows


def _requires_failure(action, text):
    try:
        action()
    except ValueError as error:
        if text not in str(error):
            raise AssertionError(f"unexpected filter gain rejection: {error}") from error
        return
    raise AssertionError(f"filter gain scorer did not reject {text}")


def check_plan():
    from qualify_filter_matrix import windows
    from qualify_sequencer_reaper import _engine_parameters

    routes = {row["parameter"] for row in automation_map()["nrpn"]}
    labels = []
    for name, takes in windows():
        assert filter_gain.planned_seconds(takes, CASE_OVERHEAD_SECONDS) <= LIVE_RUN_LIMIT_SECONDS
        for take in takes:
            labels.append(take["label"])
            cells = take["cells"]
            assert len(cells) * filter_gain.CELL_STEPS == take["loops"] * filter_gain.PHRASE_STEPS
            assert set(take["patch"]) <= _engine_parameters(take["engine"]) | routes
            assert all(set(cell["settings"]) == set(take["patch"]) <= routes for cell in cells)
            families = {cell["family"] for cell in cells}
            assert ("gain" in families) == (take["engine"] in filter_gain.GAIN_ENGINES) and "drive_type" in families
            assert all(cell["clamp_allowed"] == (cell["family"] == "pad" or (
                cell["family"] == "timbre_level" and cell["settings"][filter_gain.LEVEL] > filter_gain.OVERLOAD_LEVEL_DB))
                for cell in cells)
    assert len(set(labels)) == len(labels) and all(LABEL_PATTERN.fullmatch(name) for name in labels)
    sub = {cell["family"] for cell in filter_gain.engine_cells("sub")}
    assert {"direct", "headroom", "timbre_level", "foldback", "dc"} <= sub
    phrase = phrase_for_take(filter_gain.engine_take("fm"))
    assert all(sum(step.accent for step in phrase[start:start + filter_gain.CELL_STEPS]) == 1
               for start in range(0, len(phrase), filter_gain.CELL_STEPS))


def check_messages():
    routes = {row["parameter"]: row for row in automation_map()["nrpn"]}
    drive = routes[filter_gain.DRIVE]
    assert nrpn_wire_value(drive, 0.0) == 0 and nrpn_wire_value(drive, 1.0) == (1 << 14) - 1
    assert nrpn_wire_value(drive, 0.5) == wire_for_position(500, 1001, 14)
    assert nrpn_wire_value(routes[filter_gain.LEVEL], -12.0) == wire_for_position(480, 721, 14)
    assert nrpn_wire_value(routes[filter_gain.DRIVE_TYPE], "FOLD") == 4
    take = filter_gain.engine_take("fm")
    timeline = expected_timeline(take)
    rows = filter_gain.cell_messages(take, timeline)
    cell_seconds = filter_gain.CELL_STEPS * timeline["step_seconds"]
    changes = sum(1 for previous, cell in zip(take["cells"], take["cells"][1:])
                  for key in cell["settings"] if cell["settings"][key] != previous["settings"][key])
    assert 3 * changes <= len(rows) <= 4 * changes and all(row[1] == CONTROL_CHANGE for row in rows)
    assert all(math.isclose((row[0] + filter_gain.CELL_EDIT_LEAD_SECONDS) / cell_seconds,
                            round((row[0] + filter_gain.CELL_EDIT_LEAD_SECONDS) / cell_seconds)) for row in rows)


def _small_take(rows):
    base = dict(filter_gain.BASE)
    cells = [{"family": family, "clamp_allowed": allowed, "settings": {**base, **settings}}
             for family, allowed, settings in rows]
    take = filter_gain.engine_take("fm")
    return {**take, "label": "small", "engine": "sub", "cells": cells,
            "loops": len(cells) * filter_gain.CELL_STEPS // filter_gain.PHRASE_STEPS}


def check_scoring():
    gain = lambda kind, drive: ("gain", False, {filter_gain.TYPE: kind, filter_gain.DRIVE: drive})
    take = _small_take((gain("CLEAN12", 0.0), gain("LADDER24", 0.0), gain("CLEAN12", 1.0), gain("LADDER24", 1.0)))
    plain_dbfs = 20.0 * math.log10(TEST_PLAIN_AMPLITUDE / math.sqrt(2.0))
    with TemporaryDirectory(prefix="slate-filter-matrix-test-") as temporary:
        root = Path(temporary)
        matched, drifting, clipped, offset, noisy = (root / f"{name}.wav" for name in
                                                     ("matched", "drifting", "clipped", "offset", "noisy"))
        _write_capture(matched, take, (0.0, 1.0, 0.5, 1.5))
        score = filter_gain.score_take(matched, take)
        assert score["passed"] and len(score["cells"]) == 4
        assert abs(score["cells"][0]["plain_dbfs"] - plain_dbfs) < TEST_LEVEL_TOLERANCE_DB
        summary = filter_gain.summarize([{"take": take, "score": score}])
        assert summary["passed"] and abs(summary["groups"][0]["maximum_deviation_db"] - 1.0) < TEST_LEVEL_TOLERANCE_DB
        _write_capture(drifting, take, (0.0, filter_gain.LEVEL_BAND_DB * 2, 0.0, 0.0))
        assert not filter_gain.summarize([{"take": take, "score": filter_gain.score_take(drifting, take)}])["passed"]
        _write_capture(clipped, take, (0.0, 0.0, 0.0, TEST_CLIPPING_GAIN_DB))
        assert not filter_gain.score_take(clipped, take)["checks"]["unclamped"]
        allowed = {**take, "cells": [*take["cells"][:3], {**take["cells"][3], "clamp_allowed": True}]}
        assert filter_gain.score_take(clipped, allowed)["checks"]["unclamped"]
        _write_capture(offset, take, (0.0,) * 4, offsets=(0.0, TEST_PLAIN_AMPLITUDE / 2, 0.0, 0.0))
        cells = filter_gain.score_take(offset, take)["cells"]
        assert cells[1]["dc"] > cells[0]["dc"] + TEST_PLAIN_AMPLITUDE * TEST_GATE_FRACTION / 4
        trimmed = _small_take(tuple(("gain", False, {filter_gain.TYPE: kind, filter_gain.RESONANCE: 1.0})
                                    for kind in ("CLEAN12", "LADDER24", "MS20", "DIODE18")))
        _write_capture(drifting, trimmed, (filter_gain.LEVEL_BAND_DB * 2, 0.0, 1.0, 0.5))
        assert filter_gain.summarize([{"take": trimmed, "score": filter_gain.score_take(drifting, trimmed)}])["passed"]
        _write_capture(drifting, trimmed, (0.0, 0.0, filter_gain.LEVEL_BAND_DB * 2, 0.0))
        assert not filter_gain.summarize([{"take": trimmed,
                                           "score": filter_gain.score_take(drifting, trimmed)}])["passed"]
        _write_capture(noisy, take, (0.0,) * 4, preroll_amplitude=TEST_PREROLL_NOISE_AMPLITUDE)
        assert "preroll" in filter_gain.score_take(noisy, take)["reason"]
        headroom = _small_take((("headroom", False, {filter_gain.LEVEL: filter_gain.HEADROOM_LEVEL_DB}),) * 4)
        _write_capture(matched, headroom, (0.0,) * 4)
        peak = filter_gain.summarize([{"take": headroom, "score": filter_gain.score_take(matched, headroom)}])
        assert abs(peak["direct_pre_level_peak"] - TEST_PLAIN_AMPLITUDE * TEST_ACCENT_RATIO /
                   10.0 ** (filter_gain.HEADROOM_LEVEL_DB / 20.0)) < 0.01
        report = {"cases": [{"take": take, "audio": {"path": str(matched), "sha256": "0" * 64}}]}
        _requires_failure(lambda: filter_gain.rescore(report), "differs")


def run():
    check_plan()
    check_messages()
    check_scoring()
