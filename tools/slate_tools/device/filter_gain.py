# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Filter matrix takes: one take per engine, a 4-step cell per setting combination, per-cell scoring."""

from functools import lru_cache
import itertools
import math
from pathlib import Path

from slate_tools.common.files import sha256_file
from slate_tools.generation.parameter_validation import AMP_ENVELOPE_ENGINES
from slate_tools.device.midi_automation import automation_map, nrpn_messages, nrpn_wire_value
from slate_tools.device.sequencer_audio import (
    BASS_ROOT,
    MIDI_CLOCK_STATUS,
    MIDI_START_STATUS,
    MIDI_STOP_STATUS,
    _accent_features,
    _clock_probe,
    align_capture,
    expected_timeline,
)

PHRASE = "filter_cell"
TEMPO_BPM = 140
PHRASE_STEPS = 16
# One phrase quarter: each holds exactly one accented step.
CELL_STEPS = 4
TYPE = "filter.synthesis.lowpass.type"
BASS = "filter.synthesis.lowpass.bass_comp"
RESONANCE = "filter.synthesis.lowpass.resonance"
CUTOFF = "filter.synthesis.lowpass.cutoff"
DRIVE = "filter.synthesis.lowpass.drive"
DRIVE_TYPE = "filter.synthesis.lowpass.drive_type"
LEVEL = "output.timbre_level"
OCTAVE = "pitch.transpose_octave"
SUB_DIRECT = "engine.sub.osc.sub_direct"
SUB_LEVEL = "engine.sub.osc.sub_level"
PULSE_LEVEL = "engine.sub.osc.pulse_level"
BASE = {TYPE: "CLEAN12", BASS: "OFF", RESONANCE: 0.5, CUTOFF: 0.72, DRIVE: 0.0, DRIVE_TYPE: "SOFT",
        LEVEL: -12.0, OCTAVE: 0}
SUB_BASE = {SUB_DIRECT: "OFF", SUB_LEVEL: 0.0, PULSE_LEVEL: 0.0}
REFERENCE_TYPE = "CLEAN12"
VARIANTS = ((REFERENCE_TYPE, "OFF"), ("LADDER24", "OFF"), ("LADDER24", "ON"), ("MS20", "OFF"),
            ("DIODE18", "OFF"), ("DIODE18", "ON"))
def _choice_names(name):
    entry = next(row for row in automation_map()['nrpn'] if row['parameter'] == name)
    return tuple(choice['name'] for choice in entry['projection']['choices'])


FILTER_TYPES = _choice_names(TYPE)
RESONANCES = (0.5, 0.75, 1.0)
CUTOFFS = (0.40, 0.72, 0.92)
DRIVES = (0.0, 0.2, 0.5, 0.75, 1.0)
DRIVE_TYPES = _choice_names(DRIVE_TYPE)
TYPE_DRIVES = (0.5, 1.0)
EXTREME_DRIVES = (0.0, 1.0)
STRESS_DRIVES = (0.0, 0.5, 1.0)
TIMBRE_LEVELS_DB = (-12.0, 0.0, 6.0, 12.0)
# Above unity the output clamp is the deliberate overload.
OVERLOAD_LEVEL_DB = 0.0
# Root 48 transposed: MIDI 72 and 84 (the transpose range ends at +3), and MIDI 36 for DC.
FOLDBACK_OCTAVES = (2, 3)
DC_OCTAVE = -1
HEADROOM_LEVEL_DB = -6.0
GAIN_ENGINES = AMP_ENVELOPE_ENGINES
LIVE_RUN_LIMIT_SECONDS = 300
# Two live runs, each under the live-run limit.
RUNS = (("sub", "fm"), ("acid", "wavetable"))
CELL_EDIT_LEAD_SECONDS = 0.010
MAXIMUM_ALIGNMENT_OFFSET_SECONDS = 0.5
MAXIMUM_PREROLL_NOISE_DBFS = -80.0
CLAMP_LEVEL = 0.999
MAXIMUM_REFERENCE_SPREAD_DB = 1.5
LEVEL_BAND_DB = 3.0
# From this Resonance (character_oscillation_onset) the character input gain is trimmed for equal self-oscillation;
# their level is matched to each other there, not to Clean 12.
OSCILLATION_TRIM_RESONANCE = 0.9




