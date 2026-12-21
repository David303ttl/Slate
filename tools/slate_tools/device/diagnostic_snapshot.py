# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Decode fixed firmware snapshots and compare hardware observation windows."""
import struct
import re

from slate_tools.common.files import read_json
from slate_tools.common.paths import ROOT

FORMAT = read_json(ROOT / "firmware/generated/diagnostics/diagnostic_format.json")
SNAPSHOT_VERSION = FORMAT["constants"]["snapshot_version"]
COUNTER_BITS = FORMAT["constants"]["word_bytes"] * 8
COUNTER_MASK = (1 << COUNTER_BITS) - 1
MICROSECONDS_PER_SECOND = 1000000
SERVICE_SLICE_LIMIT_US = int(re.search(r'#define SLATE_SERVICE_SLICE_LIMIT_US UINT32_C\((\d+)\)',
    (ROOT / 'firmware/common/service_limits.h').read_text(encoding='utf-8')).group(1))
TELEMETRY_SOURCE = (ROOT / 'firmware/application/synthesis_telemetry.h').read_text(encoding='utf-8')
INPUT_ERROR_BITS = int(re.search(r'telemetry_control_shift = (\d+);', TELEMETRY_SOURCE).group(1))
HELD_SHIFT = int(re.search(r'telemetry_held_shift = (\d+);', TELEMETRY_SOURCE).group(1))
HELD_BITS = int(re.search(r'telemetry_held_bits = (\d+);', TELEMETRY_SOURCE).group(1))
INPUT_ERROR_MASK = (1 << INPUT_ERROR_BITS) - 1
TIMBRE_EVENT_FIELDS = ('timbre_a_event_word', 'timbre_b_event_word')
OUTPUT_SAFETY_FIELDS = ('clipped_samples', 'non_finite_samples', 'conversion_saturations', 'filter_state_resets')
# Campaign windows must be shorter than one DWT wrap (about 25 seconds on R5).
MAX_OBSERVATION_WINDOW_US = 20000000
FIELDS = tuple(FORMAT["fields"])
WIRE = struct.Struct("<" + "I" * len(FIELDS))
PHASE_FIELDS = tuple(FORMAT["phase_fields"])
PHASE_WIRE = struct.Struct("<" + "I" * len(PHASE_FIELDS))
WORKLOAD_FIELDS = tuple(FORMAT['workload_fields'])
WORKLOAD_WIRE = struct.Struct('<' + 'I' * len(WORKLOAD_FIELDS))
MIDI_EDIT_FIELDS = tuple(FORMAT['midi_edit_fields'])
MIDI_EDIT_WIRE = struct.Struct('<' + 'I' * len(MIDI_EDIT_FIELDS))
USB_TIMING_FIELDS = tuple(FORMAT['usb_timing_fields'])
USB_TIMING_WIRE = struct.Struct('<' + 'I' * len(USB_TIMING_FIELDS))
SCOPES = ("dac", "producer", "foreground")
APPLICATION_STACK_BYTES = next(row["size_bytes"] for row in
    read_json(ROOT / "firmware/generated/target/memory_layout.json")["stacks"]
    if row["image_name"] == "application")
NOMINAL_ERRORS = (
    "underrun_frames", "underrun_episodes", "audio_faults",
    "producer_deadline_misses", "foreground_overruns", "panel_loss", "panel_invalid",
    "din_raw_loss", "din_io_faults", "din_event_loss", "din_malformed",
    "usb_raw_loss", "usb_io_faults", "usb_event_loss", "usb_malformed", "usb_faults",
)


