# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Plan and score transport-locked sequencer onsets in a split-output Kick capture."""

from itertools import accumulate
import re

from slate_tools.device.sequencer_audio import SAMPLE_RATE_HZ, SECONDS_PER_MINUTE

TEMPO_BPM = 120
STEPS_PER_BAR = 16
STEP_SECONDS = SECONDS_PER_MINUTE / TEMPO_BPM / 4
BAR_SECONDS = STEPS_PER_BAR * STEP_SECONDS
SOURCE_DIVISION = "fraction_1_16"
EUCLID_STEPS = 16
EUCLID_PULSES = 7
EUCLID_ROTATION = 0

REFERENCE_BARS = 4
EDIT_FIRST_BAR = 4
EDIT_OFFSET_SECONDS = 0.25
RESTORE_OFFSET_SECONDS = 1.25
POST_FIRST_BAR = 12
TOTAL_BARS = 16
WINDOW_SECONDS = TOTAL_BARS * BAR_SECONDS

# Condition per step position: always on step 0, then every A:B form of cycles that divide the reference bars.
ALWAYS = "loop_1_of_1"
POSITION_CONDITIONS = (ALWAYS, "loop_1_of_2", "loop_2_of_2", "loop_1_of_4",
                       "loop_2_of_4", "loop_3_of_4", "loop_4_of_4", ALWAYS)

# Edit then restore, applied to every Euclid lane: (parameter, edited value, restored value).
EDITS = (
    ("euclidean.mute", 1, 0),
    ("euclidean.source_division", "fraction_1_8", SOURCE_DIVISION),
    ("euclidean.steps", 12, EUCLID_STEPS),
    ("euclidean.pulses", 5, EUCLID_PULSES),
    ("euclidean.rotation", 3, EUCLID_ROTATION),
    ("euclidean.density_lock", 1, 0),
)

ONSET_HOP_SECONDS = 0.0005
ONSET_WINDOW_SECONDS = 0.001
ONSET_FLOOR = 0.0003
ONSET_RISE_RATIO = 3.0
ONSET_LOOKBACK_SECONDS = 0.003
ONSET_REFRACTORY_SECONDS = 0.06
GRID_TOLERANCE_SECONDS = 0.010
PAIR_SPREAD_SECONDS = 0.002
MINIMUM_PAIR_ONSETS = 16
MAXIMUM_PERIOD_ERROR = 1.0e-3

LANES = {
    "linear": ("linear", "clock", "linear.step_condition"),
    "acid": ("acid", "clock", "acid.time_condition"),
    "euclid_direct": ("euclidean_direct", "clock", "euclidean.step_condition"),
    "euclid_linear": ("linear", "euclidean", "euclidean.step_condition"),
    "euclid_acid": ("acid", "euclidean", "euclidean.step_condition"),
}
PAIRS = (
    ("linear-euclid-direct", ("linear", "euclid_direct")),
    ("acid-euclid-direct", ("acid", "euclid_direct")),
    ("euclid-direct-euclid-linear", ("euclid_direct", "euclid_linear")),
    ("euclid-acid-pair", ("euclid_acid", "euclid_acid")),
)
# The lane pair whose timbres show the LINEAR COND and Euclid E-STEP panel pages.
PANEL_LANES = PAIRS[0][1]
_CONDITION = re.compile(r"loop_(\d+)_of_(\d+)")


def is_euclid(lane):
    return lane.startswith("euclid")


def position_condition(position):
    return POSITION_CONDITIONS[position % len(POSITION_CONDITIONS)]


def passes(condition, loop):
    """Whether a loop_A_of_B condition plays on the one-based loop."""
    numerator, cycle = (int(value) for value in _CONDITION.fullmatch(condition).groups())
    return (loop - 1) % cycle + 1 == numerator


def edit_schedule(euclid_timbres):
    """Return (due_seconds, parameter, value, timbre) edits and restores across the edit bars."""
    rows = []
    for index, (parameter, edited, restored) in enumerate(EDITS):
        start = (EDIT_FIRST_BAR + index) * BAR_SECONDS
        for timbre in euclid_timbres:
            rows.append((start + EDIT_OFFSET_SECONDS, parameter, edited, timbre))
            rows.append((start + RESTORE_OFFSET_SECONDS, parameter, restored, timbre))
    return tuple(sorted(rows, key=lambda row: row[0]))