def engine_cells(engine):
    """Every matrix cell played on the engine, in playback order."""
    cells = []
    if engine in GAIN_ENGINES:
        for resonance, cutoff, drive in itertools.product(RESONANCES, CUTOFFS, DRIVES):
            cells.extend({"family": "gain", "clamp_allowed": False,
                          "settings": {TYPE: kind, BASS: bass, RESONANCE: resonance, CUTOFF: cutoff, DRIVE: drive}}
                         for kind, bass in VARIANTS)
    cells.append({"family": "drive_type", "clamp_allowed": False, "settings": {DRIVE: 0.0}})
    cells.extend({"family": "drive_type", "clamp_allowed": False, "settings": {DRIVE: drive, DRIVE_TYPE: kind}}
                 for drive, kind in itertools.product(TYPE_DRIVES, DRIVE_TYPES))
    if engine == "fm":
        cells.extend({"family": "dynamics", "clamp_allowed": False, "settings": {DRIVE: drive}}
                     for drive in EXTREME_DRIVES)
    if engine == "sub":
        cells.extend({"family": "direct", "clamp_allowed": False,
                      "settings": {SUB_DIRECT: choice, SUB_LEVEL: 1.0, DRIVE: drive}}
                     for choice, drive in itertools.product(("OFF", "ON"), EXTREME_DRIVES))
        cells.extend({"family": "headroom", "clamp_allowed": False,
                      "settings": {SUB_DIRECT: "ON", SUB_LEVEL: 1.0, PULSE_LEVEL: 1.0, DRIVE: drive,
                                   LEVEL: HEADROOM_LEVEL_DB}} for drive in EXTREME_DRIVES)
        cells.extend({"family": "timbre_level", "clamp_allowed": level > OVERLOAD_LEVEL_DB,
                      "settings": {DRIVE: drive, LEVEL: level}}
                     for drive, level in itertools.product(EXTREME_DRIVES, TIMBRE_LEVELS_DB))
        cells.extend({"family": "foldback", "clamp_allowed": False, "settings": {TYPE: kind, OCTAVE: octave, DRIVE: drive}}
                     for kind, octave, drive in itertools.product(FILTER_TYPES, FOLDBACK_OCTAVES, STRESS_DRIVES))
        cells.extend({"family": "dc", "clamp_allowed": False, "settings": {TYPE: kind, OCTAVE: DC_OCTAVE, DRIVE: drive}}
                     for kind, drive in itertools.product(FILTER_TYPES, STRESS_DRIVES))
    base = {**BASE, **(SUB_BASE if engine == "sub" else {})}
    for cell in cells:
        cell["settings"] = {**base, **cell["settings"]}
    while len(cells) % (PHRASE_STEPS // CELL_STEPS):
        cells.append({"family": "pad", "clamp_allowed": True, "settings": dict(base)})
    return cells


def engine_take(engine):
    cells = engine_cells(engine)
    return {
        "label": f"matrix_{engine}", "case": PHRASE, "engine": engine, "mode": "native", "control": "full",
        "tempo_bpm": TEMPO_BPM, "division": "fraction_1_16", "loops": len(cells) * CELL_STEPS // PHRASE_STEPS,
        "active_timbre": "a", "clock": "usb", "phrase": PHRASE, "root": BASS_ROOT,
        "cells": cells, "patch": dict(cells[0]["settings"]), "capture_limit_seconds": LIVE_RUN_LIMIT_SECONDS,
    }


def run_plans():
    return tuple((f"run_{'_'.join(engines)}", tuple(engine_take(engine) for engine in engines)) for engines in RUNS)


def planned_seconds(plan, overhead_seconds):
    return sum(expected_timeline(take)["capture_seconds"] + overhead_seconds for take in plan)


@lru_cache(maxsize=None)
def _route(parameter):
    return next(row for row in automation_map()["nrpn"] if row["parameter"] == parameter)


def cell_messages(take, timeline):
    """NRPN writes of every setting that changes at each cell boundary; the first cell is staged."""
    channel = 0 if take["active_timbre"] == "a" else 1
    rows, previous = [], take["cells"][0]["settings"]
    for index, cell in enumerate(take["cells"][1:], start=1):
        due = timeline["events"][index * CELL_STEPS]["time_seconds"] - CELL_EDIT_LEAD_SECONDS
        for parameter, value in cell["settings"].items():
            if previous[parameter] != value:
                route = _route(parameter)
                rows.extend((due, *message) for message in nrpn_messages(route, channel, nrpn_wire_value(route, value)))
        previous = cell["settings"]
    return tuple(rows)


def _power_mean_db(levels):
    if not levels:
        return None
    return 10.0 * math.log10(math.fsum(10.0 ** (level / 10.0) for level in levels) / len(levels))


def _clock_rows(midi):
    return [row for row in midi if row["status"] in (MIDI_START_STATUS, MIDI_STOP_STATUS, MIDI_CLOCK_STATUS)]


def score_take(path, take, *, midi=None):
    """Plain and accent level, peak, RMS, clamp count and mean of every cell.

    The mean of a short staccato cell depends on waveform phase, so it is reported, not judged; sustained-tone
    DC is a host check."""
    timeline = expected_timeline(take)
    capture = align_capture(path, take, timeline, MAXIMUM_ALIGNMENT_OFFSET_SECONDS)
    result = {"aligned": capture.aligned, "alignment_offset_seconds": capture.alignment_offset,
              "noise_dbfs": capture.noise_db, "cells": [], "passed": False}
    if capture.noise_db > MAXIMUM_PREROLL_NOISE_DBFS:
        result["reason"] = "preroll is not silent, so the first attack cannot be taken as the first note"
        return result
    if not capture.aligned:
        result["reason"] = "alignment offset unavailable or outside tolerance"
        return result
    events, rate, samples = timeline["events"], capture.rate, capture.samples
    cell_seconds = CELL_STEPS * timeline["step_seconds"]
    for index, cell in enumerate(take["cells"]):
        plain, accent = [], []
        for event in events[index * CELL_STEPS:(index + 1) * CELL_STEPS]:
            if event["kind"] == "note" and not event["slide"]:
                level = _accent_features(samples, rate, capture.origin + event["time_seconds"], "note")["level_dbfs"]
                (accent if event["accent"] else plain).append(level)
        window = samples[round((capture.origin + index * cell_seconds) * rate):
                         round((capture.origin + (index + 1) * cell_seconds) * rate)]
        count = max(len(window), 1)
        result["cells"].append({
            "cell": index, "family": cell["family"], "engine": take["engine"], **cell["settings"],
            "plain_dbfs": _power_mean_db(plain), "accent_dbfs": _power_mean_db(accent),
            "peak": max(map(abs, window), default=0.0),
            "rms": math.sqrt(math.fsum(sample * sample for sample in window) / count),
            "dc": math.fsum(window) / count,
            "clamped_samples": sum(abs(sample) >= CLAMP_LEVEL for sample in window),
            "clamp_allowed": cell["clamp_allowed"],
        })
    played = [row for row in result["cells"] if row["family"] != "pad"]
    result["checks"] = {
        "cells": len(result["cells"]) == len(take["cells"]) and all(row["plain_dbfs"] is not None for row in played),
        "unclamped": all(row["clamp_allowed"] or row["clamped_samples"] == 0 for row in played),
    }
    if midi is not None:
        result["clock"] = _clock_probe(take, timeline, _clock_rows(midi))
        result["checks"]["clock_stimulus"] = result["clock"]["passed"]
    result["passed"] = all(result["checks"].values())
    return result


def summarize(cases):
    """Level-match every gain cell at the same engine, Resonance, Cutoff and Drive: against Clean 12 below the
    oscillation trim, and across the character types from it."""
    rows = [row for case in cases for row in case["score"]["cells"]]
    summary = {"passed": bool(cases) and all(case["score"]["passed"] for case in cases),
               "groups": [], "direct_pre_level_peak": None}
    groups = {}
    for row in rows:
        if row["family"] == "gain":
            groups.setdefault((row["engine"], row[RESONANCE], row[CUTOFF]), []).append(row)
    for (engine, resonance, cutoff), members in groups.items():
        trimmed = resonance >= OSCILLATION_TRIM_RESONANCE
        reference = {row[DRIVE]: row["plain_dbfs"] for row in members if row[TYPE] == REFERENCE_TYPE}
        levels = [level for level in reference.values() if level is not None]
        spread = max(levels) - min(levels) if levels else None
        deviations = []
        for drive in sorted({row[DRIVE] for row in members}):
            compared = [row for row in members if row[DRIVE] == drive and row["plain_dbfs"] is not None]
            if trimmed:
                characters = [row["plain_dbfs"] for row in compared if row[TYPE] != REFERENCE_TYPE]
                deviations.append(max(characters) - min(characters) if characters else math.inf)
            elif reference.get(drive) is not None:
                for row in compared:
                    row["plain_vs_reference_db"] = row["plain_dbfs"] - reference[drive]
                    deviations.append(abs(row["plain_vs_reference_db"]))
        passed = (spread is not None and (trimmed or spread <= MAXIMUM_REFERENCE_SPREAD_DB) and bool(deviations) and
                  max(deviations) <= LEVEL_BAND_DB)
        summary["groups"].append({"engine": engine, "resonance": resonance, "cutoff": cutoff,
                                  "matched_to": "characters" if trimmed else REFERENCE_TYPE,
                                  "reference_spread_db": spread, "maximum_deviation_db": max(deviations, default=None),
                                  "passed": passed})
        summary["passed"] = summary["passed"] and passed
    headroom = [row for row in rows if row["family"] == "headroom"]
    if headroom:
        summary["direct_pre_level_peak"] = max(row["peak"] / 10.0 ** (row[LEVEL] / 20.0) for row in headroom)
    return summary


MATRIX_COLUMNS = ("engine", "cell", "family", TYPE, BASS, RESONANCE, CUTOFF, DRIVE, DRIVE_TYPE, LEVEL, OCTAVE,
                  SUB_DIRECT, "plain_dbfs", "accent_dbfs", "plain_vs_reference_db", "peak", "rms", "dc",
                  "clamped_samples", "clamp_allowed")


def matrix_rows(cases):
    return [row for case in cases for row in case["score"]["cells"]]


def rescore(report):
    """Score retained WAVs from a live report and verify each file against its recorded SHA-256."""
    cases = []
    for row in report.get("cases", ()):
        audio = row.get("audio")
        if audio is None or "take" not in row:
            raise ValueError("filter matrix report case lacks take or WAV identity")
        if sha256_file(Path(audio["path"])) != audio["sha256"]:
            raise ValueError("filter matrix WAV differs from the recorded capture")
        score = score_take(Path(audio["path"]), row["take"], midi=row.get("midi"))
        cases.append({"take": row["take"], "audio": audio, "score": score, "passed": score["passed"]})
    return cases, summarize(cases)