def decode(data):
    if len(data) == WIRE.size:
        fields, wire = FIELDS, WIRE
    elif len(data) == PHASE_WIRE.size:
        fields, wire = PHASE_FIELDS, PHASE_WIRE
    elif len(data) == WORKLOAD_WIRE.size:
        fields, wire = WORKLOAD_FIELDS, WORKLOAD_WIRE
    elif len(data) == MIDI_EDIT_WIRE.size:
        fields, wire = MIDI_EDIT_FIELDS, MIDI_EDIT_WIRE
    elif len(data) == USB_TIMING_WIRE.size:
        fields, wire = USB_TIMING_FIELDS, USB_TIMING_WIRE
    else:
        raise ValueError("incorrect diagnostic snapshot length")
    result = dict(zip(fields, wire.unpack(data)))
    if result["version"] != SNAPSHOT_VERSION:
        raise ValueError("unsupported diagnostic snapshot version")
    if fields in (WORKLOAD_FIELDS, MIDI_EDIT_FIELDS, USB_TIMING_FIELDS):
        return result
    if result["timing_available"] not in (0, 1) or not result["block_budget_cycles"]:
        raise ValueError("invalid diagnostic timing metadata")
    return result


def pristine_snapshot(value):
    failures = [field + ' nonzero at startup' for field in NOMINAL_ERRORS if value[field] != 0]
    failures += [field + ' input rejection/loss at startup' for field in TIMBRE_EVENT_FIELDS
                 if value[field] & INPUT_ERROR_MASK]
    return dict(passed=not failures, failures=failures)


def service_cycle_ceiling(core_clock_hz):
    return core_clock_hz * SERVICE_SLICE_LIMIT_US // MICROSECONDS_PER_SECOND


def timbre_held_count(value, timbre):
    if timbre not in ('a', 'b'):
        raise ValueError('timbre telemetry must identify A or B')
    state_word = value['timbre_' + timbre + '_state_word']
    return (state_word >> HELD_SHIFT) & ((1 << HELD_BITS) - 1)


def nominal_window(before, after):
    """Require live DWT observations and no new faults during the measured window."""
    failures = []
    if not before["timing_available"] or not after["timing_available"]:
        failures.append("DWT unavailable")
    elapsed_us = (after["captured_us"] - before["captured_us"]) & COUNTER_MASK
    if not 0 < elapsed_us <= MAX_OBSERVATION_WINDOW_US:
        failures.append("snapshot timestamp outside observation window")
    for scope in SCOPES:
        field = scope + "_samples"
        if after[field] < before[field]:
            failures.append(scope + " sample counter regressed")
        if not observations_advanced(before, after, scope):
            failures.append(scope + " observations did not advance")
    for field in NOMINAL_ERRORS:
        if after[field] != before[field]:
            failures.append(field + " changed")
    for field in TIMBRE_EVENT_FIELDS:
        if (after[field] & INPUT_ERROR_MASK) != (before[field] & INPUT_ERROR_MASK):
            failures.append(field + ' input rejection/loss changed')
    if after["producer_maximum_cycles"] >= after["block_budget_cycles"]:
        failures.append("producer exhausted its block budget")
    return dict(passed=not failures, failures=failures, elapsed_us=elapsed_us,
                producer_margin_cycles=after["block_budget_cycles"] - after["producer_maximum_cycles"])


def observations_advanced(before, after, scope):
    return bool((after[scope + "_sequence"] - before[scope + "_sequence"]) & COUNTER_MASK)


def stack_window(before, after):
    """Check observed application watermark growth and remaining reservation."""
    failures = []
    if not before["timing_available"] or not after["timing_available"]:
        failures.append("timing measurement unavailable")
    previous = before["stack_high_water_bytes"]
    observed = after["stack_high_water_bytes"]
    word_bytes = FORMAT["constants"]["word_bytes"]
    if (not 0 < previous <= observed < APPLICATION_STACK_BYTES or
            previous % word_bytes or observed % word_bytes):
        failures.append("application stack observation unavailable, regressed or exhausted")
    return dict(passed=not failures, failures=failures, high_water_bytes=observed,
                reserved_bytes=APPLICATION_STACK_BYTES,
                remaining_bytes=APPLICATION_STACK_BYTES - observed)


def output_safety_window(before, after):
    counts = {field: dict(before=before[field], after=after[field], delta=after[field] - before[field])
              for field in OUTPUT_SAFETY_FIELDS}
    failures = [field + ' changed or saturated' for field, count in counts.items()
                if count['delta'] or count['after'] == COUNTER_MASK]
    return dict(counts=counts, failures=failures, passed=not failures)