def onsets(samples, channel, channels, scale):
    """Return attack times in seconds for one channel of interleaved PCM, from its sample-to-sample change."""
    hop = round(ONSET_HOP_SECONDS * SAMPLE_RATE_HZ)
    width = round(ONSET_WINDOW_SECONDS * SAMPLE_RATE_HZ)
    lane = samples[channel::channels]
    total = list(accumulate((abs(after - before) for before, after in zip(lane, lane[1:])), initial=0))
    level = [(total[start + width] - total[start]) / (width * scale)
             for start in range(0, len(total) - width, hop)]
    lookback = round(ONSET_LOOKBACK_SECONDS / ONSET_HOP_SECONDS)
    refractory = round(ONSET_REFRACTORY_SECONDS / ONSET_HOP_SECONDS)
    found, blocked_until = [], 0
    for index in range(lookback, len(level)):
        if index < blocked_until or level[index] < ONSET_FLOOR:
            continue
        if level[index] >= ONSET_RISE_RATIO * max(level[index - lookback:index]):
            found.append((index * hop + width / 2) / SAMPLE_RATE_HZ)
            blocked_until = index + refractory
    return found


def _fit(steps, times):
    """Least-squares grid origin and period through the onsets."""
    count = len(times)
    mean_step, mean_time = sum(steps) / count, sum(times) / count
    spread = sum((step - mean_step) ** 2 for step in steps)
    period = (sum((step - mean_step) * (time - mean_time) for step, time in zip(steps, times)) / spread
              if spread else STEP_SECONDS)
    return mean_time - period * mean_step, period


def _bar_positions(steps, bar):
    low = bar * STEPS_PER_BAR
    return {step - low for step in steps if low <= step < low + STEPS_PER_BAR}


def expected_positions(positions, bar):
    return {position for position in positions if passes(position_condition(position), bar + 1)}


CHECKED_BARS = (*range(REFERENCE_BARS), *range(POST_FIRST_BAR, TOTAL_BARS))


def _score_lane(lane, found, anchor):
    row = {"lane": lane, "onsets": len(found), "passed": False}
    if len(found) < REFERENCE_BARS:
        return row, ()
    steps = tuple(round((time - anchor) / STEP_SECONDS) for time in found)
    origin, period = _fit(steps, found)
    grid_error = max(abs(time - origin - period * step) for step, time in zip(steps, found))
    reference = set().union(*(_bar_positions(steps, bar) for bar in range(REFERENCE_BARS)))
    positions = reference if is_euclid(lane) else set(range(STEPS_PER_BAR))
    bars = [{"bar": bar, "observed": sorted(_bar_positions(steps, bar)),
             "expected": sorted(expected_positions(positions, bar)),
             "passed": _bar_positions(steps, bar) == expected_positions(positions, bar)}
            for bar in CHECKED_BARS]
    restored = all(_bar_positions(steps, bar) == _bar_positions(steps, bar - POST_FIRST_BAR)
                   for bar in range(POST_FIRST_BAR, TOTAL_BARS))
    period_error = period / STEP_SECONDS - 1.0
    row.update(positions=sorted(positions), grid_error_seconds=grid_error, period_error=period_error,
               bars=bars, restored_matches_reference=restored,
               passed=(grid_error <= GRID_TOLERANCE_SECONDS and abs(period_error) <= MAXIMUM_PERIOD_ERROR and
                       all(bar["passed"] for bar in bars) and restored and
                       (not is_euclid(lane) or len(positions) == EUCLID_PULSES)))
    return row, steps


def score(lane_onsets, lanes):
    """Score each lane's onsets against the grid and condition model, and the two lanes against each other."""
    anchor = min((found[0] for found in lane_onsets if found), default=0.0)
    scored = [_score_lane(lane, found, anchor) for lane, found in zip(lanes, lane_onsets)]
    rows = [row for row, _ in scored]
    pair = {"passed": False}
    if all(steps for _, steps in scored):
        left, right = (dict(zip(steps, found)) for (_, steps), found in zip(scored, lane_onsets))
        shared = sorted(left.keys() & right.keys())
        deltas = [left[step] - right[step] for step in shared]
        common = set(rows[0]["positions"]) & set(rows[1]["positions"])
        same = all(_bar_positions(scored[0][1], bar) & common == _bar_positions(scored[1][1], bar) & common
                   for bar in CHECKED_BARS)
        spread = max(deltas) - min(deltas) if deltas else None
        pair = {"shared_onsets": len(shared), "spacing_spread_seconds": spread, "same_bars": same,
                "passed": len(shared) >= MINIMUM_PAIR_ONSETS and spread <= PAIR_SPREAD_SECONDS and same}
    return {"lanes": rows, "pair": pair, "passed": all(row["passed"] for row in rows) and pair["passed"]}
