# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Record and score unattended Timing sequencer playback through REAPER USB I/O."""

import argparse
from functools import lru_cache
import configparser
from contextlib import ExitStack, contextmanager
import csv
import ctypes
from ctypes import wintypes
from hashlib import sha256
import math
import random
from pathlib import Path
import struct
import subprocess
import sys
import time
import traceback
import zlib

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit("Run with the pinned Python using -I -S")
sys.path.insert(0, str(Path(__file__).resolve().parent))

from enter_rom_dfu import run as enter_rom_dfu
from measure_linear import (
    workload_parser,
    ENGINE_FIXTURES,
    ENGINE_MIXES,
    KICK_MIXES,
    PERFORMANCE_ENGINES,
    FM_DEFAULT_ALGORITHM,
    FM_OPERATORS,
    LINEAR_ROOT,
    NOTE_OFF,
    NOTE_ON,
    NOTE_VELOCITY,
    PerformanceControls,
    USB_AUDIO_COVERAGE_FAILURE,
    WAVETABLE_BANK_PAIR,
    _linear_readbacks,
    _pattern_action,
    _record_fixture,
    _select_public_mix,
    _stage_channels,
    apply_fixture,
    run as measure_linear,
    MORPH_DESTINATION,
    MORPH_STATE_ACTIVE,
    set_morph_amount,
    stage_morph_b,
)
from slate_tools.device.parameter_controls import set_value
from slate_tools.device.midi_transport import APPLICATION_PORT, add_din_port_argument, require_din_port
from qualify_panel import NAVIGATION_ENGINES, SETUP_GENERAL, SETUP_GENERAL_HEADINGS, TOOL_LOOP, Panel, page_position
from slate_tools.images.preset_oracle import Oracle, Record, PROGRAM, frame as preset_frame
from slate_tools.images.wavetable_author import factory_single_numbers
from qualify_sub_playback import SCORE_LIMITS, db, dfu_identity
from slate_tools.build.production import image_source_identity
from slate_tools.common.files import read_json, sha256_file, write_json
from slate_tools.common.paths import HARDWARE_SESSIONS, MIDI_MAP, ROOT
from slate_tools.generation.parameter_validation import ENGINE_NAMES
from slate_tools.device import diagnostic_protocol as protocol, public_sysex, rom_entry, usb_audio_setting, windows_usb
from slate_tools.device import diagnostic_snapshot, filter_gain
from slate_tools.device.midi_automation import nrpn_messages, nrpn_wire_value
from slate_tools.device.parameter_controls import parameter_catalog
from slate_tools.device import phase_lock
from slate_tools.device.morph_audio import score_captures as score_morph_captures
from slate_tools.device.reaper_capture import (
    CAPTURE_BUNDLE, CAPTURE_MODULE, REAPER_SCRIPT, ReaperCapture, add_reaper_arguments,
    audio_configuration, input_is_free, stereo_pcm,
)
from slate_tools.device.profile_snapshot import PROFILE
from slate_tools.device.runtime_campaign import Capture
from slate_tools.device.sequencer_audio import (
    CAPTURE_PREROLL_SECONDS,
    CAPTURE_TAIL_SECONDS,
    EXPECTED_DEFAULT_TAKES,
    IDENTITY_PITCH_SHAPE,
    PITCH_SHAPE,
    INTERNAL_CLOCK,
    LINEAR_GATE_PERCENT,
    MAXIMUM_CAMPAIGN_SECONDS,
    MAXIMUM_INCONCLUSIVE_REPEATS,
    MIDI_CLOCKS_PER_QUARTER,
    MIDI_CLOCK_STATUS,
    MIDI_START_STATUS,
    MIDI_STOP_STATUS,
    PHRASES,
    SEMANTIC_CASES,
    SEMANTIC_RELEASE_SECONDS,
    SEMANTIC_SLIDE_SECONDS,
    SECONDS_PER_MINUTE,
    attack_seconds,
    expected_clock_times,
    expected_timeline,
    first_held_key_time,
    held_keys,
    phrase_for_take,
    rescore_report,
    score_musical_controls,
    score_pitch_shape,
    score_take,
    semantic_take_plan,
    shaped_pitch,
    stop_time,
)
from slate_tools.device.sequencer_campaign import (
    PublicParameterEditor,
    counter_delta,
    scenario_settings,
    live_timbres,
    stage_scenario,
)
from slate_tools.device.sub_workload_campaign import capture_window, check_identity
from slate_tools.device.sequencer_audio import align_capture
from slate_tools.device.windows_midi import MidiPort
from slate_tools.generation import parameters
from slate_tools.generation.parameter_validation import midi_group_mask
from slate_tools.images import artifacts

PLAYBACK_SECONDS = 4.0
MODULATION_WORKLOAD_SECONDS = 60
LIVE_RUN_LIMIT_SECONDS = 300
LIVE_CASE_OVERHEAD_SECONDS = 10
LIVE_WINDOW_MINIMUM_SECONDS = 5
FM_QUALIFICATION_ALGORITHMS = ("serial", "full_loop", "dual_mutual", "cascade", "loop_fork", "loop_merge", "trio_drive")
USB_CLOCK_BPM = 120
PUBLIC_FLOAT_READBACK_TOLERANCE = 1.0e-6
MIDI_CLOCK_INTERVAL_SECONDS = SECONDS_PER_MINUTE / (USB_CLOCK_BPM * MIDI_CLOCKS_PER_QUARTER)
NOTE_TRIGGER_INTERVAL_SECONDS = 0.25
NOTE_TRIGGER_GATE_SECONDS = 0.05
MINIMUM_CAPTURE_SECONDS = CAPTURE_PREROLL_SECONDS + PLAYBACK_SECONDS + CAPTURE_TAIL_SECONDS - 0.25
MINIMUM_RELEASE_DROP_DB = 12
START, STOP = MIDI_START_STATUS, MIDI_STOP_STATUS
SEMITONES_PER_OCTAVE = 12
CONTROL_CHANGE = 0xB0
from slate_tools.generation.shared_contracts import midi_wire_definition

ALL_NOTES_OFF = midi_wire_definition()['protocol_controllers']['all_notes_off']
AUDIO_SCENARIOS = (
    "direct_linear_clock",
    "linear_note",
    "euclidean_direct",
    "euclidean_linear_driver",
    "acid_clock",
    "acid_euclidean",
    "mixed_linear_acid",
    "mixed_euclidean_acid",
)
HEALTH_FAULTS = diagnostic_snapshot.NOMINAL_ERRORS
PHASE_FAULTS = diagnostic_snapshot.OUTPUT_SAFETY_FIELDS
USB_AUDIO_FAULTS = (
    "usb_audio_missed_packets",
    "usb_audio_silence_frames",
    "usb_audio_dropped_frames",
    "usb_audio_faults",
)
OUTPUT_MODE = "output.mode"
TIMBRE_MUTE = "output.timbre_mute"
OUTPUT_CONTROL_MIXES = (("sub", "sub"), ("acid", "acid"), ("wavetable", "sub"))
OUTPUT_CONTROL_PHRASES = ("tie_wrap", "diagnostic")
OUTPUT_CONTROL_SOURCES = {
    ("sub", 0): {"engine.sub.osc.pulse_level": 1.0, "engine.sub.osc.sub_level": 0.5},
    ("sub", 1): {"engine.sub.osc.saw_level": 0.0, "engine.sub.osc.pulse_level": 1.0},
    ("acid", 1): {"engine.acid.osc.waveform": "square"},
}
OUTPUT_CONTROL_WINDOWS = (
    ("mix", (False, False)), ("split", (False, False)), ("split", (True, False)),
    ("split", (False, True)), ("mix", (False, True)), ("mix", (True, True)),
    ("mix", (False, False)),
)
OUTPUT_CAPTURE_PREROLL_SECONDS = 5.0
OUTPUT_CAPTURE_WINDOW_SECONDS = 1.0
OUTPUT_CAPTURE_SETTLE_SECONDS = 0.4


def require(actual, expected, name):
    if actual != expected:
        raise ValueError(f'{name}: expected {expected!r}, observed {actual!r}')


def round_trip(client, target, wire, *, confirm=None):
    transaction, final = client.upload(target, wire, guard=client.sound_guard(target))
    request = ('import_commit', target, transaction, final)
    status, body = client.request(*request, body=client.session_body())
    if status == 'confirm':
        if confirm is not None:
            confirm(request)
        else:
            parsed = public_sysex.unpack('confirm', body)
            st, _ = client.confirm_decision(target, parsed['confirm_token'], True)
            require(st, 'ok', f'{target} confirm_decision')
            require(client.export(target), wire, f'{target} round trip')
            return
    elif status not in ('busy', 'ok'):
        raise ValueError(f'import {target} returned {status}')
    # Poll the original final request and discard its terminal result before replaying it.
    require(client.complete(*request, body=client.session_body()), b'', 'import completion')
    require(client.complete(*request, body=client.session_body()), b'', 'terminal receipt replay')
    require(client.export(target), wire, f'{target} round trip')


def rms_db(samples, scale=1):
    return db(math.sqrt(math.fsum(value * value for value in samples) / len(samples)) / scale)


def score_audio(path, playback_seconds=PLAYBACK_SECONDS):
    """Score audible playback, final cleanup, clipping and exact capture format."""
    values, scale, rate, frames, channels = stereo_pcm(path)
    seconds = frames / rate
    if seconds < MINIMUM_CAPTURE_SECONDS:
        raise ValueError("REAPER capture ended before the cleanup window")

    def window(first, last):
        start = round(first * rate) * channels
        stop = min(len(values), round(last * rate) * channels)
        if not 0 <= start < stop <= len(values):
            raise ValueError("audio score window is outside the capture")
        return values[start:stop]

    active = window(CAPTURE_PREROLL_SECONDS + 0.5,
                    CAPTURE_PREROLL_SECONDS + playback_seconds - 0.25)
    tail = window(seconds - 0.5, seconds - 0.1)
    active_db = rms_db(active, scale)
    tail_db = rms_db(tail, scale)
    peak = max(abs(min(values)), max(values)) / scale
    checks = {
        "audible": active_db >= SCORE_LIMITS["minimum_held_dbfs"],
        "cleanup": active_db - tail_db >= MINIMUM_RELEASE_DROP_DB,
        "peak": peak < SCORE_LIMITS["maximum_capture_peak"],
    }
    return {
        "path": str(path),
        "sha256": sha256_file(path),
        "frames": frames,
        "seconds": seconds,
        "active_dbfs": active_db,
        "tail_dbfs": tail_db,
        "peak": peak,
        "checks": checks,
        "passed": all(checks.values()),
    }


def run_task(output, *arguments):
    command = [sys.executable, "-I", "-S", str(ROOT / "tools/slate.py"), *arguments]
    result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
    (output / ("-".join(arguments) + ".log")).write_text(result.stdout + result.stderr, encoding="utf-8")
    if result.returncode:
        raise RuntimeError(f"Slate task failed: {' '.join(arguments)}")


def device_task(output, task, *arguments):
    before = set(HARDWARE_SESSIONS.iterdir()) if HARDWARE_SESSIONS.is_dir() else set()
    run_task(output, task, *arguments)
    created = set(HARDWARE_SESSIONS.iterdir()) - before
    matches = []
    for directory in created:
        record = directory / "execution.json"
        if record.is_file() and read_json(record).get("task") == task:
            matches.append(directory)
    if len(matches) != 1:
        raise RuntimeError(f"{task} did not create one evidence session")
    return matches[0]


def fresh_timing(arguments):
    """Verify, program and boot the current Timing application without operator input."""
    run_task(arguments.output, "verify")
    run_task(arguments.output, "verify-timing")
    run_task(arguments.output, "verify-capture")
    rom_devices = windows_usb.device_paths()
    if len(rom_devices) > 1:
        raise RuntimeError("multiple ROM DFU devices present")
    if not rom_devices:
        enter_rom_dfu(arguments.usb_port)
    flash = device_task(arguments.output, "flash-application", "--profile", "timing")
    return device_task(arguments.output, "exit-rom-dfu", "--session", flash.name)


def playback_events(scenario):
    """Return one bounded USB transport and trigger schedule."""
    events = [(0.0, START, 0, 0)]
    clock = 0.0
    while clock < PLAYBACK_SECONDS:
        events.append((clock, MIDI_CLOCK_STATUS, 0, 0))
        clock += MIDI_CLOCK_INTERVAL_SECONDS
    if scenario == "linear_note":
        events.append((0.15, NOTE_ON, LINEAR_ROOT, NOTE_VELOCITY))
        events.append((0.15 + NOTE_TRIGGER_GATE_SECONDS, NOTE_OFF, LINEAR_ROOT, 0))
        trigger = 0.40
        note = LINEAR_ROOT + 1
        while trigger < PLAYBACK_SECONDS - 0.25:
            events.append((trigger, NOTE_ON, note, NOTE_VELOCITY))
            events.append((trigger + NOTE_TRIGGER_GATE_SECONDS, NOTE_OFF, note, 0))
            trigger += NOTE_TRIGGER_INTERVAL_SECONDS
            note = LINEAR_ROOT + 1 + (note - LINEAR_ROOT) % 7
    events.append((PLAYBACK_SECONDS, STOP, 0, 0))
    return tuple(sorted(events, key=lambda row: row[0]))


def timed_playback(outgoing, scenario):
    origin = time.perf_counter()
    trace = []
    for due, status, data1, data2 in playback_events(scenario):
        remaining = origin + due - time.perf_counter()
        if remaining > 0:
            time.sleep(remaining)
        outgoing.short(status, data1, data2)
        trace.append({"due_seconds": due, "status": status, "data1": data1, "data2": data2,
                      "sent_seconds": time.perf_counter() - origin})
    return trace


def configure_sound(capture, controls, engines):
    sub_mask = sum(1 << index for index, engine in enumerate(engines) if engine == "sub")
    fixtures = {}
    if sub_mask:
        fixtures["sub"] = apply_fixture(capture, "alternate", sub_mask)
    for timbre, engine in enumerate(engines):
        for parameter, value in ENGINE_FIXTURES.get(engine, ()):
            controls.set(parameter, value, timbre)
        controls.set("output.timbre_level", -18.0, timbre)
    return fixtures


SEMANTIC_OUTPUT_LEVEL_DB = -12.0
SEMANTIC_DECAY_SECONDS = 0.08
SEMANTIC_SUSTAIN_LEVEL = 0.72
SEMANTIC_FILTER_ATTACK_SECONDS = 0.005
SEMANTIC_FILTER_DECAY_SECONDS = 0.10
SEMANTIC_FILTER_SUSTAIN_LEVEL = 0.35
SEMANTIC_FILTER_RELEASE_SECONDS = 0.12
SEMANTIC_FILTER_AMOUNT = 0.22
SEMANTIC_ACCENT_FILTER = 0.55
SEMANTIC_ACCENT_LEVEL_DB = 3.0
SEMANTIC_LOWPASS_CUTOFF = 0.72
SEMANTIC_LOWPASS_RESONANCE = 0.20
SEMANTIC_ACID_CUTOFF = 0.50
SEMANTIC_ACID_RESONANCE = 0.40
SEMANTIC_ACID_TRACK = 0.25
SEMANTIC_WAVETABLE_BANK = factory_single_numbers()[0]
SEMANTIC_WAVETABLE_FRAME = 1
MIDI_CLOCK_SPIN_SECONDS = 0.003
MIDI_CLOCK_PACING_RECOVERY_SECONDS = 0.00025


def error_text(error):
    """Return `Type: message` with the innermost failing source line."""
    frame = traceback.extract_tb(error.__traceback__)[-1:] if error.__traceback__ else ()
    where = "".join(f" at {Path(row.filename).name}:{row.lineno} {row.line}" for row in frame)
    return f"{type(error).__name__}: {error}{where}"


def _set_readback(editor, name, value, timbre):
    editor.set(name, value, timbre)
    observed = editor.read(name, timbre)
    matches = (math.isclose(observed, value, rel_tol=0.0,
                            abs_tol=PUBLIC_FLOAT_READBACK_TOLERANCE)
               if isinstance(value, float) else observed == value)
    if not matches:
        raise RuntimeError(f"{name} readback differs on timbre {timbre}: {observed!r}")
    return {"timbre": "ab"[timbre], "parameter": name, "value": observed}


def stage_mixed_output(controls, editor):
    controls.set(OUTPUT_MODE, "mix")
    for timbre in range(2):
        _set_readback(editor, TIMBRE_MUTE, 0, timbre)


def _semantic_patch(editor, take, timbre, *, level_db=SEMANTIC_OUTPUT_LEVEL_DB, output_controls=False):
    common = (
        ("env.amp.attack.duration", attack_seconds(take)),
        ("env.amp.decay.duration", SEMANTIC_DECAY_SECONDS),
        ("env.amp.sustain_ramp.target", SEMANTIC_SUSTAIN_LEVEL),
        ("env.amp.release.duration", SEMANTIC_RELEASE_SECONDS),
        ("env.filter.attack.duration", SEMANTIC_FILTER_ATTACK_SECONDS),
        ("env.filter.decay.duration", SEMANTIC_FILTER_DECAY_SECONDS),
        ("env.filter.sustain_ramp.target", SEMANTIC_FILTER_SUSTAIN_LEVEL),
        ("env.filter.release.duration", SEMANTIC_FILTER_RELEASE_SECONDS),
        ("env.filter.amount", SEMANTIC_FILTER_AMOUNT),
        ("accent.filter", SEMANTIC_ACCENT_FILTER),
        ("accent.level", SEMANTIC_ACCENT_LEVEL_DB),
        ("output.timbre_level", level_db),
    )
    engine_settings = {
        "sub": (
            ("engine.sub.osc.register", "REGISTER_8"),
            ("engine.sub.osc.saw_level", 1.0),
            ("engine.sub.osc.pulse_level", 0.0),
            ("engine.sub.osc.sub_level", 0.0),
            ("engine.sub.osc.noise_level", 0.0),
            ("filter.utility.base", 0.0),
            ("filter.utility.width", 1.0),
            ("filter.synthesis.lowpass.cutoff", SEMANTIC_LOWPASS_CUTOFF),
            ("filter.synthesis.lowpass.resonance", SEMANTIC_LOWPASS_RESONANCE),
            ("engine.sub.articulation.portamento_mode", "ON"),
            ("engine.sub.articulation.portamento_time", SEMANTIC_SLIDE_SECONDS),
        ),
        "acid": (
            ("engine.acid.osc.waveform", "saw"),
            ("engine.acid.slide.time", SEMANTIC_SLIDE_SECONDS),
            ("filter.synthesis.lowpass.cutoff", SEMANTIC_ACID_CUTOFF),
            ("filter.synthesis.lowpass.resonance", SEMANTIC_ACID_RESONANCE),
            ("filter.synthesis.lowpass.track", SEMANTIC_ACID_TRACK),
        ),
        "wavetable": (
            ("engine.wt.osc1.bank", SEMANTIC_WAVETABLE_BANK),
            ("engine.wt.osc2.bank", SEMANTIC_WAVETABLE_BANK),
            ("engine.wt.osc1.frame", SEMANTIC_WAVETABLE_FRAME),
            ("engine.wt.osc1.level", 1.0),
            ("engine.wt.osc2.level", 0.0),
            ("filter.utility.base", 0.0),
            ("filter.utility.width", 1.0),
            ("filter.synthesis.lowpass.cutoff", SEMANTIC_LOWPASS_CUTOFF),
            ("filter.synthesis.lowpass.resonance", SEMANTIC_LOWPASS_RESONANCE),
            ("engine.wt.articulation.portamento_mode", "ON"),
            ("engine.wt.articulation.portamento_time", SEMANTIC_SLIDE_SECONDS),
        ),
        "fm": (
            ("filter.synthesis.lowpass.cutoff", SEMANTIC_LOWPASS_CUTOFF),
            ("filter.synthesis.lowpass.resonance", SEMANTIC_LOWPASS_RESONANCE),
        ),
    }
    engine = take["engine"]
    applicable = _engine_parameters(engine)
    settings = {name: value for name, value in common + engine_settings[engine] if name in applicable}
    settings.update(IDENTITY_PITCH_SHAPE)
    patch = take.get("patch", {})
    foreign = sorted(set(patch) - applicable)
    if foreign:
        raise ValueError(f"{take['label']}: patch parameters do not apply to {engine}: {foreign}")
    settings.update(patch)
    if output_controls:
        settings.update(OUTPUT_CONTROL_SOURCES.get((engine, timbre), {}))
    return [_set_readback(editor, name, value, timbre) for name, value in settings.items()]


@lru_cache(maxsize=None)
def _engine_parameters(engine):
    """Names of the generated parameters that apply to the engine."""
    definition, _ = parameters.inputs()
    return frozenset(row["name"] for row in definition["parameters"] if not row["engines"] or engine in row["engines"])


def _semantic_phrase(editor, controls, outgoing, take, timbre):
    phrase = phrase_for_take(take)
    readback = []
    mode = take["mode"]
    root = take["root"]
    if mode == "linear":
        controls.record(outgoing, timbre, tuple(step.value for step in phrase), root=root)
        readback.append(_set_readback(editor, "linear.gate_percent", LINEAR_GATE_PERCENT, timbre))
        for index, step in enumerate(phrase):
            observed_kind = editor.read("linear.step_kind", timbre, index)
            if observed_kind != step.kind:
                raise RuntimeError(f"LINEAR step kind differs on {'ab'[timbre]}:{index}")
            row = {"timbre": "ab"[timbre], "parameter": "linear.step_kind",
                   "index": index, "value": observed_kind}
            if step.pitch is not None:
                observed_offset = editor.read("linear.step_offset", timbre, index)
                if observed_offset != step.pitch - root:
                    raise RuntimeError(f"LINEAR pitch differs on {'ab'[timbre]}:{index}")
                row["offset"] = observed_offset
            readback.append(row)
    else:
        readback.extend((
            _set_readback(editor, "linear.mode", "acid", timbre),
            _set_readback(editor, "acid.root", root, timbre),
            _set_readback(editor, "acid.length", len(phrase), timbre),
            _set_readback(editor, "acid.meter", "four_four", timbre),
            _set_readback(editor, "acid.grid",
                          "triplet" if take["division"] == "fraction_1_8_triplet" else "straight",
                          timbre),
        ))
        octave_codes = {choice["name"]: choice["nrpn_code"]
                        for choice in editor.parameters["acid.pitch_octave"]["choices"]}
        octave_names = {code: name for name, code in octave_codes.items()}
        upper_c = editor.parameters["acid.pitch_note"]["native"]["max"]
        pitch_index = 0
        for index, step in enumerate(phrase):
            editor.set("acid.time_kind", step.kind, timbre, index=index)
            observed = editor.read("acid.time_kind", timbre, index=index)
            if observed != step.kind:
                raise RuntimeError(f"acid.time_kind[{index}] readback differs on {'ab'[timbre]}")
            readback.append({"timbre": "ab"[timbre], "parameter": "acid.time_kind",
                             "index": index, "value": observed})
            if step.pitch is None:
                continue
            octave, note = divmod(step.pitch - root, SEMITONES_PER_OCTAVE)
            octave_code = octave_codes["base"] + octave
            if octave_code not in octave_names and note == 0 and octave_code - 1 in octave_names:
                octave_code, note = octave_code - 1, upper_c
            if octave_code not in octave_names:
                raise ValueError(f"native Pattern cannot encode MIDI {step.pitch} at root {root}")
            cells = (
                ("acid.pitch_note", note),
                ("acid.pitch_octave", octave_names[octave_code]),
                ("acid.pitch_accent", int(step.accent)),
                ("acid.pitch_slide", int(step.slide_out)),
            )
            for name, expected in cells:
                editor.set(name, expected, timbre, index=pitch_index)
                observed = editor.read(name, timbre, index=pitch_index)
                if observed != expected:
                    raise RuntimeError(f"{name}[{pitch_index}] readback differs on {'ab'[timbre]}")
                readback.append({"timbre": "ab"[timbre], "parameter": name,
                                 "index": pitch_index, "value": observed})
            pitch_index += 1
    generated_division = ("fraction_1_12" if take["division"] == "fraction_1_8_triplet"
                          else take["division"])
    division = generated_division if mode == "linear" else "fraction_1_16"
    readback.extend((
        _set_readback(editor, "linear.division", division, timbre),
        _set_readback(editor, "euclidean.source_division", generated_division, timbre),
        _set_readback(editor, "sequencer.trigger", "clock", timbre),
        _set_readback(editor, "transport.internal_tempo", take["tempo_bpm"], timbre),
    ))
    return readback


def stage_semantic_take(controls, editor, outgoing, take):
    active = 0 if take["active_timbre"] == "a" else 1
    inactive = 1 - active
    controls.command("transport.command", "stop")
    for timbre in range(2):
        outgoing.short(CONTROL_CHANGE | timbre, ALL_NOTES_OFF, 0)
        _set_readback(editor, "linear.mode", "off", timbre)
    engines = ["sub", "sub"]
    engines[active] = take["engine"]
    selected = _select_public_mix(controls, editor, tuple(engines))
    internal = take["clock"] == INTERNAL_CLOCK
    clock_source = "internal_master" if internal else take["clock"].removesuffix("_loss_reacquisition")
    controls.set("transport.clock_source", clock_source)
    controls.expect("transport.clock_source", clock_source)
    transport = {"clock_source": clock_source}
    staged = _semantic_patch(editor, take, active)
    staged.extend(_semantic_phrase(editor, controls, outgoing, take, active))
    if internal:
        transport["tempo_bpm"] = take["tempo_bpm"]
    playing_pattern = None
    if take["mode"] == "native":
        status = editor.client.pattern_status(public_sysex.ACID_PATTERN, active)
        slot = status["editor"]["slot"]
        intended = {"slot": slot, **status["working"][slot]}
        _, _, status = _pattern_action(editor.client, "queue", active, intended)
        playing_pattern = status["playing"]
        if playing_pattern != intended or status["queued"] is not None:
            raise RuntimeError("staged native Pattern is not the stopped playback snapshot")
    if editor.read("linear.mode", inactive) != "off":
        raise RuntimeError("inactive timbre sequencer is not stopped")
    return {"selected_engines": selected, "active_timbre": "ab"[active],
            "inactive_timbre": "ab"[inactive], "readback": staged,
            "playing_pattern": playing_pattern, "transport": transport}


def semantic_playback_events(take):
    timeline = expected_timeline(take)
    clocks = expected_clock_times(take, timeline)
    drive = filter_gain.cell_messages(take, timeline) if "cells" in take else ()
    schedule = ((0.0, START, 0, 0),
                *((due, MIDI_CLOCK_STATUS, 0, 0) for due in clocks),
                *drive)
    return (*sorted(schedule, key=lambda row: row[0]), (stop_time(take, timeline), STOP, 0, 0))


@contextmanager
def midi_clock_priority():
    scheduler = ctypes.WinDLL("avrt", use_last_error=True)
    enter = scheduler.AvSetMmThreadCharacteristicsW
    enter.argtypes = (wintypes.LPCWSTR, ctypes.POINTER(wintypes.DWORD))
    enter.restype = wintypes.HANDLE
    leave = scheduler.AvRevertMmThreadCharacteristics
    leave.argtypes = (wintypes.HANDLE,)
    leave.restype = wintypes.BOOL
    task_index = wintypes.DWORD()
    handle = enter("Audio", ctypes.byref(task_index))
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        yield
    finally:
        if not leave(handle):
            raise ctypes.WinError(ctypes.get_last_error())


def timed_semantic_playback(outgoing, controls, take):
    trace = []
    schedule = semantic_playback_events(take)
    pulse_seconds = SECONDS_PER_MINUTE / (take["tempo_bpm"] * MIDI_CLOCKS_PER_QUARTER)
    minimum_spacing = pulse_seconds - MIDI_CLOCK_PACING_RECOVERY_SECONDS
    next_pulse = 0.0
    internal = take["clock"] == INTERNAL_CLOCK
    with midi_clock_priority():
        origin = time.perf_counter()
        for due, status, data1, data2 in schedule:
            deadline = origin + (max(due, next_pulse) if status == MIDI_CLOCK_STATUS else due)
            remaining = deadline - time.perf_counter()
            if remaining > MIDI_CLOCK_SPIN_SECONDS:
                time.sleep(remaining - MIDI_CLOCK_SPIN_SECONDS)
            while time.perf_counter() < deadline:
                pass
            sent = time.perf_counter() - origin
            row = {"due_seconds": due, "status": status, "data1": data1, "data2": data2,
                   "sent_seconds": sent, "sent_qpc_seconds": origin + sent}
            if internal:
                controls.command("transport.command", "start" if status == START else "stop")
                row.update(transport="parameter", acknowledged_seconds=time.perf_counter() - origin)
            else:
                outgoing.short(status, data1, data2)
                if status in (START, STOP):
                    row["transport"] = "realtime"
            if status == MIDI_CLOCK_STATUS:
                next_pulse = sent + minimum_spacing
            trace.append(row)
    return trace


def _optional_snapshot(capture, kind=None):
    try:
        return capture.read(kind) if kind is not None else capture.read()
    except (OSError, RuntimeError, TimeoutError, ValueError) as error:
        return {"unavailable": error_text(error)}


def preflight(arguments):
    missing = [str(path) for path in (arguments.project, REAPER_SCRIPT) if not path.is_file()]
    missing.extend(str(path) for path in (arguments.reaper, arguments.reaper_config) if not path.is_file())
    project = arguments.project.read_text(encoding="utf-8") if arguments.project.is_file() else ""
    for token in ('NAME "Slate USB MIDI"', 'NAME "Slate Capture VST3"', "Slate Capture.vst3"):
        if token not in project:
            missing.append(f"project token: {token}")
    definition, _ = parameters.inputs()
    generated = {row["name"] for row in definition["parameters"]}
    required = {
        "linear.mode", "sequencer.trigger", "linear.division", "linear.gate_percent",
        "transport.internal_tempo",
        "acid.pitch_note", "acid.pitch_octave", "acid.pitch_accent", "acid.pitch_slide",
        "acid.time_kind", "accent.level", "accent.filter", "engine.acid.slide.time",
        "engine.wt.osc1.bank", "engine.wt.osc2.bank", "engine.wt.osc1.frame", "output.timbre_level", OUTPUT_MODE, TIMBRE_MUTE,
        "filter.synthesis.lowpass.type", "filter.synthesis.lowpass.resonance",
        "filter.synthesis.lowpass.bass_comp", filter_gain.DRIVE,
    }
    missing.extend("generated parameter: " + name for name in sorted(required - generated))
    if "queue" not in public_sysex.WIRE["library_families"]["pattern"]["actions"]:
        missing.append("generated public Pattern queue action")
    if not (CAPTURE_BUNDLE / CAPTURE_MODULE).is_file():
        missing.append("published Slate Capture VST3 from verify-capture")
    profile = configparser.ConfigParser(interpolation=None, strict=False)
    if arguments.reaper_config.is_file():
        profile.read(arguments.reaper_config, encoding="utf-8-sig")
    try:
        audio_configuration(profile, arguments.audio)
    except RuntimeError as error:
        missing.append(str(error))
    return {
        "passed": not missing,
        "missing": missing,
        "project": str(arguments.project),
        "project_sha256": sha256_file(arguments.project) if arguments.project.is_file() else None,
        "script_sha256": sha256_file(REAPER_SCRIPT) if REAPER_SCRIPT.is_file() else None,
        "reaper": str(arguments.reaper),
        "reaper_configuration": str(arguments.reaper_config),
        "semantic_cases": list(SEMANTIC_CASES),
        "default_take_count": len(semantic_take_plan()),
        "integration_scenarios": list(AUDIO_SCENARIOS),
        "integration_engine_mixes": list(ENGINE_MIXES),
    }


DIRECT_PITCH_KEYS = (48, 61, 67)
DIRECT_NOTE_SECONDS = 1.0
PITCH_SHAPE_TAKE = {"engine": "sub", "phrase": "notes_rests_ties"}


def _write_pitch_shape(editor, shape, timbre=0):
    for name, value in shape.items():
        _set_readback(editor, name, value, timbre)


def record_pitch_shape(reaper, editor, play, seconds, expected_keys=None):
    """Record timbre A unshaped and shaped, restore the identity shape and score the key mapping."""
    paths = {}
    for name, shape in (("identity", IDENTITY_PITCH_SHAPE), ("shaped", PITCH_SHAPE)):
        _write_pitch_shape(editor, shape)
        reaper.record("pitch-" + name)
        time.sleep(CAPTURE_PREROLL_SECONDS)
        play()
        time.sleep(CAPTURE_TAIL_SECONDS)
        paths[name] = reaper.stop()["path"]
    _write_pitch_shape(editor, IDENTITY_PITCH_SHAPE)
    return score_pitch_shape(paths["identity"], paths["shaped"], PITCH_SHAPE, CAPTURE_PREROLL_SECONDS,
                             CAPTURE_PREROLL_SECONDS + seconds, expected_keys)


def rescore_pitch_shape(row, base):
    paths = [Path(row[name]["path"]) for name in ("identity", "shaped")]
    paths = [path if path.is_absolute() else (base / path).resolve() for path in paths]
    scored = score_pitch_shape(*paths, row["shape"], *row["window_seconds"], row["expected_keys"])
    if any(scored[name]["sha256"] != row[name]["sha256"] for name in ("identity", "shaped")):
        raise ValueError("pitch-shape WAV differs from the recorded capture")
    return scored


def _prepare_pitch_shape_timbre(controls, editor):
    """Timbre A on the semantic SUB patch; B muted so the mono mix carries A alone."""
    controls.select_mix(("sub", "sub"))
    _semantic_patch(editor, PITCH_SHAPE_TAKE, 0)
    _set_readback(editor, TIMBRE_MUTE, 0, 0)
    _set_readback(editor, TIMBRE_MUTE, 1, 1)


def run_direct_pitch_shape(arguments):
    """Play held direct USB notes on timbre A, unshaped and shaped, on the current Timing image."""
    arguments.output.mkdir(parents=True)
    report = {"mode": "direct-pitch-shape", "passed": False, "panel": [], "cases": []}
    output = arguments.output / "sequencer-reaper.json"
    reaper = None
    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        image = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if image["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        report["image"] = image
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        with MidiPort(arguments.usb_port, incoming=True) as incoming, MidiPort(arguments.usb_port) as outgoing:
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            controls = PerformanceControls(capture)
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(
                client, read_json(MIDI_MAP), definition)
            controls.set("midi.usb.rx", 1)
            controls.set("midi.usb.rx.groups", midi_group_mask(definition["midi_groups"]))
            _stage_channels(controls)
            controls.command("transport.command", "stop")
            for timbre in range(2):
                _set_readback(editor, "linear.mode", "off", timbre)
            _prepare_pitch_shape_timbre(controls, editor)

            def play():
                for key in DIRECT_PITCH_KEYS:
                    outgoing.short(NOTE_ON, key, NOTE_VELOCITY)
                    time.sleep(DIRECT_NOTE_SECONDS)
                    outgoing.short(NOTE_OFF, key, 0)

            row = record_pitch_shape(reaper, editor, play, len(DIRECT_PITCH_KEYS) * DIRECT_NOTE_SECONDS,
                                     DIRECT_PITCH_KEYS)
            _set_readback(editor, TIMBRE_MUTE, 0, 1)
            report["cases"].append({"label": "direct", **row})
            report["passed"] = row["passed"]
    except Exception as error:
        report["error"] = error_text(error)
    finally:
        if reaper is not None:
            reaper.close()
        write_json(output, report)
    return 0 if report["passed"] else 1


KEY_EDIT_CASES = ("steady", "edit-bar", "edit-burst", "edit-burst-b")
KEY_EDIT_REPORT = "key-edits-reaper.json"
KEY_EDIT_WINDOW_SECONDS = 10.0
KEY_EDIT_TEMPO_BPM = 120
KEY_EDIT_BEATS_PER_BAR = 4
KEY_EDIT_BAR_SECONDS = KEY_EDIT_BEATS_PER_BAR * SECONDS_PER_MINUTE / KEY_EDIT_TEMPO_BPM
KEY_EDIT_BURST_INTERVAL_SECONDS = 0.05
KEY_EDIT_TRANSITION_SECONDS = 0.4
KEY_EDIT_BAR_MARGIN_SECONDS = 0.1
KEY_EDIT_MINIMUM_VOICED_WINDOWS = 10
KEY_EDIT_MINIMUM_DOMINANT_KEYS = 2
KEY_EDIT_PHRASE_KEYS = tuple(sorted({step.pitch for step in PHRASES["notes_rests_ties"] if step.pitch is not None}))
KEY_EDIT_FIELDS = tuple(PITCH_SHAPE)
ALT_PITCH_SHAPE = {**PITCH_SHAPE, "pitch.transpose_semitone": 0}


def key_edit_shape_keys(shape):
    """Return the sorted keys that the phrase's pitches sound under a pitch shape."""
    return tuple(sorted({shaped_pitch({**IDENTITY_PITCH_SHAPE, **shape}, key) for key in KEY_EDIT_PHRASE_KEYS}))


def key_edit_bar_count(seconds):
    return int(seconds // KEY_EDIT_BAR_SECONDS)


def key_edit_initial_shape(case):
    return dict(IDENTITY_PITCH_SHAPE if case == "edit-burst" else PITCH_SHAPE)


def key_edit_bars(case, seconds):
    """Return (expected, other) pitch shapes per full bar, or None when the window has no bar check."""
    count = key_edit_bar_count(seconds)
    if case in ("steady", "edit-burst-b"):
        return [(PITCH_SHAPE, ALT_PITCH_SHAPE)] * count
    if case == "edit-bar":
        return [(PITCH_SHAPE, ALT_PITCH_SHAPE) if bar % 2 == 0 else (ALT_PITCH_SHAPE, PITCH_SHAPE)
                for bar in range(count)]
    return None


def key_edit_schedule(case, seconds):
    """Return (due_seconds, parameter, value) KEY edits relative to the window start."""
    if case == "edit-bar":
        bars = key_edit_bars(case, seconds)
        return tuple((bar * KEY_EDIT_BAR_SECONDS, "pitch.transpose_semitone",
                      bars[bar][0]["pitch.transpose_semitone"]) for bar in range(1, len(bars)))
    if case in ("edit-burst", "edit-burst-b"):
        edits = []
        for index in range(round(seconds / KEY_EDIT_BURST_INTERVAL_SECONDS)):
            field = KEY_EDIT_FIELDS[index % len(KEY_EDIT_FIELDS)]
            shape = PITCH_SHAPE if index // len(KEY_EDIT_FIELDS) % 2 == 0 else IDENTITY_PITCH_SHAPE
            edits.append((index * KEY_EDIT_BURST_INTERVAL_SECONDS, field, shape[field]))
        return tuple(edits)
    return ()


class KeyEditTraffic:
    """Send scheduled NRPN KEY edits on the USB MIDI port from the profiled window's tick."""

    def __init__(self, outgoing, routes, schedule, timbre=0):
        self.outgoing = outgoing
        self.routes = routes
        self.schedule = schedule
        self.channel = timbre
        self.cursor = 0
        self.sent_seconds = []

    def __call__(self, elapsed):
        count = 0
        while self.cursor < len(self.schedule) and self.schedule[self.cursor][0] <= elapsed:
            _, parameter, value = self.schedule[self.cursor]
            route = self.routes[parameter]
            for message in nrpn_messages(route, self.channel, nrpn_wire_value(route, value)):
                self.outgoing.short(*message)
                count += 1
            self.sent_seconds.append(elapsed)
            self.cursor += 1
        return dict(usb=count, din=0)


def score_key_bars(path, bars):
    """Require each full bar's dominant keys to lie within its expected shape's keys."""
    rows = []
    for index, (expected_shape, other_shape) in enumerate(bars):
        start = CAPTURE_PREROLL_SECONDS + index * KEY_EDIT_BAR_SECONDS + KEY_EDIT_TRANSITION_SECONDS
        stop = CAPTURE_PREROLL_SECONDS + (index + 1) * KEY_EDIT_BAR_SECONDS - KEY_EDIT_BAR_MARGIN_SECONDS
        analysis = held_keys(path, start, stop)
        expected = key_edit_shape_keys(expected_shape)
        dominant = analysis["dominant_keys"]
        rows.append(dict(
            bar=index, window_seconds=[start, stop], voiced_windows=analysis["voiced_windows"],
            dominant_keys=dominant, expected_keys=list(expected), other_keys=list(key_edit_shape_keys(other_shape)),
            passed=(analysis["voiced_windows"] >= KEY_EDIT_MINIMUM_VOICED_WINDOWS and
                    len(dominant) >= KEY_EDIT_MINIMUM_DOMINANT_KEYS and
                    set(dominant) <= set(expected))))
    return dict(bars=rows, passed=bool(rows) and all(row["passed"] for row in rows))


def run_key_edits(arguments):
    """Record sequencer playback over USB while KEY edits arrive, profiling each window on the Timing image."""
    from slate_tools.device import profile_snapshot

    seconds = KEY_EDIT_WINDOW_SECONDS if arguments.seconds is None else arguments.seconds
    if key_edit_bar_count(seconds) < 2:
        raise SystemExit("--key-edits needs at least two full bars per window")
    planned = len(KEY_EDIT_CASES) * (seconds + CAPTURE_PREROLL_SECONDS + CAPTURE_TAIL_SECONDS +
                                     LIVE_CASE_OVERHEAD_SECONDS)
    if planned > LIVE_RUN_LIMIT_SECONDS:
        raise SystemExit(f"{len(KEY_EDIT_CASES)} windows plan {planned:.0f} s, above the "
                         f"{LIVE_RUN_LIMIT_SECONDS} s live-run limit")
    arguments.output.mkdir(parents=True)
    report = {"mode": "key-edits", "passed": False, "window_seconds": seconds,
              "live_limit_seconds": LIVE_RUN_LIMIT_SECONDS, "runner_sha256": sha256_file(Path(__file__)),
              "panel": [], "cases": []}
    output = arguments.output / KEY_EDIT_REPORT
    reaper = None
    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        image = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if image["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        report["image"] = image
        report["dfu_exit"] = str(exit_session)
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        mapping = read_json(MIDI_MAP)
        routes = {row["parameter"]: row for row in mapping["nrpn"]}
        base_take = semantic_take_plan("pitch_shape")[0]
        groups = (profile_snapshot.PROFILE["groups"]["foreground"]
                  | profile_snapshot.PROFILE["groups"]["runtime_detail"])
        with MidiPort(arguments.usb_port, incoming=True) as incoming, MidiPort(arguments.usb_port) as outgoing:
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            controls = PerformanceControls(capture)
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(client, mapping, definition)
            controls.set("midi.usb.rx", 1)
            controls.set("midi.usb.rx.groups", midi_group_mask(definition["midi_groups"]))
            _stage_channels(controls)
            for case in KEY_EDIT_CASES:
                timbre = 1 if case == "edit-burst-b" else 0
                take = dict(base_take, clock=INTERNAL_CLOCK, tempo_bpm=KEY_EDIT_TEMPO_BPM,
                            patch=key_edit_initial_shape(case))
                row = {"case": case, "seconds": seconds, "timbre": "ab"[timbre], "passed": False}
                report["cases"].append(row)
                row["staging"] = stage_semantic_take(controls, editor, outgoing, take)
                if timbre:
                    _write_pitch_shape(editor, IDENTITY_PITCH_SHAPE, timbre)
                schedule = key_edit_schedule(case, seconds)
                traffic = KeyEditTraffic(outgoing, routes, schedule, timbre)
                label = "key-edits-" + case
                before_sequence = live_timbres(client)[0]
                before_edits = capture.read(protocol.MIDI_EDIT_STATUS)
                before_health = _health_snapshots(capture)
                reaper.record(label)
                time.sleep(CAPTURE_PREROLL_SECONDS)
                controls.command("transport.command", "start")
                try:
                    timing = capture_window(capture, expected, label, seconds, groups, {}, traffic)
                finally:
                    controls.command("transport.command", "stop")
                time.sleep(CAPTURE_TAIL_SECONDS)
                recorded = reaper.stop()
                after_sequence = live_timbres(client)[0]
                after_edits = capture.read(protocol.MIDI_EDIT_STATUS)
                health, health_passed, usb_passed = _health_report(before_health, _health_snapshots(capture))
                completed = (after_edits["midi_performance_edit_usb_completed"] -
                             before_edits["midi_performance_edit_usb_completed"])
                rejected = (after_edits["midi_performance_edit_overflow"] -
                            before_edits["midi_performance_edit_overflow"])
                consumed = counter_delta(after_sequence["consumed_events"], before_sequence["consumed_events"])
                audio = score_audio(recorded["path"], seconds)
                bar_shapes = key_edit_bars(case, seconds)
                bars = None if bar_shapes is None else score_key_bars(recorded["path"], bar_shapes)
                foreground = next(scope["maximum_cycles"] for scope in timing["scopes"]
                                  if scope["name"] == "foreground")
                ceiling = diagnostic_snapshot.service_cycle_ceiling(timing["audio"]["core_clock_hz"])
                producer = timing["producer"]
                qualification_margin = producer["reference_ceilings"]["full_instrument"]["observed_margin_cycles"]
                sent = len(traffic.sent_seconds)
                row.update(
                    summary=dict(producer_average_cycles=producer["average_cycles"],
                                 producer_maximum_cycles=producer["maximum_cycles"],
                                 deadline_headroom_cycles=producer["observed_margin_cycles"],
                                 qualification_margin_cycles=qualification_margin,
                                 foreground_maximum_cycles=foreground, foreground_ceiling_cycles=ceiling),
                    edits=dict(scheduled=len(schedule), sent=sent, completed=completed, rejected=rejected,
                               sent_seconds=traffic.sent_seconds),
                    consumed_events=consumed, health=health, audio=audio, key_bars=bars, timing=timing)
                row["passed"] = bool(
                    timing["check"]["passed"] and not timing["conversion_fault"] and
                    producer["observed_margin_cycles"] >= 0 and qualification_margin >= 0 and
                    foreground <= ceiling and health_passed and usb_passed and
                    sent == len(schedule) and completed == len(schedule) and rejected == 0 and
                    consumed > 0 and audio["passed"] and (bars is None or bars["passed"]))
                print(f"{case}: foreground {foreground}/{ceiling} cycles, producer average "
                      f"{producer['average_cycles']:.0f}, deadline headroom {producer['observed_margin_cycles']}, "
                      f"edits {sent}/{len(schedule)}, passed {row['passed']}", flush=True)
                write_json(output, report)
            _write_pitch_shape(editor, IDENTITY_PITCH_SHAPE)
        report["passed"] = (len(report["cases"]) == len(KEY_EDIT_CASES) and
                            all(row["passed"] for row in report["cases"]))
    except Exception as error:
        report["error"] = error_text(error)
    finally:
        if reaper is not None:
            reaper.close()
        write_json(output, report)
    return 0 if report["passed"] else 1


LAUNCH_MODES = ("now", "next_wrap", "next_bar")
LAUNCH_DEFAULT = "next_wrap"
LAUNCH_REPORT = "launch-timing-reaper.json"
LAUNCH_TEMPO_BPM = 120
LAUNCH_WINDOW_SECONDS = 8.0
LAUNCH_COMMAND_SECONDS = 2.3
LAUNCH_STEP_SECONDS = SECONDS_PER_MINUTE / LAUNCH_TEMPO_BPM / 4
LAUNCH_WRAP_STEPS = len(PHRASES["notes_rests_ties"])
LAUNCH_WRAP_SECONDS = LAUNCH_WRAP_STEPS * LAUNCH_STEP_SECONDS
LAUNCH_BAR_SECONDS = 4 * SECONDS_PER_MINUTE / LAUNCH_TEMPO_BPM
LAUNCH_TOLERANCE_SECONDS = 0.08
LAUNCH_BOUNDARY_MARGIN_SECONDS = 0.15
LAUNCH_OCTAVE_KEYS = 12
LAUNCH_OLD_KEYS = tuple(sorted({step.pitch for step in PHRASES["notes_rests_ties"] if step.pitch is not None}))
LAUNCH_NEW_KEYS = tuple(key + LAUNCH_OCTAVE_KEYS for key in LAUNCH_OLD_KEYS)
LAUNCH_PORTABLE_HEADER_BYTES = 12
LAUNCH_PORTABLE_CRC_BYTES = 4
LAUNCH_PITCH_POSITIONS = 64
LAUNCH_OCTAVE_SHIFT = 4
LAUNCH_OCTAVE_MASK = 3
PARSED_COUNT_FAILURE = "usb parsed message count differs from submitted count"
LAUNCH_CLOCKS = ("internal", "usb")
LAUNCH_SONG_POSITION = 0xF2
LAUNCH_SONG_POSITION_SIXTEENTHS = 16
LAUNCH_CLOCK_JITTER_SECONDS = 0.0015
LAUNCH_CLOCK_JITTER_SEED = 303


def octave_up_record(exported):
    """Return the portable ACID record with every pitch one octave higher and a recomputed CRC."""
    prefix = exported[:LAUNCH_PORTABLE_HEADER_BYTES]
    body = LAUNCH_PORTABLE_HEADER_BYTES + LAUNCH_PORTABLE_CRC_BYTES
    payload = bytearray(exported[body:])
    if (exported[:4] != b"SLPO" or struct.unpack("<I", prefix[8:12])[0] != len(payload) or
            zlib.crc32(prefix + payload) != struct.unpack("<I", exported[12:body])[0]):
        raise ValueError("working ACID export is not a consistent portable record")
    for position in range(LAUNCH_PITCH_POSITIONS):
        if payload[position] >> LAUNCH_OCTAVE_SHIFT & LAUNCH_OCTAVE_MASK < LAUNCH_OCTAVE_MASK:
            payload[position] += 1 << LAUNCH_OCTAVE_SHIFT
    return prefix + struct.pack("<I", zlib.crc32(prefix + payload)) + bytes(payload)


def launch_expectation(mode, commit_seconds):
    """Return the accepted (earliest, latest) offset between the first old and first new note onset."""
    if mode == "now":
        return commit_seconds - LAUNCH_TOLERANCE_SECONDS, commit_seconds + LAUNCH_STEP_SECONDS + LAUNCH_TOLERANCE_SECONDS
    period = LAUNCH_WRAP_SECONDS if mode == "next_wrap" else LAUNCH_BAR_SECONDS
    boundary = math.ceil(commit_seconds / period) * period
    return boundary - LAUNCH_TOLERANCE_SECONDS, boundary + LAUNCH_TOLERANCE_SECONDS


def score_launch(path, mode, commit_seconds, seconds=LAUNCH_WINDOW_SECONDS):
    """Place the first old and first new note onsets and require the launch boundary of the mode."""
    start = CAPTURE_PREROLL_SECONDS
    old = first_held_key_time(path, LAUNCH_OLD_KEYS, start - 0.5, start + 1.5)
    new = None if old is None else first_held_key_time(
        path, LAUNCH_NEW_KEYS, start + commit_seconds - 0.2, start + seconds)
    tail = held_keys(path, start + seconds - 1.5, start + seconds - 0.5)
    earliest, latest = launch_expectation(mode, commit_seconds)
    period = {"now": LAUNCH_STEP_SECONDS, "next_wrap": LAUNCH_WRAP_SECONDS, "next_bar": LAUNCH_BAR_SECONDS}[mode]
    phase = commit_seconds % period
    conclusive = mode == "now" or LAUNCH_BOUNDARY_MARGIN_SECONDS <= phase <= period - LAUNCH_BOUNDARY_MARGIN_SECONDS
    delta = None if new is None else new - old
    return dict(mode=mode, commit_seconds=commit_seconds, old_onset_seconds=old, new_onset_seconds=new,
                onset_offset_seconds=delta, expected_offset_seconds=[earliest, latest],
                tail_keys=tail["dominant_keys"], conclusive=conclusive,
                passed=bool(old is not None and delta is not None and earliest <= delta <= latest and
                            conclusive and tail["dominant_keys"] and
                            set(tail["dominant_keys"]) <= set(LAUNCH_NEW_KEYS)))


class LaunchTraffic:
    """Commit one staged Pattern import at a fixed delay after the transport START."""

    def __init__(self, client, transaction, sequence, delay_seconds):
        self.client, self.transaction, self.sequence, self.delay = client, transaction, sequence, delay_seconds
        self.started = None
        self.commit_seconds = None
        self.status = None

    def __call__(self, _elapsed):
        if self.commit_seconds is None and time.perf_counter() - self.started >= self.delay:
            self.status, _ = self.client.request("import_commit", "pattern", self.transaction, self.sequence,
                                                 body=self.client.session_body())
            self.commit_seconds = time.perf_counter() - self.started
        return dict(usb=0, din=0)


class ExternalClockTraffic(LaunchTraffic):
    """Run the transport from a jittered USB clock: START, SPP one bar in (the pattern cursor is not reset), then F8."""

    def __init__(self, outgoing, *arguments):
        super().__init__(*arguments)
        self.outgoing = outgoing
        self.random = random.Random(LAUNCH_CLOCK_JITTER_SEED)
        self.pulse = 0
        self.next_due = 0.0

    def __call__(self, elapsed):
        if self.started is None:
            self.started = time.perf_counter()
            self.outgoing.short(START)
            self.outgoing.short(LAUNCH_SONG_POSITION, LAUNCH_SONG_POSITION_SIXTEENTHS, 0)
        interval = SECONDS_PER_MINUTE / (LAUNCH_TEMPO_BPM * MIDI_CLOCKS_PER_QUARTER)
        now = time.perf_counter() - self.started
        while self.next_due <= now:
            self.outgoing.short(MIDI_CLOCK_STATUS)
            self.pulse += 1
            self.next_due = self.pulse * interval + self.random.uniform(0, LAUNCH_CLOCK_JITTER_SECONDS)
        return super().__call__(elapsed)


def run_launch_timing(arguments):
    """Record a running ACID Pattern replaced under each Launch mode and place its first new note on the grid."""
    from slate_tools.device import profile_snapshot

    seconds = LAUNCH_WINDOW_SECONDS
    external = arguments.launch_clock == "usb"
    modes = ("next_bar",) if external else LAUNCH_MODES
    planned = len(modes) * (seconds + CAPTURE_PREROLL_SECONDS + CAPTURE_TAIL_SECONDS +
                                   LIVE_CASE_OVERHEAD_SECONDS)
    if planned > LIVE_RUN_LIMIT_SECONDS:
        raise SystemExit(f"{len(modes)} windows plan {planned:.0f} s, above the "
                         f"{LIVE_RUN_LIMIT_SECONDS} s live-run limit")
    arguments.output.mkdir(parents=True)
    report = {"mode": "launch-timing", "clock": arguments.launch_clock, "passed": False, "window_seconds": seconds,
              "live_limit_seconds": LIVE_RUN_LIMIT_SECONDS, "runner_sha256": sha256_file(Path(__file__)),
              "cases": []}
    output = arguments.output / LAUNCH_REPORT
    reaper = None
    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        image = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if image["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        report["image"] = image
        report["dfu_exit"] = str(exit_session)
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        mapping = read_json(MIDI_MAP)
        base_take = next(take for take in semantic_take_plan("notes_rests_ties")
                         if take["engine"] == "acid" and take["mode"] == "native")
        groups = (profile_snapshot.PROFILE["groups"]["foreground"]
                  | profile_snapshot.PROFILE["groups"]["runtime_detail"])
        with MidiPort(arguments.usb_port, incoming=True) as incoming, MidiPort(arguments.usb_port) as outgoing:
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            controls = PerformanceControls(capture)
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(client, mapping, definition)
            controls.set("midi.usb.rx", 1)
            controls.set("midi.usb.rx.groups", midi_group_mask(definition["midi_groups"]))
            _stage_channels(controls)
            try:
                for launch in modes:
                    take = dict(base_take, clock="usb" if external else INTERNAL_CLOCK, tempo_bpm=LAUNCH_TEMPO_BPM)
                    row = {"launch": launch, "seconds": seconds, "passed": False}
                    report["cases"].append(row)
                    row["staging"] = stage_semantic_take(controls, editor, outgoing, take)
                    controls.set("transport.launch", launch)
                    controls.expect("transport.launch", launch)
                    status = client.pattern_status(public_sysex.ACID_PATTERN, 0)
                    slot = status["editor"]["slot"]
                    identity = status["working"][slot]
                    exported = client.export_pattern(public_sysex.ACID_PATTERN, 0, slot,
                                                     identity["incarnation"], identity["revision"])
                    transaction, sequence = client.upload(
                        "pattern", octave_up_record(exported),
                        identity=client._pattern_identity(public_sysex.ACID_PATTERN, 0, slot,
                                                          identity["incarnation"], identity["revision"]))
                    traffic_arguments = (client, transaction, sequence, LAUNCH_COMMAND_SECONDS)
                    traffic = (ExternalClockTraffic(outgoing, *traffic_arguments) if external
                               else LaunchTraffic(*traffic_arguments))
                    label = "launch-" + launch
                    before_health = _health_snapshots(capture)
                    reaper.record(label)
                    time.sleep(CAPTURE_PREROLL_SECONDS)
                    if not external:
                        traffic.started = time.perf_counter()
                        controls.command("transport.command", "start")
                    try:
                        timing = capture_window(capture, expected, label, seconds, groups, {}, traffic,
                                                clock_paced=external)
                    finally:
                        if external:
                            outgoing.short(STOP)
                        else:
                            controls.command("transport.command", "stop")
                    time.sleep(CAPTURE_TAIL_SECONDS)
                    recorded = reaper.stop()
                    health, health_passed, usb_passed = _health_report(before_health, _health_snapshots(capture))
                    audio = score_audio(recorded["path"], seconds)
                    placement = score_launch(recorded["path"], launch, traffic.commit_seconds or 0.0)
                    foreground = next(scope["maximum_cycles"] for scope in timing["scopes"]
                                      if scope["name"] == "foreground")
                    ceiling = diagnostic_snapshot.service_cycle_ceiling(timing["audio"]["core_clock_hz"])
                    producer = timing["producer"]
                    qualification_margin = producer["reference_ceilings"]["full_instrument"]["observed_margin_cycles"]
                    check_failures = [failure for failure in timing["check"]["failures"]
                                      if failure != PARSED_COUNT_FAILURE]
                    row.update(
                        summary=dict(producer_average_cycles=producer["average_cycles"],
                                     producer_maximum_cycles=producer["maximum_cycles"],
                                     deadline_headroom_cycles=producer["observed_margin_cycles"],
                                     qualification_margin_cycles=qualification_margin,
                                     foreground_maximum_cycles=foreground, foreground_ceiling_cycles=ceiling),
                        import_status=traffic.status, health=health, audio=audio, placement=placement,
                        check_failures=check_failures, timing=timing)
                    row["passed"] = bool(
                        not check_failures and not timing["conversion_fault"] and
                        producer["observed_margin_cycles"] >= 0 and qualification_margin >= 0 and
                        foreground <= ceiling and health_passed and usb_passed and
                        traffic.status in ("ok", "staged") and audio["passed"] and placement["passed"])
                    print(f"{launch}: onset offset {placement['onset_offset_seconds']} s, expected "
                          f"{placement['expected_offset_seconds']}, foreground {foreground}/{ceiling}, producer "
                          f"maximum {producer['maximum_cycles']}, passed {row['passed']}", flush=True)
                    write_json(output, report)
            finally:
                controls.set("transport.launch", LAUNCH_DEFAULT)
        report["passed"] = (len(report["cases"]) == len(modes) and
                            all(row["passed"] for row in report["cases"]))
    except Exception as error:
        report["error"] = error_text(error)
    finally:
        if reaper is not None:
            reaper.close()
        write_json(output, report)
    return 0 if report["passed"] else 1


PHASE_LOCK_REPORT = "phase-lock-reaper.json"
PHASE_LOCK_PREROLL_SECONDS = 1.0
PHASE_LOCK_ACID_ROOT = 48
PHASE_LOCK_PANEL_LEN = 2
PHASE_LOCK_SPLIT = "split"
PHASE_LOCK_ENGINES = ("kick", "kick")


class PhaseLockTraffic:
    """Send scheduled Euclid NRPN edits on the USB MIDI port from the transport start."""

    def __init__(self, outgoing, routes, schedule):
        self.outgoing, self.routes, self.schedule = outgoing, routes, schedule
        self.cursor, self.sent_seconds = 0, []

    def __call__(self, elapsed):
        while self.cursor < len(self.schedule) and self.schedule[self.cursor][0] <= elapsed:
            _, parameter, value, timbre = self.schedule[self.cursor]
            route = self.routes[parameter]
            for message in nrpn_messages(route, timbre, nrpn_wire_value(route, value)):
                self.outgoing.short(*message)
            self.sent_seconds.append(elapsed)
            self.cursor += 1


def _stage_phase_lock_lane(controls, editor, outgoing, lane, timbre):
    mode, trigger, condition = phase_lock.LANES[lane]
    rows = []

    def stage(name, value, index=None):
        rows.append(_set_readback(editor, name, value, timbre) if index is None else
                    _set_indexed(editor, name, value, timbre, index))

    if mode == "linear":
        controls.record(outgoing, timbre, (LINEAR_ROOT,) * phase_lock.STEPS_PER_BAR, root=LINEAR_ROOT)
        stage("linear.gate_percent", LINEAR_GATE_PERCENT)
    elif mode == "acid":
        stage("linear.mode", "acid")
        stage("acid.root", PHASE_LOCK_ACID_ROOT)
        stage("acid.length", phase_lock.STEPS_PER_BAR)
        stage("acid.meter", "four_four")
        stage("acid.grid", "straight")
        for position in range(phase_lock.STEPS_PER_BAR):
            stage("acid.time_kind", "note", position)
            stage("acid.pitch_note", 0, position)
            stage("acid.pitch_octave", "base", position)
    else:
        stage("linear.mode", mode)
        stage("linear.latch", 1)
    stage("linear.division", phase_lock.SOURCE_DIVISION)
    if phase_lock.is_euclid(lane):
        for name, value in (("euclidean.steps", phase_lock.EUCLID_STEPS), ("euclidean.pulses", phase_lock.EUCLID_PULSES),
                            ("euclidean.rotation", phase_lock.EUCLID_ROTATION), ("euclidean.density_lock", 0),
                            ("euclidean.mute", 0), ("euclidean.source_division", phase_lock.SOURCE_DIVISION)):
            stage(name, value)
    for position in range(phase_lock.STEPS_PER_BAR):
        stage(condition, phase_lock.position_condition(position), position)
    stage("sequencer.trigger", trigger)
    if mode == "acid":
        status = editor.client.pattern_status(public_sysex.ACID_PATTERN, timbre)
        slot = status["editor"]["slot"]
        _pattern_action(editor.client, "queue", timbre, {"slot": slot, **status["working"][slot]})
    elif lane == "euclid_direct":
        outgoing.short(NOTE_ON | timbre, LINEAR_ROOT, NOTE_VELOCITY)
        outgoing.short(NOTE_OFF | timbre, LINEAR_ROOT, 0)
    return rows


def _set_indexed(editor, name, value, timbre, index):
    editor.set(name, value, timbre, index=index)
    observed = editor.read(name, timbre, index=index)
    if observed != value:
        raise RuntimeError(f"{name}[{index}] readback differs on timbre {timbre}: {observed!r}")
    return {"timbre": "ab"[timbre], "parameter": name, "index": index, "value": observed}


def stage_phase_lock(capture, controls, editor, outgoing, lanes):
    controls.command("transport.command", "stop")
    for timbre in range(2):
        outgoing.short(CONTROL_CHANGE | timbre, ALL_NOTES_OFF, 0)
        _set_readback(editor, "linear.mode", "off", timbre)
    selected = _select_public_mix(controls, editor, PHASE_LOCK_ENGINES)
    fixtures = configure_sound(capture, controls, selected)
    controls.set("transport.clock_source", "internal_master")
    controls.expect("transport.clock_source", "internal_master")
    controls.set(OUTPUT_MODE, PHASE_LOCK_SPLIT)
    for timbre in range(2):
        _set_readback(editor, TIMBRE_MUTE, 0, timbre)
    for name, value in (("transport.internal_tempo", phase_lock.TEMPO_BPM), ("transport.loop_bars", 1),
                        ("transport.start_loop", 1)):
        _set_readback(editor, name, value, 0)
    for timbre in range(2):
        for _, _, condition in phase_lock.LANES.values():
            for position in range(phase_lock.STEPS_PER_BAR):
                try:
                    current = editor.read(condition, timbre, index=position)
                except RuntimeError as error:
                    if "unsupported" in str(error):
                        break
                    raise
                if current != phase_lock.ALWAYS:
                    _set_indexed(editor, condition, phase_lock.ALWAYS, timbre, position)
    staged = [row for timbre, lane in enumerate(lanes)
              for row in _stage_phase_lock_lane(controls, editor, outgoing, lane, timbre)]
    return {"fixtures": fixtures, "readback": staged}


def check_loop_panel(panel, editor, report):
    """Step TOOLS LOOP and the COND and E-STEP pages and confirm each edit reaches the public readback."""
    panel.open(TOOL_LOOP)
    panel.wait(0, "TOOLS LOOP")
    report.append({"page": "TOOLS LOOP", "rows": panel.rows()})
    before_len = editor.read("transport.loop_bars", 0)
    delta_len = PHASE_LOCK_PANEL_LEN - before_len
    panel.turn(1, delta_len)
    if editor.read("transport.loop_bars", 0) != PHASE_LOCK_PANEL_LEN:
        raise RuntimeError("panel LOOP LEN did not reach the public readback")
    panel.turn(1, -delta_len)
    if editor.read("transport.loop_bars", 0) != before_len:
        raise RuntimeError("panel LOOP LEN did not restore the public readback")
    panel.press("sound")
    report.append({"page": panel.select_page("seq", "SEQ COND"), "rows": panel.rows()})
    before = editor.read("linear.step_condition", 0, index=0)
    panel.turn(2, 1)
    panel.press("push")
    after = editor.read("linear.step_condition", 0, index=0)
    if after == before:
        raise RuntimeError("panel LINEAR COND did not change step 1")
    report.append({"cond": [before, after]})
    editor.set("linear.step_condition", before, 0, index=0)
    panel.press("timbre")
    report.append({"page": panel.select_page("seq", "SEQ E-STEP"), "rows": panel.rows()})
    before = editor.read("euclidean.step_condition", 1, index=0)
    panel.turn(2, 1)
    after = editor.read("euclidean.step_condition", 1, index=0)
    if after == before:
        raise RuntimeError("panel E-STEP did not change step 1")
    report.append({"e_cond": [before, after]})
    editor.set("euclidean.step_condition", before, 1, index=0)
    before = editor.read("euclidean.step_velocity", 1, index=0)
    panel.turn(3, 1)
    after = editor.read("euclidean.step_velocity", 1, index=0)
    if after == before:
        raise RuntimeError("panel E-STEP velocity did not change step 1")
    report.append({"e_velocity": [before, after]})
    editor.set("euclidean.step_velocity", before, 1, index=0)
    before = editor.read("euclidean.velocity_random", 1)
    panel.turn(4, 1)
    after = editor.read("euclidean.velocity_random", 1)
    if after == before:
        raise RuntimeError("panel E-STEP random did not change")
    report.append({"e_random": [before, after]})
    editor.set("euclidean.velocity_random", before, 1)
    panel.press("timbre")


def run_phase_lock(arguments):
    """Record Euclid and sequencer lane pairs over USB while Euclid parameters are edited and restored."""
    pairs = [pair for pair in phase_lock.PAIRS if not arguments.only or pair[0] in arguments.only]
    planned = len(pairs) * (phase_lock.WINDOW_SECONDS + PHASE_LOCK_PREROLL_SECONDS +
                                       CAPTURE_TAIL_SECONDS + LIVE_CASE_OVERHEAD_SECONDS)
    if planned > LIVE_RUN_LIMIT_SECONDS:
        raise SystemExit(f"{len(pairs)} windows plan {planned:.0f} s, above the "
                         f"{LIVE_RUN_LIMIT_SECONDS} s live-run limit")
    arguments.output.mkdir(parents=True)
    report = {"mode": "phase-lock", "passed": False, "window_seconds": phase_lock.WINDOW_SECONDS,
              "runner_sha256": sha256_file(Path(__file__)), "panel": [], "cases": []}
    output = arguments.output / PHASE_LOCK_REPORT
    reaper = None
    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        image = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if image["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        report["image"], report["dfu_exit"] = image, str(exit_session)
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        mapping = read_json(MIDI_MAP)
        routes = {row["parameter"]: row for row in mapping["nrpn"]}
        with MidiPort(arguments.usb_port, incoming=True) as incoming, MidiPort(arguments.usb_port) as outgoing:
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            controls = PerformanceControls(capture)
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(client, mapping, definition)
            controls.set("midi.usb.rx", 1)
            controls.set("midi.usb.rx.groups", midi_group_mask(definition["midi_groups"]))
            _stage_channels(controls)
            for name, lanes in pairs:
                row = {"pair": name, "lanes": list(lanes), "passed": False}
                report["cases"].append(row)
                row["staging"] = stage_phase_lock(capture, controls, editor, outgoing, lanes)
                if lanes == phase_lock.PANEL_LANES:
                    check_loop_panel(Panel(client, report["panel"]), editor, report["panel"])
                euclid = tuple(timbre for timbre, lane in enumerate(lanes) if phase_lock.is_euclid(lane))
                traffic = PhaseLockTraffic(outgoing, routes, phase_lock.edit_schedule(euclid))
                before_health = _health_snapshots(capture)
                reaper.record("phase-lock-" + name)
                time.sleep(PHASE_LOCK_PREROLL_SECONDS)
                origin = time.perf_counter()
                controls.command("transport.command", "start")
                try:
                    while (elapsed := time.perf_counter() - origin) < phase_lock.WINDOW_SECONDS:
                        traffic(elapsed)
                        time.sleep(MIDI_CLOCK_PACING_RECOVERY_SECONDS)
                finally:
                    controls.command("transport.command", "stop")
                time.sleep(CAPTURE_TAIL_SECONDS)
                recorded = reaper.stop()
                health, health_passed, usb_passed = _health_report(before_health, _health_snapshots(capture))
                samples, scale, _, _, channels = stereo_pcm(recorded["path"])
                found = [phase_lock.onsets(samples, channel, channels, scale) for channel in range(2)]
                row.update(scores=phase_lock.score(found, lanes), health=health, edits_sent=len(traffic.sent_seconds),
                           edits_scheduled=len(traffic.schedule), audio=dict(path=str(recorded["path"])))
                row["passed"] = (row["scores"]["passed"] and health_passed and usb_passed and
                                 len(traffic.sent_seconds) == len(traffic.schedule))
                print(f"{name}: onsets {[len(lane) for lane in found]}, passed {row['passed']}", flush=True)
                write_json(output, report)
        report["passed"] = len(report["cases"]) == len(pairs) and all(row["passed"] for row in report["cases"])
    except Exception as error:
        report["error"] = error_text(error)
    finally:
        if reaper is not None:
            reaper.close()
        write_json(output, report)
    return 0 if report["passed"] else 1


def run_integration(arguments):
    arguments.output.mkdir(parents=True)
    report = {
        "passed": False,
        "runner_sha256": sha256_file(Path(__file__)),
        "project_sha256": sha256_file(arguments.project),
        "script_sha256": sha256_file(REAPER_SCRIPT),
        "cases": [],
        "panel": [],
    }
    output = arguments.output / "sequencer-reaper.json"
    reaper = None

    def save():
        write_json(output, report)

    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        image = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if image["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        report["image"] = image
        report["dfu_exit"] = str(exit_session)
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        with ExitStack() as stack:
            incoming = stack.enter_context(MidiPort(arguments.usb_port, incoming=True))
            outgoing = stack.enter_context(MidiPort(arguments.usb_port))
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(client, read_json(MIDI_MAP),
                                           definition)
            controls = PerformanceControls(capture)
            groups = midi_group_mask(definition["midi_groups"])
            controls.set("midi.usb.rx", 1)
            controls.set("midi.usb.rx.groups", groups)
            _stage_channels(controls)
            stage_mixed_output(controls, editor)
            for mix in ENGINE_MIXES:
                engines = tuple(mix.split("-"))
                selected = _select_public_mix(controls, editor, engines)
                fixtures = configure_sound(capture, controls, selected)
                for scenario in AUDIO_SCENARIOS:
                    row = {"engine_mix": mix, "scenario": scenario, "passed": False}
                    report["cases"].append(row)
                    try:
                        settings = scenario_settings(scenario)
                        row["staged"] = stage_scenario(editor, scenario)
                        recorded, phrase, velocities = _record_fixture(
                            controls, {"usb": outgoing}, settings)
                        row["linear"] = _linear_readbacks(editor, recorded, phrase, velocities)
                        for timbre, item in enumerate(settings):
                            if item["linear.mode"] == "linear":
                                editor.set("linear.division", "fraction_1_16", timbre)
                            if item["linear.mode"] in ("euclidean_direct", "acid") or \
                                    item["sequencer.trigger"] == "euclidean":
                                editor.set("euclidean.source_division", "fraction_1_16", timbre)
                        controls.set("transport.clock_source", "usb")
                        controls.expect("transport.clock_source", "usb")
                        editor.set("transport.internal_tempo", USB_CLOCK_BPM)
                        before_status = live_timbres(client)
                        before_health = capture.read()
                        before_phase = capture.read(protocol.PHASE_SNAPSHOT)
                        before_usb = capture.read(protocol.USB_TIMING)
                        label = f"{mix}-{scenario}"
                        reaper.record(label)
                        time.sleep(CAPTURE_PREROLL_SECONDS)
                        row["midi"] = timed_playback(outgoing, scenario)
                        time.sleep(CAPTURE_TAIL_SECONDS)
                        recorded_audio = reaper.stop()
                        after_status = live_timbres(client)
                        after_usb = capture.read(protocol.USB_TIMING)
                        after_phase = capture.read(protocol.PHASE_SNAPSHOT)
                        after_health = capture.read()
                        row["audio"] = score_audio(recorded_audio["path"])
                        row["live_status"] = {
                            "before": before_status,
                            "after": after_status,
                            "source_step_delta": [counter_delta(after_status[index]["source_steps"],
                                                                  before_status[index]["source_steps"])
                                                  for index in range(2)],
                            "consumed_event_delta": [counter_delta(after_status[index]["consumed_events"],
                                                                     before_status[index]["consumed_events"])
                                                     for index in range(2)],
                        }
                        active = [index for index, item in enumerate(settings)
                                  if item["linear.mode"] != "off"]
                        state_passed = all(row["live_status"]["source_step_delta"][index] > 0
                                           for index in active)
                        health_delta = {
                            name: counter_delta(after_health[name], before_health[name])
                            for name in HEALTH_FAULTS
                        }
                        phase_delta = {
                            name: counter_delta(after_phase[name], before_phase[name])
                            for name in PHASE_FAULTS
                        }
                        row["health"] = {"fault_delta": health_delta, "output_delta": phase_delta}
                        health_passed = not any((*health_delta.values(), *phase_delta.values()))
                        usb_passed = (before_usb["usb_audio_active"] and after_usb["usb_audio_active"] and
                                      after_usb["usb_audio_packets"] > before_usb["usb_audio_packets"] and
                                      all(after_usb[name] == before_usb[name] for name in USB_AUDIO_FAULTS))
                        row["checks"] = {
                            "state": state_passed,
                            "health": health_passed,
                            "usb_audio": usb_passed,
                            "audio": row["audio"]["passed"],
                        }
                        row["passed"] = all(row["checks"].values())
                    except Exception as error:
                        row["error"] = error_text(error)
                    finally:
                        try:
                            outgoing.short(STOP)
                            for channel in range(2):
                                outgoing.short(CONTROL_CHANGE | channel, ALL_NOTES_OFF, 0)
                            controls.command("transport.command", "stop")
                        except Exception as cleanup_error:
                            row["cleanup_error"] = str(cleanup_error)
                            row["passed"] = False
                        save()
                report.setdefault("fixtures", {})[mix] = fixtures
        report["passed"] = bool(report["cases"]) and all(row["passed"] for row in report["cases"])
        save()
        return 0 if report["passed"] else 1
    except Exception as error:
        report["error"] = error_text(error)
        save()
        raise
    finally:
        if reaper is not None:
            reaper.close()


def _counter_deltas(before, after, names):
    if "unavailable" in before or "unavailable" in after:
        return {"available": False, "reason": before.get("unavailable") or after.get("unavailable")}
    return {"available": True,
            "delta": {name: counter_delta(after[name], before[name]) for name in names}}


def _health_snapshots(capture):
    return (_optional_snapshot(capture), _optional_snapshot(capture, protocol.PHASE_SNAPSHOT),
            _optional_snapshot(capture, protocol.USB_TIMING))


def _health_report(before, after, *, overload=False):
    """Return the fault deltas for one take and whether health and USB Audio progress passed.

    With `overload` the take drives the output clamp on purpose: clipped samples are reported, not failed;
    the capture scorer checks that only its overload cells clip."""
    health = _counter_deltas(before[0], after[0], HEALTH_FAULTS)
    phase = _counter_deltas(before[1], after[1], PHASE_FAULTS)
    if overload and phase["available"]:
        phase["delta"] = {key: value for key, value in phase["delta"].items() if key != "clipped_samples"}
    usb = _counter_deltas(before[2], after[2], USB_AUDIO_FAULTS)
    if usb["available"]:
        usb["active"] = before[2]["usb_audio_active"] and after[2]["usb_audio_active"]
        usb["packet_progress"] = after[2]["usb_audio_packets"] > before[2]["usb_audio_packets"]
    health_passed = all(not item["available"] or not any(item["delta"].values())
                        for item in (health, phase, usb))
    usb_passed = not usb["available"] or (usb["active"] and usb["packet_progress"])
    return {"diagnostic": health, "output": phase, "usb_audio": usb}, health_passed, usb_passed


def _output_capture_score(recorded, windows):
    path = recorded["path"]
    samples, scale, rate, frames, channels = stereo_pcm(path)
    if tuple((window["mode"], tuple(window["muted"])) for window in windows) != OUTPUT_CONTROL_WINDOWS:
        raise ValueError("output-control capture does not cover the required windows")
    results = []
    for window in windows:
        first = round(window["first_seconds"] * rate)
        last = first + round(OUTPUT_CAPTURE_WINDOW_SECONDS * rate)
        if not 0 <= first < last <= frames:
            raise ValueError("output-control score window is outside the capture")
        left = samples[first * channels:last * channels:channels]
        right = samples[first * channels + 1:last * channels:channels]
        levels = [rms_db(channel, scale) for channel in (left, right)]
        passed = all(
            level >= SCORE_LIMITS["minimum_held_dbfs"] if audible else not any(channel)
            for audible, level, channel in zip(window["audible"], levels, (left, right)))
        if all(window["audible"]):
            passed &= (left == right) == (window["mode"] == "mix")
        results.append(dict(window, dbfs=levels, passed=passed))
    return {"path": str(path), "sha256": sha256_file(path), "frames": frames,
            "windows": results, "passed": all(window["passed"] for window in results)}


def run_output_controls(arguments):
    arguments.output.mkdir(parents=True)
    path = arguments.output / "output-controls.json"
    report = {"passed": False, "mode": "output-controls", "cases": [], "panel": [],
              "runner_sha256": sha256_file(Path(__file__))}
    reaper = None
    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        report["dfu_exit"] = str(exit_session)
        report["image"] = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if report["image"]["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        with MidiPort(arguments.usb_port, incoming=True) as incoming, MidiPort(arguments.usb_port) as outgoing:
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(client, read_json(MIDI_MAP),
                                           definition)
            controls = PerformanceControls(capture)
            panel = Panel(client, report["panel"])
            controls.set("midi.usb.rx", 1)
            controls.set("midi.usb.rx.groups", midi_group_mask(definition["midi_groups"]))
            _stage_channels(controls)
            controls.set("transport.clock_source", "internal_master")
            stage_mixed_output(controls, editor)
            panel.select_page("perf", "PERF OUTPUT")
            panel.wait(0, f"PERF OUTPUT    A {page_position('perf', NAVIGATION_ENGINES['A'], 'perf.output')}")
            for detents, expected_mute in ((1, 1), (-1, 0)):
                panel.turn(2, detents)
                if editor.read(TIMBRE_MUTE, 0) != expected_mute or editor.read(TIMBRE_MUTE, 1) != 0:
                    raise RuntimeError("Panel Mute did not match the public readback")
            route = editor.routes[TIMBRE_MUTE]
            codes = {value["name"]: value["code"] for value in route["projection"]["values"]}
            fixtures = {(take["engine"], take["phrase"]): take for take in semantic_take_plan()}
            for engines in OUTPUT_CONTROL_MIXES:
                label = "-".join(engines)
                row = {"engine_mix": label, "windows": []}
                report["cases"].append(row)
                controls.command("transport.command", "stop")
                stage_mixed_output(controls, editor)
                _select_public_mix(controls, editor, engines)
                a = fixtures[engines[0], OUTPUT_CONTROL_PHRASES[0]]
                for timbre, (engine, phrase) in enumerate(zip(engines, OUTPUT_CONTROL_PHRASES)):
                    take = dict(fixtures[engine, phrase], tempo_bpm=a["tempo_bpm"], division=a["division"])
                    _semantic_patch(editor, take, timbre, level_db=SEMANTIC_OUTPUT_LEVEL_DB, output_controls=True)
                    _semantic_phrase(editor, controls, outgoing, take, timbre)
                    status = client.pattern_status(public_sysex.ACID_PATTERN, timbre)
                    slot = status["editor"]["slot"]
                    intended = {"slot": slot, **status["working"][slot]}
                    _pattern_action(client, "queue", timbre, intended)
                panel.open_setup(SETUP_GENERAL)
                panel.wait(0, *SETUP_GENERAL_HEADINGS)
                before_phase = capture.read(protocol.PHASE_SNAPSHOT)
                before_usb = capture.read(protocol.USB_TIMING)
                reaper.record(label)
                origin = time.perf_counter()
                muted = [False, False]
                mode = "mix"
                try:
                    controls.command("transport.command", "start")
                    time.sleep(OUTPUT_CAPTURE_PREROLL_SECONDS)
                    before = capture.read()
                    for target_mode, target_mutes in OUTPUT_CONTROL_WINDOWS:
                        if mode != target_mode:
                            panel.turn(4, 1 if target_mode == "split" else -1)
                            mode = target_mode
                            controls.expect(OUTPUT_MODE, mode)
                        for timbre, requested in enumerate(target_mutes):
                            if muted[timbre] != requested:
                                wire = codes["true" if requested else "false"]
                                for message in nrpn_messages(route, timbre, wire):
                                    outgoing.short(*message)
                                muted[timbre] = requested
                        time.sleep(OUTPUT_CAPTURE_SETTLE_SECONDS)
                        if tuple(editor.read(TIMBRE_MUTE, index) for index in range(2)) != target_mutes:
                            raise RuntimeError("Mute NRPN did not match the public readback")
                        start = live_timbres(client)
                        audible = (tuple(not value for value in target_mutes) if mode == "split" else
                                   (not all(target_mutes),) * 2)
                        row["windows"].append({"mode": mode, "muted": target_mutes, "audible": audible,
                                               "first_seconds": time.perf_counter() - origin})
                        time.sleep(OUTPUT_CAPTURE_WINDOW_SECONDS + OUTPUT_CAPTURE_SETTLE_SECONDS)
                        end = live_timbres(client)
                        consumed = [counter_delta(new["consumed_events"], old["consumed_events"])
                                    for old, new in zip(start, end)]
                        row["windows"][-1]["consumed_events"] = consumed
                        if not all(consumed):
                            raise RuntimeError("A running timbre stopped consuming Pattern events")
                finally:
                    controls.command("transport.command", "stop")
                after = capture.read()
                recorded = reaper.stop()
                row["audio"] = _output_capture_score(recorded, row["windows"])
                row["timing"] = diagnostic_snapshot.nominal_window(before, after)
                row["timing"]["producer_maximum_cycles_since_boot"] = after["producer_maximum_cycles"]
                after_usb = capture.read(protocol.USB_TIMING)
                health = (
                    _counter_deltas(before_phase, capture.read(protocol.PHASE_SNAPSHOT), PHASE_FAULTS),
                    _counter_deltas(before_usb, after_usb, USB_AUDIO_FAULTS),
                )
                row["health"] = health
                row["usb_audio_active"] = (before_usb["usb_audio_active"] and after_usb["usb_audio_active"] and
                                           after_usb["usb_audio_packets"] > before_usb["usb_audio_packets"])
                row["passed"] = (row["audio"]["passed"] and row["timing"]["passed"] and row["usb_audio_active"] and
                                 all(not any(item["delta"].values()) for item in health))
                print(label, row["passed"], row["timing"], flush=True)
                write_json(path, report)
        report["passed"] = all(row["passed"] for row in report["cases"])
    except Exception as error:
        report["error"] = error_text(error)
        print(report["error"], flush=True)
    finally:
        write_json(path, report)
        if reaper is not None:
            reaper.close()
    return 0 if report["passed"] else 1


def run_semantic(arguments):
    arguments.output.mkdir(parents=True)
    plan = semantic_take_plan(arguments.case)
    if arguments.take:
        plan = tuple(take for take in semantic_take_plan() if take["label"] == arguments.take)
        if not plan:
            raise SystemExit(f"unknown semantic take: {arguments.take}")
    report = {
        "passed": False,
        "mode": "semantic",
        "runner_sha256": sha256_file(Path(__file__)),
        "scorer_sha256": sha256_file(ROOT / "tools/slate_tools/device/sequencer_audio.py"),
        "project_sha256": sha256_file(arguments.project),
        "script_sha256": sha256_file(REAPER_SCRIPT),
        "planned_takes": len(plan),
        "default_take_count": EXPECTED_DEFAULT_TAKES,
        "campaign_limit_seconds": MAXIMUM_CAMPAIGN_SECONDS,
        "cases": [],
        "panel": [],
    }
    output = arguments.output / "sequencer-reaper.json"
    reaper = None
    campaign_started = time.monotonic()

    def save():
        report["elapsed_seconds"] = time.monotonic() - campaign_started
        write_json(output, report)

    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        if time.monotonic() - campaign_started > MAXIMUM_CAMPAIGN_SECONDS:
            raise TimeoutError("sequencer campaign exceeded its whole-run bound during lifecycle")
        image = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if image["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        report["image"] = image
        report["dfu_exit"] = str(exit_session)
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        with ExitStack() as stack:
            incoming = stack.enter_context(MidiPort(arguments.usb_port, incoming=True))
            outgoing = stack.enter_context(MidiPort(arguments.usb_port))
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(
                client, read_json(MIDI_MAP), definition)
            controls = PerformanceControls(capture)
            groups = midi_group_mask(definition["midi_groups"])
            controls.set("midi.usb.rx", 1)
            controls.set("midi.usb.rx.groups", groups)
            _stage_channels(controls)
            stage_mixed_output(controls, editor)
            for take in plan:
                if time.monotonic() - campaign_started > MAXIMUM_CAMPAIGN_SECONDS:
                    raise TimeoutError("sequencer campaign exceeded its whole-run bound")
                row = {"take": take, "timeline": expected_timeline(take),
                       "attempts": [], "passed": False}
                report["cases"].append(row)
                for attempt_index in range(MAXIMUM_INCONCLUSIVE_REPEATS + 1):
                    attempt = {"number": attempt_index + 1, "passed": False}
                    row["attempts"].append(attempt)
                    recording = False
                    try:
                        attempt["staging"] = stage_semantic_take(controls, editor, outgoing, take)
                        active = 0 if take["active_timbre"] == "a" else 1
                        before_sequence = live_timbres(client)[active]
                        before_health = _health_snapshots(capture)
                        label = take["label"] + f"_attempt_{attempt_index + 1}"
                        reaper.record(label)
                        recording = True
                        time.sleep(CAPTURE_PREROLL_SECONDS)
                        attempt["midi"] = timed_semantic_playback(outgoing, controls, take)
                        timeline = row["timeline"]
                        remaining_playback = (timeline["playback_seconds"] -
                                              attempt["midi"][-1]["due_seconds"])
                        time.sleep(remaining_playback + timeline["release_bound_seconds"] +
                                   CAPTURE_TAIL_SECONDS)
                        recorded = reaper.stop()
                        recording = False
                        after_health = _health_snapshots(capture)
                        after_sequence = live_timbres(client)[active]
                        attempt["sequencer"] = {
                            "expected_events": len(timeline["events"]),
                            "consumed_events": counter_delta(after_sequence["consumed_events"],
                                                            before_sequence["consumed_events"]),
                            "source_steps": counter_delta(after_sequence["source_steps"],
                                                          before_sequence["source_steps"]),
                        }
                        audio_identity = {"path": str(recorded["path"]),
                                          "origin_seconds": recorded["origin_seconds"]}
                        attempt["audio"] = audio_identity
                        attempt["score"] = score_take(
                            recorded["path"], take,
                            capture_origin_seconds=recorded["origin_seconds"],
                            midi=attempt["midi"])
                        attempt["health"], health_passed, usb_passed = _health_report(
                            before_health, after_health)
                        attempt["checks"] = {"score": attempt["score"]["passed"],
                                             "health": health_passed,
                                             "usb_audio": usb_passed,
                                             "event_count": (attempt["sequencer"]["consumed_events"] ==
                                                             attempt["sequencer"]["source_steps"] ==
                                                             len(timeline["events"]))}
                        attempt["passed"] = all(attempt["checks"].values())
                        if attempt["score"]["inconclusive"]:
                            attempt["inconclusive_reason"] = attempt["score"]["reason"]
                            if attempt_index < MAXIMUM_INCONCLUSIVE_REPEATS:
                                save()
                                continue
                        row["audio"] = audio_identity
                        row["score"] = {**attempt["score"], "checks": dict(attempt["score"]["checks"])}
                        row["health"] = attempt["health"]
                        row["passed"] = attempt["passed"]
                        break
                    except Exception as error:
                        attempt["error"] = error_text(error)
                        row["error"] = attempt["error"]
                        break
                    finally:
                        try:
                            outgoing.short(STOP)
                            for channel in range(2):
                                outgoing.short(CONTROL_CHANGE | channel, ALL_NOTES_OFF, 0)
                            controls.command("transport.command", "stop")
                            if recording:
                                recorded = reaper.stop()
                                attempt.setdefault("cleanup_audio", {
                                    "path": str(recorded["path"]),
                                    "origin_seconds": recorded["origin_seconds"],
                                })
                        except Exception as cleanup_error:
                            attempt["cleanup_error"] = error_text(cleanup_error)
                            row["passed"] = False
                        save()
        score_musical_controls(report["cases"])
        report["passed"] = bool(report["cases"]) and all(row["passed"] for row in report["cases"])
        save()
        return 0 if report["passed"] else 1
    except Exception as error:
        report["error"] = error_text(error)
        save()
        return 1
    finally:
        if reaper is not None:
            reaper.close()


MIDI_OUT_REPORT = "midi-out-reaper.json"
MIDI_OUT_TAKES = ("notes_rests_ties_sub_linear", "slide_acid", "combined_acid_300_straight")
MIDI_OUT_CLOCKS = (INTERNAL_CLOCK, "usb", "din")
MIDI_OUT_CHANNEL = 1
MIDI_OUT_RUN_LIMIT_SECONDS = 300
MIDI_OUT_CLOCK_TOLERANCE = 2
MIDI_OUT_STRESS_TAKE = "combined_acid_300_straight"
MIDI_OUT_FAULT_MS = 3.0
MIDI_OUT_GRID_TOLERANCE_MS = 2.0
MIDI_OUT_PATH_AGREEMENT_MS = 4.0
MIDI_OUT_STRESS_SECONDS = 10.0
MIDI_OUT_LOOPS = 8
NOTE_ON, NOTE_OFF, MIDI_START_BYTE, MIDI_CONTINUE_BYTE = 0x90, 0x80, 0xFA, 0xFB


def expected_midi_notes(timeline):
    keys, previous = [], None
    for event in timeline["events"]:
        if event["kind"] == "note":
            if not (event["slide"] and event["pitch"] == previous):
                keys.append((event["time_seconds"], event["pitch"]))
            previous = event["pitch"]
        elif event["kind"] == "rest":
            previous = None
    return keys


def score_midi_out(take, timeline, messages, port):
    channel = MIDI_OUT_CHANNEL - 1
    start = next((ns for _, ns, data in messages if data[0] == MIDI_START_BYTE), None)
    stop = next((ns for _, ns, data in messages if data[0] == STOP), None)
    held, ons, max_held, unmatched, opened, gates = set(), [], 0, 0, {}, []
    for _, ns, data in messages:
        if data[0] == NOTE_ON | channel and data[2]:
            held.add(data[1])
            ons.append((ns, data[1]))
            opened[data[1]] = (ns, len(held) == 1)
            max_held = max(max_held, len(held))
        elif data[0] in (NOTE_OFF | channel, NOTE_ON | channel):
            unmatched += data[1] not in held
            held.discard(data[1])
            start_ns, _ = opened.pop(data[1], (None, False))
            if start_ns is not None:
                gates.append((start_ns, data[1], (ns - start_ns) / 1e6))
    clocks = sum(1 for _, ns, data in messages
                 if data[0] == MIDI_CLOCK_STATUS and start is not None and stop is not None and start <= ns <= stop)
    pulses = [ns for _, ns, data in messages if data[0] == MIDI_CLOCK_STATUS]
    note_times = [ns for _, ns, data in messages if data[0] in (NOTE_ON | channel, NOTE_OFF | channel) and
                  start is not None and stop is not None and start <= ns <= stop]
    grid = [min(abs(ns - pulse) for pulse in pulses) / 1e6 for ns in note_times] if pulses else []
    expected = expected_midi_notes(timeline)
    expected_clocks = round(stop_time(take, timeline) * take["tempo_bpm"] / SECONDS_PER_MINUTE * MIDI_CLOCKS_PER_QUARTER)
    offsets = ([(ns - start) / 1e9 - due for (ns, _), (due, _) in zip(ons, expected)]
               if start is not None else [])
    spread = max(offsets) - min(offsets) if offsets else None
    checks = {
        "start_stop": start is not None and stop is not None and start < stop,
        "keys": [key for _, key in ons] == [key for _, key in expected],
        "released": not held and unmatched == 0 and max_held <= 2,
        "clock": abs(clocks - expected_clocks) <= MIDI_OUT_CLOCK_TOLERANCE,
        "no_continue": not any(data[0] == MIDI_CONTINUE_BYTE for _, _, data in messages),
        "on_grid": bool(grid) and max(grid) <= MIDI_OUT_GRID_TOLERANCE_MS,
    }
    return {"passed": all(checks.values()), "checks": checks, "note_ons": len(ons), "expected_note_ons": len(expected),
            "on_offsets_ms": [round(1e3 * offset, 3) for offset in offsets],
            "grid_deviation_ms": round(max(grid), 3) if grid else None,
            "gates": [{"on_ms": round((on - start) / 1e6, 1) if start is not None else None, "key": key,
                       "gate_ms": round(gate, 3)} for on, key, gate in sorted(gates)],
            "clocks": clocks, "expected_clocks": expected_clocks, "held_after_stop": sorted(held),
            "transport": [(round((ns - messages[0][1]) / 1e6, 1), hex(data[0])) for _, ns, data in messages
                          if data[0] in (MIDI_START_BYTE, MIDI_CONTINUE_BYTE, STOP)],
            "latency_mean_ms": round(1e3 * sum(offsets) / len(offsets), 3) if offsets else None,
            "spread_ms": None if spread is None else round(1e3 * spread, 3), "messages": len(messages)}


class SysexRealtime:
    """Collect realtime bytes WinMM delivers inside SysEx buffers on the shared input."""

    def __init__(self, port):
        self.port, self.receive, self.bytes = port, port.receive, []
        port.receive = self

    def __call__(self):
        chunks = self.receive()
        now = time.perf_counter_ns()
        self.bytes.extend((0, now, bytes((byte,))) for chunk in chunks for byte in chunk if byte >= MIDI_CLOCK_STATUS)
        return chunks

    def take(self):
        taken, self.bytes = self.bytes, []
        return taken


def driver_clock(port, messages):
    return [(stamp, port.started_ns + stamp * 1_000_000, data) for stamp, _, data in messages]


def sample_clock(reaper, clocks, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        clocks.append(reaper.clock())


def take_latency(take, timeline, recorded, clocks, midi, messages):
    first, last = clocks[0], clocks[-1]
    slope = (last["qpc_seconds"] - first["qpc_seconds"]) / (last["processing_seconds"] - first["processing_seconds"])
    anchor = min(sample["qpc_seconds"] - sample["processing_seconds"] for sample in clocks)
    capture = align_capture(recorded["path"], take, timeline)

    def audio_qpc(event_seconds):
        return anchor + recorded["origin_seconds"] + capture.origin + event_seconds

    channel = MIDI_OUT_CHANNEL - 1
    ons = [ns / 1e9 for _, ns, data in messages if data[0] == NOTE_ON | channel and data[2]]
    after_midi = [audio_qpc(due) - arrival for arrival, (due, _) in zip(ons, expected_midi_notes(timeline))]
    start_sent = next(row["sent_qpc_seconds"] for row in midi if row["status"] == START)
    start_echo = next((ns / 1e9 for _, ns, data in messages if data[0] == MIDI_START_BYTE), None)
    result = {"reaper_clock_slope": slope,
              "total_ms": 1e3 * (audio_qpc(0.0) - start_sent),
              "audio_after_midi_out_ms": {"mean": 1e3 * sum(after_midi) / len(after_midi),
                                          "min": 1e3 * min(after_midi), "max": 1e3 * max(after_midi)},
              "midi_loop_ms": None if take["clock"] == INTERNAL_CLOCK or start_echo is None
              else 1e3 * (start_echo - start_sent)}
    result["clock_samples"] = len(clocks)
    result["checks"] = {"clock_slope": abs(slope - 1.0) <= 1e-3,
                        "ordered": result["audio_after_midi_out_ms"]["min"] > 0 and result["total_ms"] > 0}
    return result


def common_receive_delays(usb, din, reference_usb=None, reference_din=None):
    """Deviations both receive paths agree on; host receive jitter differs between them."""
    faults = []
    for index, (first, second) in enumerate(zip(usb, din)):
        if reference_usb is not None:
            if index >= len(reference_usb) or index >= len(reference_din):
                break
            if abs(reference_usb[index] - reference_din[index]) > MIDI_OUT_PATH_AGREEMENT_MS:
                continue
            first, second = first - reference_usb[index], second - reference_din[index]
        if (abs(first - second) <= MIDI_OUT_PATH_AGREEMENT_MS and
                min(abs(first), abs(second)) > MIDI_OUT_FAULT_MS):
            faults.append({"index": index, "usb_ms": round(first, 3), "din_ms": round(second, 3)})
    return faults


def centered(values):
    if not values:
        return values
    median = sorted(values)[len(values) // 2]
    return [value - median for value in values]


def midi_stream(messages):
    return [bytes(data) for _, _, data in messages]


def run_midi_out_stress(capture, controls, editor, outgoing, incoming, din_in, take):
    stage_semantic_take(controls, editor, outgoing, take)
    incoming.receive_short()
    din_in.receive_short()
    controls.command("transport.command", "start")
    started = time.monotonic()
    reads = 0
    while time.monotonic() - started < MIDI_OUT_STRESS_SECONDS:
        capture.read()
        reads += 1
    controls.command("transport.command", "stop")
    elapsed = time.monotonic() - started
    time.sleep(CAPTURE_TAIL_SECONDS)
    usb, din = incoming.receive_short(), din_in.receive_short()
    row = {"take": take["label"] + "_sysex_stress", "clock": INTERNAL_CLOCK, "sysex_reads": reads}
    for port, messages in (("usb", usb), ("din", din)):
        statuses = [data[0] for _, _, data in messages]
        start = statuses.index(MIDI_START_BYTE) if MIDI_START_BYTE in statuses else None
        stop = statuses.index(STOP) if STOP in statuses else None
        held = set()
        for data in midi_stream(messages):
            if data[0] == NOTE_ON | (MIDI_OUT_CHANNEL - 1) and data[2]:
                held.add(data[1])
            elif data[0] in (NOTE_ON | (MIDI_OUT_CHANNEL - 1), NOTE_OFF | (MIDI_OUT_CHANNEL - 1)):
                held.discard(data[1])
        clocks = statuses[start:stop].count(MIDI_CLOCK_STATUS) if start is not None and stop is not None else 0
        row[port] = {"start": statuses.count(MIDI_START_BYTE), "stop": statuses.count(STOP), "clocks": clocks,
                     "note_ons": sum(1 for data in midi_stream(messages) if data[0] == NOTE_ON | (MIDI_OUT_CHANNEL - 1)
                                     and data[2]), "held_after_stop": sorted(held)}
    expected_clocks = elapsed * take["tempo_bpm"] / SECONDS_PER_MINUTE * MIDI_CLOCKS_PER_QUARTER
    row["expected_clocks"] = round(expected_clocks)
    row["checks"] = {
        "identical": midi_stream(usb) == midi_stream(din),
        "transport": all(row[port]["start"] == 1 and row[port]["stop"] == 1 for port in ("usb", "din")),
        "clock": abs(row["usb"]["clocks"] - expected_clocks) <= MIDI_OUT_CLOCK_TOLERANCE + 24,
        "notes": row["usb"]["note_ons"] > 0,
        "released": not row["usb"]["held_after_stop"] and not row["din"]["held_after_stop"],
        "sysex_traffic": reads > 0,
    }
    row["passed"] = all(row["checks"].values())
    return row


def run_midi_out(arguments):
    plan = {take["label"]: take for take in semantic_take_plan()}
    takes = [dict(plan[name], clock=clock, loops=MIDI_OUT_LOOPS, label=f"{name}_{clock}")
             for name in MIDI_OUT_TAKES for clock in MIDI_OUT_CLOCKS]
    din_port = require_din_port(arguments.din_port)
    arguments.output.mkdir(parents=True)
    report = {"mode": "midi-out", "passed": False, "runner_sha256": sha256_file(Path(__file__)),
              "limit_seconds": MIDI_OUT_RUN_LIMIT_SECONDS, "cases": []}
    output = arguments.output / MIDI_OUT_REPORT
    started = time.monotonic()
    reaper = None
    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        image = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if image["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        report["image"] = image
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        with ExitStack() as stack:
            incoming = stack.enter_context(MidiPort(arguments.usb_port, incoming=True, short_capture=True))
            outgoing = stack.enter_context(MidiPort(arguments.usb_port))
            din_in = stack.enter_context(MidiPort(din_port, incoming=True, short_capture=True))
            din_out = stack.enter_context(MidiPort(din_port))
            interleaved = SysexRealtime(incoming)
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(
                client, read_json(MIDI_MAP), definition)
            controls = PerformanceControls(capture)
            groups = midi_group_mask(definition["midi_groups"])
            for port in ("din", "usb"):
                controls.set(f"midi.{port}.rx", 1)
                controls.set(f"midi.{port}.rx.groups", groups)
                controls.set(f"midi.{port}.tx", 1)
                controls.set(f"midi.{port}.tx.groups", groups)
                controls.set(f"midi.{port}.tx.generated", 1)
                controls.set(f"midi.{port}.tx.thru_source", "off")
            _stage_channels(controls)
            stage_mixed_output(controls, editor)
            for timbre, channel in enumerate((MIDI_OUT_CHANNEL, 0)):
                controls.set("midi.out_channel", channel, timbre)
                controls.expect("midi.out_channel", channel, timbre)
            for take in takes:
                if time.monotonic() - started > MIDI_OUT_RUN_LIMIT_SECONDS:
                    raise TimeoutError("MIDI out matrix exceeded its run limit")
                timeline = expected_timeline(take)
                row = {"take": take["label"], "clock": take["clock"], "passed": False}
                report["cases"].append(row)
                recording = False
                try:
                    stage_semantic_take(controls, editor, outgoing, take)
                    before_health = _health_snapshots(capture)
                    before_transmit = capture.read(protocol.MIDI_EDIT_STATUS)
                    incoming.receive_short()
                    din_in.receive_short()
                    interleaved.take()
                    reaper.record(take["label"])
                    recording = True
                    clocks = []
                    sample_clock(reaper, clocks, CAPTURE_PREROLL_SECONDS)
                    midi = timed_semantic_playback(din_out if take["clock"] == "din" else outgoing, controls, take)
                    sample_clock(reaper, clocks, timeline["playback_seconds"] - midi[-1]["due_seconds"] +
                                 timeline["release_bound_seconds"] + CAPTURE_TAIL_SECONDS)
                    recorded = reaper.stop()
                    recording = False
                    row["audio"] = score_take(recorded["path"], take, capture_origin_seconds=recorded["origin_seconds"],
                                              midi=midi)
                    row["health"], health_passed, usb_passed = _health_report(before_health, _health_snapshots(capture))
                    after_transmit = capture.read(protocol.MIDI_EDIT_STATUS)
                    row["slate_transmit"] = {port: {name: counter_delta(after_transmit[f"midi_tx_{port}_{name}"],
                                                                         before_transmit[f"midi_tx_{port}_{name}"])
                                                    for name in ("generated_late", "generated_rejected")}
                                             for port in ("usb", "din")}
                    usb = driver_clock(incoming, incoming.receive_short())
                    row["usb_realtime_inside_sysex"] = [hex(data[0]) for _, _, data in interleaved.take()]
                    row["usb"] = score_midi_out(take, timeline, usb, "usb")
                    din_messages = driver_clock(din_in, din_in.receive_short())
                    row["din"] = score_midi_out(take, timeline, din_messages, "din")
                    row["identical_streams"] = midi_stream(usb) == midi_stream(din_messages)
                    row["latency"] = {port: take_latency(take, timeline, recorded, clocks, midi, messages)
                                      for port, messages in (("usb", usb), ("din", din_messages))}
                    row["passed"] = (row["audio"]["passed"] and health_passed and usb_passed and
                                     row["usb"]["passed"] and row["din"]["passed"] and row["identical_streams"] and
                                     not any(any(port.values()) for port in row["slate_transmit"].values()) and
                                     all(all(value["checks"].values()) for value in row["latency"].values()))
                    print(take["label"], "slate", row["slate_transmit"], "audio", row["audio"]["passed"],
                          "identical", row["identical_streams"],
                          "inside", row["usb_realtime_inside_sysex"],
                          *(f"{port} latency total {value['total_ms']:.2f} audio-after-midi "
                            f"{value['audio_after_midi_out_ms']['mean']:.2f} "
                            f"[{value['audio_after_midi_out_ms']['min']:.2f},{value['audio_after_midi_out_ms']['max']:.2f}] "
                            f"midi-loop {value['midi_loop_ms']}" for port, value in row["latency"].items()),
                          *(f"{port} ons {row[port]['note_ons']}/{row[port]['expected_note_ons']} clocks "
                            f"{row[port]['clocks']}/{row[port]['expected_clocks']} latency {row[port]['latency_mean_ms']} "
                            f"spread {row[port]['spread_ms']} ms {row[port]['transport']} "
                          f"{[name for name, ok in row[port]['checks'].items() if not ok]}" for port in ("usb", "din")),
                          "passed", row["passed"], flush=True)
                except Exception as error:
                    row["error"] = error_text(error)
                    print(take["label"], row["error"], flush=True)
                finally:
                    outgoing.short(STOP)
                    controls.command("transport.command", "stop")
                    if recording:
                        reaper.stop()
                    write_json(output, report)
            for row in report["cases"]:
                reference = next((other for other in report["cases"] if other.get("clock") == INTERNAL_CLOCK and
                                  other["take"].rsplit("_", 1)[0] == row["take"].rsplit("_", 1)[0]), None)
                gates = {}
                for port in ("usb", "din"):
                    mine = [gate["gate_ms"] for gate in row.get(port, {}).get("gates", ())]
                    theirs = [gate["gate_ms"] for gate in (reference or {}).get(port, {}).get("gates", ())]
                    deviation = (max(abs(a - b) for a, b in zip(mine, theirs))
                                 if mine and theirs and len(mine) == len(theirs) else None)
                    gates[port] = deviation
                row["host_gate_deviation_ms"] = gates
                gate = {port: [gate["gate_ms"] for gate in row.get(port, {}).get("gates", ())] for port in ("usb", "din")}
                ref = {port: [gate["gate_ms"] for gate in (reference or {}).get(port, {}).get("gates", ())]
                       for port in ("usb", "din")}
                row["host_gate_delays"] = common_receive_delays(gate["usb"], gate["din"], ref["usb"], ref["din"])
                flagged = common_receive_delays(*(centered(row.get(port, {}).get("on_offsets_ms", [])) for port in ("usb", "din")))
                row["host_receive_delays"] = flagged
                row["host_receive_spread_ms"] = {port: row.get(port, {}).get("spread_ms") for port in ("usb", "din")}
                if any(value is None for value in gates.values()):
                    row["passed"] = False
                print(row["take"], "host receive delays", row["host_receive_delays"],
                      "host gate deviation", gates, "host spread", row["host_receive_spread_ms"],
                      "passed", row["passed"], flush=True)
            stress = dict(plan[MIDI_OUT_STRESS_TAKE], clock=INTERNAL_CLOCK)
            try:
                row = run_midi_out_stress(capture, controls, editor, outgoing, incoming, din_in, stress)
            except Exception as error:
                row = {"take": stress["label"] + "_sysex_stress", "passed": False,
                       "error": error_text(error)}
            finally:
                outgoing.short(STOP)
                controls.command("transport.command", "stop")
            report["cases"].append(row)
            print(row["take"], {key: row.get(key) for key in ("sysex_reads", "expected_clocks", "usb", "din", "checks", "error")},
                  "passed", row["passed"], flush=True)
            for timbre in range(2):
                controls.set("midi.out_channel", 0, timbre)
        report["elapsed_seconds"] = round(time.monotonic() - started, 1)
        report["passed"] = len(report["cases"]) == len(takes) + 1 and all(row["passed"] for row in report["cases"])
    except Exception as error:
        report["error"] = error_text(error)
    finally:
        if reaper is not None:
            reaper.close()
        write_json(output, report)
    print("elapsed", report.get("elapsed_seconds"), "passed", report["passed"], report.get("error", ""), flush=True)
    return 0 if report["passed"] else 1


CAPTURE_LATENCY_REPORT = "capture-latency-reaper.json"
CAPTURE_LATENCY_SESSIONS = 4
CAPTURE_LATENCY_TAKES = 2
CAPTURE_LATENCY_LOOPS = 3
CAPTURE_LATENCY_TAKE = "notes_rests_ties_sub_linear"
CAPTURE_AGE_SPREAD_LIMIT_MS = 1.0
CAPTURE_AGE_JITTER_LIMIT_MS = 1.0


def run_capture_latency(arguments):
    """Measure Slate MIDI out to captured audio across fresh REAPER sessions."""
    arguments.output.mkdir(parents=True)
    take = dict({t["label"]: t for t in semantic_take_plan()}[CAPTURE_LATENCY_TAKE],
                clock=INTERNAL_CLOCK, loops=CAPTURE_LATENCY_LOOPS)
    timeline = expected_timeline(take)
    report = {"mode": "capture-latency", "passed": False, "sessions": []}
    output = arguments.output / CAPTURE_LATENCY_REPORT
    started = time.monotonic()
    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        usb_audio_setting.enable(arguments.usb_port)
        with ExitStack() as stack:
            incoming = stack.enter_context(MidiPort(arguments.usb_port, incoming=True, short_capture=True))
            outgoing = stack.enter_context(MidiPort(arguments.usb_port))
            capture = Capture(incoming, outgoing)
            capture.read()
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(
                client, read_json(MIDI_MAP), definition)
            controls = PerformanceControls(capture)
            controls.set("midi.usb.tx.generated", 1)
            _stage_channels(controls)
            stage_mixed_output(controls, editor)
            controls.set("midi.out_channel", MIDI_OUT_CHANNEL, 0)
            for session in range(CAPTURE_LATENCY_SESSIONS):
                session_arguments = argparse.Namespace(**vars(arguments))
                session_arguments.output = arguments.output / f"session-{session + 1}"
                session_arguments.output.mkdir()
                reaper = ReaperCapture(session_arguments)
                row = {"session": session + 1, "takes": []}
                report["sessions"].append(row)
                try:
                    reaper.start()
                    for index in range(CAPTURE_LATENCY_TAKES):
                        stage_semantic_take(controls, editor, outgoing, take)
                        before = reaper.capture_status()
                        incoming.receive_short()
                        reaper.record(f"latency_{session + 1}_{index + 1}")
                        clocks = []
                        sample_clock(reaper, clocks, CAPTURE_PREROLL_SECONDS)
                        midi = timed_semantic_playback(outgoing, controls, take)
                        sample_clock(reaper, clocks, timeline["playback_seconds"] - midi[-1]["due_seconds"] +
                                     timeline["release_bound_seconds"] + CAPTURE_TAIL_SECONDS)
                        status = reaper.capture_status()
                        recorded = reaper.stop()
                        latency = take_latency(take, timeline, recorded, clocks, midi,
                                               driver_clock(incoming, incoming.receive_short()))
                        result = {"audio_after_midi_ms": latency["audio_after_midi_out_ms"]["mean"],
                                  "total_ms": latency["total_ms"], "clock_slope": latency["reaper_clock_slope"],
                                  "capture": status, "errors": status["errors"] - before["errors"]}
                        row["takes"].append(result)
                        print(f"session {session + 1} take {index + 1}: audio after MIDI "
                              f"{result['audio_after_midi_ms']:.2f} ms, plugin queue {status['queue_ms']} ms, "
                              f"input {status['input_ms']} ms, burst {status['largest_burst_frames']} frames, "
                              f"capture age {status['age_ms']} ms jitter {status['age_jitter_ms']} ms, "
                              f"errors {result['errors']}", flush=True)
                        write_json(output, report)
                finally:
                    controls.command("transport.command", "stop")
                    reaper.close()
            controls.set("midi.out_channel", 0, 0)
        values = [take["audio_after_midi_ms"] for row in report["sessions"] for take in row["takes"]]
        report["latency_ms"] = {"min": min(values), "max": max(values), "spread": max(values) - min(values)}
        report["errors"] = sum(take["errors"] for row in report["sessions"] for take in row["takes"])
        report["elapsed_seconds"] = round(time.monotonic() - started, 1)
        ages = [take["capture"]["age_ms"] for row in report["sessions"] for take in row["takes"]]
        report["capture_age_ms"] = {"min": min(ages), "max": max(ages), "spread": max(ages) - min(ages),
                                    "jitter_max": max(take["capture"]["age_jitter_ms"]
                                                      for row in report["sessions"] for take in row["takes"])}
        report["passed"] = (report["errors"] == 0 and
                            report["capture_age_ms"]["spread"] <= CAPTURE_AGE_SPREAD_LIMIT_MS and
                            report["capture_age_ms"]["jitter_max"] <= CAPTURE_AGE_JITTER_LIMIT_MS)
    except Exception as error:
        report["error"] = error_text(error)
    finally:
        write_json(output, report)
    print("capture age", report.get("capture_age_ms"), "audio after MIDI", report.get("latency_ms"),
          "errors", report.get("errors"), "elapsed",
          report.get("elapsed_seconds"), "passed", report["passed"], report.get("error", ""), flush=True)
    return 0 if report["passed"] else 1


CAPTURE_RELEASE_REPORT = "capture-release-reaper.json"
CAPTURE_RELEASE_SECONDS = 3.0
CAPTURE_STEADY_SECONDS = 5.0


def run_capture_release(arguments):
    """Check that Slate Capture holds the input only while REAPER processes audio."""
    arguments.output.mkdir(parents=True)
    report = {"mode": "capture-release", "passed": False, "checks": {}}
    checks = report["checks"]
    try:
        usb_audio_setting.select(arguments.usb_port, True)
        with ReaperCapture(arguments) as reaper:
            checks["connects"] = reaper.wait_connected()
            before = reaper.capture_status()["errors"]
            time.sleep(CAPTURE_STEADY_SECONDS)
            report["steady_errors"] = reaper.capture_status()["errors"] - before
            checks["steady_without_errors"] = report["steady_errors"] == 0 and reaper.is_connected()
            checks["held_while_processing"] = not input_is_free(CAPTURE_RELEASE_SECONDS) and reaper.is_connected()
            reaper.run_audio(False)
            checks["free_while_stopped"] = input_is_free(CAPTURE_RELEASE_SECONDS)
            reaper.run_audio(True)
            checks["reconnects"] = reaper.wait_connected()
        checks["free_after_exit"] = input_is_free(CAPTURE_RELEASE_SECONDS)
        report["passed"] = all(checks.values())
    except Exception as error:
        report["error"] = error_text(error)
    finally:
        write_json(arguments.output / CAPTURE_RELEASE_REPORT, report)
    print("capture release", checks, "passed", report["passed"], report.get("error", ""), flush=True)
    return 0 if report["passed"] else 1


FILTER_GAIN_REPORT = "filter-gain-reaper.json"
FILTER_GAIN_MATRIX = "filter-gain-matrix.csv"


def write_filter_gain_matrix(path, cases):
    with Path(path).open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=filter_gain.MATRIX_COLUMNS, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(filter_gain.matrix_rows(cases))


def print_filter_gain_summary(summary):
    for group in summary["groups"]:
        print(f"{group['engine']} r{group['resonance']} c{group['cutoff']}: reference spread "
              f"{group['reference_spread_db']} dB, worst deviation {group['maximum_deviation_db']} dB, "
              f"{'PASS' if group['passed'] else 'FAIL'}", flush=True)
    if summary["direct_pre_level_peak"] is not None:
        print(f"Direct SUB pre-Timbre-Level peak {summary['direct_pre_level_peak']:.4f}", flush=True)


def run_filter_gain(arguments):
    """Record each filter variant over USB while Drive steps per bar, then score every bar."""
    plan = tuple(read_json(arguments.filter_window)["takes"])
    planned = filter_gain.planned_seconds(plan, LIVE_CASE_OVERHEAD_SECONDS)
    if planned > LIVE_RUN_LIMIT_SECONDS:
        raise SystemExit(f"{len(plan)} takes plan {planned:.0f} s, above the "
                         f"{LIVE_RUN_LIMIT_SECONDS} s live-run limit")
    arguments.output.mkdir(parents=True)
    report = {
        "passed": False, "mode": "filter-gain",
        "window": None if arguments.filter_window is None else str(arguments.filter_window),
        "runner_sha256": sha256_file(Path(__file__)),
        "scorer_sha256": sha256_file(Path(filter_gain.__file__)),
        "project_sha256": sha256_file(arguments.project),
        "script_sha256": sha256_file(REAPER_SCRIPT),
        "planned_takes": len(plan), "planned_seconds": planned,
        "live_limit_seconds": LIVE_RUN_LIMIT_SECONDS, "cases": [], "panel": [],
    }
    output = arguments.output / FILTER_GAIN_REPORT
    reaper = None

    def save():
        write_json(output, report)

    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        image = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if image["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        report["image"] = image
        report["dfu_exit"] = str(exit_session)
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        with ExitStack() as stack:
            incoming = stack.enter_context(MidiPort(arguments.usb_port, incoming=True))
            outgoing = stack.enter_context(MidiPort(arguments.usb_port))
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            editor = PublicParameterEditor(
                client, read_json(MIDI_MAP), definition)
            controls = PerformanceControls(capture)
            controls.set("midi.usb.rx", 1)
            controls.set("midi.usb.rx.groups", midi_group_mask(definition["midi_groups"]))
            _stage_channels(controls)
            stage_mixed_output(controls, editor)
            for take in plan:
                timeline = expected_timeline(take)
                row = {"take": take, "timeline": {key: value for key, value in timeline.items()
                                                  if key != "events"},
                       "passed": False}
                report["cases"].append(row)
                recording = False
                try:
                    row["staging"] = stage_semantic_take(controls, editor, outgoing, take)
                    before_sequence = live_timbres(client)[0]
                    before_health = _health_snapshots(capture)
                    reaper.record(take["label"])
                    recording = True
                    time.sleep(CAPTURE_PREROLL_SECONDS)
                    row["midi"] = timed_semantic_playback(outgoing, controls, take)
                    time.sleep(timeline["playback_seconds"] - row["midi"][-1]["due_seconds"] +
                               timeline["release_bound_seconds"] + CAPTURE_TAIL_SECONDS)
                    recorded = reaper.stop()
                    recording = False
                    after_health = _health_snapshots(capture)
                    after_sequence = live_timbres(client)[0]
                    row["sequencer"] = {
                        "expected_events": len(timeline["events"]),
                        "consumed_events": counter_delta(after_sequence["consumed_events"],
                                                         before_sequence["consumed_events"]),
                        "source_steps": counter_delta(after_sequence["source_steps"],
                                                      before_sequence["source_steps"]),
                    }
                    row["audio"] = {"path": str(recorded["path"]),
                                    "origin_seconds": recorded["origin_seconds"],
                                    "sha256": sha256_file(recorded["path"])}
                    row["score"] = filter_gain.score_take(recorded["path"], take, midi=row["midi"])
                    overload = any(cell["clamp_allowed"] and cell["family"] != "pad" for cell in take["cells"])
                    row["health"], health_passed, usb_passed = _health_report(before_health, after_health,
                                                                              overload=overload)
                    row["checks"] = {
                        "score": row["score"]["passed"],
                        "health": health_passed, "usb_audio": usb_passed,
                        "event_count": (row["sequencer"]["consumed_events"] ==
                                        row["sequencer"]["source_steps"] ==
                                        row["sequencer"]["expected_events"]),
                    }
                    row["passed"] = all(row["checks"].values())
                    print(take["label"], row["passed"], flush=True)
                except Exception as error:
                    row["error"] = error_text(error)
                    print(take["label"], row["error"], flush=True)
                finally:
                    try:
                        outgoing.short(STOP)
                        for channel in range(2):
                            outgoing.short(CONTROL_CHANGE | channel, ALL_NOTES_OFF, 0)
                        controls.command("transport.command", "stop")
                        if recording:
                            recorded = reaper.stop()
                            row.setdefault("cleanup_audio", {"path": str(recorded["path"]),
                                                             "origin_seconds": recorded["origin_seconds"]})
                    except Exception as cleanup_error:
                        row["cleanup_error"] = error_text(cleanup_error)
                        row["passed"] = False
                    save()
            # The takes leave native ACID playback armed; direct MIDI must reach the voices afterwards.
            for timbre in range(2):
                _set_readback(editor, "linear.mode", "off", timbre)
        scored = [row for row in report["cases"] if "score" in row]
        report["summary"] = filter_gain.summarize(scored)
        write_filter_gain_matrix(arguments.output / FILTER_GAIN_MATRIX, scored)
        print_filter_gain_summary(report["summary"])
        report["passed"] = (len(report["cases"]) == len(plan) and all(row["passed"] for row in report["cases"]) and
                            report["summary"]["passed"])
        save()
        return 0 if report["passed"] else 1
    except Exception as error:
        report["error"] = error_text(error)
        save()
        return 1
    finally:
        if reaper is not None:
            reaper.close()


FILTER_CASES = (
    ("clean12", {"filter.synthesis.lowpass.type": 0}),
    ("ladder24", {"filter.synthesis.lowpass.type": 1}),
    ("ladder24-bass-comp", {"filter.synthesis.lowpass.type": 1, "filter.synthesis.lowpass.bass_comp": 1}),
    ("ladder24-drive", {"filter.synthesis.lowpass.type": 1, "filter.synthesis.lowpass.drive": 1.0}),
    ("ms20", {"filter.synthesis.lowpass.type": 2}),
    ("ms20-drive", {"filter.synthesis.lowpass.type": 2, "filter.synthesis.lowpass.drive": 1.0}),
    ("diode18", {"filter.synthesis.lowpass.type": 3}),
)


def bounded_window_seconds(requested, case_count):
    """Return the per-case window that keeps the whole live run within LIVE_RUN_LIMIT_SECONDS."""
    available = LIVE_RUN_LIMIT_SECONDS // case_count - LIVE_CASE_OVERHEAD_SECONDS
    if available < LIVE_WINDOW_MINIMUM_SECONDS or (requested is not None and requested > available):
        raise SystemExit(f"{case_count} cases allow at most {available} s per window within the "
                         f"{LIVE_RUN_LIMIT_SECONDS} s live-run limit; select fewer cases")
    return min(MODULATION_WORKLOAD_SECONDS, available) if requested is None else requested


def host_capture_dropout(case):
    """True when the host stopped pulling USB Audio packets and no other check failed."""
    return case["timing_checks"]["failures"] == [USB_AUDIO_COVERAGE_FAILURE]


def _run_dual_workloads(arguments, mode, cases):
    """Record each (label, engines, values[, options]) case while measuring the modulation workload.

    Options may select the sequencer `case` (default `dual-internal`) and the `bank_edits` pattern.
    `--only` limits the run to named cases. The first case whose only failure is the host USB capture
    coverage is measured once more; the discarded attempt stays in the report."""
    unknown = set(arguments.only or ()) - {case[0] for case in cases}
    if unknown:
        raise SystemExit(f"unknown case label for --{mode}: {', '.join(sorted(unknown))}")
    din_port = require_din_port(arguments.din_port)
    selected = [case for case in cases if not arguments.only or case[0] in arguments.only]
    arguments.seconds = bounded_window_seconds(arguments.seconds, len(selected))
    arguments.output.mkdir(parents=True)
    output = arguments.output / f"{mode}-reaper.json"
    report = {"mode": mode, "passed": False, "panel": [], "cases": []}
    reaper = None
    catalog = parameter_catalog(engines=PERFORMANCE_ENGINES)
    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        report["image"] = dfu_identity(exit_session, "timing")
        if report["image"]["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        report["dfu_exit"] = str(exit_session)
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        retries = 1
        for label, engines, values, *options in cases:
            if arguments.only and label not in arguments.only:
                continue
            options = options[0] if options else {}
            bank_edits = options.get("bank_edits") or {
                "banks-steady": "steady", "banks-single": "single", "banks-both": "both"}.get(
                label, "opposed" if mode == "wavetable" or (mode, engines) == ("direct", "wavetable-sub") else "single")
            discarded = []
            while True:
                case = {"label": label, "engines": engines, "values": values, "bank_edits": bank_edits}
                report["cases"].append(case)

                measured = {}
                def record_window(capture, *args, **kwargs):
                    nonlocal measured
                    for timbre, engine in enumerate(engines.split("-")):
                        if engine == "kick" and engines == "kick-kick":
                            reverse = options.get("reverse", False)
                            set_value(capture, catalog, "engine.kick.tune_note",
                                      (29, 36)[timbre ^ int(reverse)], timbre=timbre)
                        owner = "engine." + {"wavetable": "wt"}.get(engine, engine) + "."
                        for name, value in values.items():
                            if name.startswith("engine.") and not name.startswith(owner):
                                continue
                            if engine == "fm" and name.startswith("engine.fm.") and name.endswith(".waveform"):
                                continue
                            set_value(capture, catalog, name, value, timbre=timbre)
                    reaper.record(label)
                    measured = capture_window(capture, *args, **kwargs)
                    return measured

                fm_waveforms = ([values[f"engine.fm.{op}.waveform"] for op in FM_OPERATORS]
                                if all(f"engine.fm.{op}.waveform" in values for op in FM_OPERATORS) else None)
                workload = argparse.Namespace(**{**vars(workload_parser().parse_args([])), **dict(
                    midi_port=arguments.usb_port, din_port=din_port, engines=engines,
                    rates=("maximum",), cases=(options.get("case", "dual-internal"),),
                    seconds=arguments.seconds, modulation=True,
                    velocity=False, automation=None, automation_burst=False, detail=arguments.detail,
                    foreground=True, usb_audio="streaming", bank_edits=bank_edits,
                    hot_path=arguments.hot_path,
                    fm_algorithm=values.get("engine.fm.algorithm", FM_DEFAULT_ALGORITHM),
                    fm_waveforms=fm_waveforms, kick_reverse=options.get("reverse", False))})
                case["timing_passed"] = measure_linear(workload, record_window) == 0
                case["producer"] = measured["producer"]
                if mode == "kick":
                    case["producer_limit"] = KICK_PRODUCER_LIMIT
                    case["timing_passed"] &= case["producer"]["maximum_cycles"] <= KICK_PRODUCER_LIMIT
                case["peak"] = measured["peak"]
                case["scopes"] = measured["scopes"]
                case["foreground"] = next(row for row in measured["scopes"] if row["name"] == "foreground")
                case["timing_checks"] = measured["check"]
                case["usb_audio"] = measured["usb_audio"]
                if "bank_switches" in measured:
                    case["bank_requests"] = len(measured["bank_switches"]["requests"])
                    case["fade_blocks"] = measured["usb_timing"]["after"]["wavetable_fade_blocks"]
                    case["dual_fade_blocks"] = measured["usb_timing"]["after"]["wavetable_dual_fade_blocks"]
                time.sleep(CAPTURE_TAIL_SECONDS)
                recorded = reaper.stop()
                case["audio"] = score_audio(recorded["path"])
                print(label, case["timing_passed"], case.get("producer"), flush=True)
                write_json(output, report)
                if retries == 0 or discarded or not host_capture_dropout(case):
                    break
                retries -= 1
                discarded.append(dict(producer=case["producer"], usb_audio_packets=case["usb_audio"]["packets"],
                                      audio=case["audio"]["path"]))
                report["cases"].pop()
                print(label, "host USB capture dropout; measuring again", flush=True)
            if discarded:
                case["discarded_attempts"] = discarded
                write_json(output, report)
        report["passed"] = all(case["timing_passed"] and case["audio"]["passed"]
                               for case in report["cases"])
    except Exception as error:
        report["error"] = error_text(error)
    finally:
        try:
            if reaper is not None:
                reaper.close()
        finally:
            write_json(output, report)
    return 0 if report["passed"] else 1


KICK_PRODUCER_LIMIT = PROFILE["reference_cycles"]["full_instrument"]


MORPH_ENGINES = ENGINE_NAMES
MORPH_LFO_RATES_HZ = {"kick": (1.0,)}
MORPH_DEFAULT_LFO_RATES_HZ = (1.0, 8.0)
MORPH_HOLD_SECONDS = 4.0
MORPH_SCORE_SKIP_SECONDS = 0.5
MORPH_SCORE_END_MARGIN_SECONDS = 0.1
MORPH_SETTLE_SECONDS = 0.3
MORPH_KICK_INTERVAL_SECONDS = 0.125
MORPH_KICK_GATE_SECONDS = 0.05
MORPH_KEY = 48
MORPH_KNOB = 0.5
MORPH_PATH_AMOUNTS = (0.0, 0.25, 0.5, 0.75, 1.0)
MORPH_ROUTE = "mod.route.01"
MORPH_RECEIVE_CHANNELS = (1,)
MORPH_LEVEL_DB = -12.0
MORPH_SUSTAINED = {"env.amp.sustain_ramp.target": 1.0}
MORPH_COMMON = {"env.filter.amount": 0.0, "output.timbre_level": MORPH_LEVEL_DB,
                "mod.lfo.1.shape": "triangle", "mod.lfo.1.timebase": "hz", "mod.lfo.1.amount": 1.0}
MORPH_KICK_BODY_DECAY_SECONDS = 0.08
MORPH_ENGINE_SETTINGS = {"sub": MORPH_SUSTAINED, "acid": MORPH_SUSTAINED, "wavetable": MORPH_SUSTAINED,
                         "kick": {"engine.kick.body.decay": MORPH_KICK_BODY_DECAY_SECONDS}}
MORPH_SOUND_A = {"filter.synthesis.lowpass.cutoff": 0.3, "filter.synthesis.lowpass.resonance": 0.1}
MORPH_SOUND_B = {"filter.synthesis.lowpass.cutoff": 0.85, "filter.synthesis.lowpass.resonance": 0.4}
MORPH_ENGINE_SOUND_A = {"fm": {"filter.synthesis.lowpass.cutoff": 0.17},
                        "kick": {"engine.kick.body.harmonics": 0.0}}
MORPH_ENGINE_SOUND_B = {"fm": {"filter.synthesis.lowpass.cutoff": 0.40},
                        "kick": {"engine.kick.body.harmonics": 1.0}}


def _morph_take(reaper, capture, editor, outgoing, mapping, label, engine, amount, depth):
    _set_readback(editor, MORPH_ROUTE + ".depth", depth, 0)
    set_morph_amount(outgoing, mapping, MORPH_RECEIVE_CHANNELS, amount)
    time.sleep(MORPH_SETTLE_SECONDS)
    before = capture.read()
    reaper.record(label)
    time.sleep(CAPTURE_PREROLL_SECONDS)
    if engine == "kick":
        stop = time.perf_counter() + MORPH_HOLD_SECONDS
        while time.perf_counter() < stop:
            outgoing.short(NOTE_ON, MORPH_KEY, NOTE_VELOCITY)
            time.sleep(MORPH_KICK_GATE_SECONDS)
            outgoing.short(NOTE_OFF, MORPH_KEY, 0)
            time.sleep(MORPH_KICK_INTERVAL_SECONDS - MORPH_KICK_GATE_SECONDS)
    else:
        outgoing.short(NOTE_ON, MORPH_KEY, NOTE_VELOCITY)
        time.sleep(MORPH_HOLD_SECONDS)
        outgoing.short(NOTE_OFF, MORPH_KEY, 0)
    time.sleep(CAPTURE_TAIL_SECONDS)
    path = reaper.stop()["path"]
    after = capture.read()
    timing = diagnostic_snapshot.nominal_window(before, after)
    timing["producer_maximum_cycles_since_boot"] = after["producer_maximum_cycles"]
    return path, timing


def _clear_morph(editor, outgoing, mapping, staged):
    set_morph_amount(outgoing, mapping, MORPH_RECEIVE_CHANNELS, 0.0)
    _set_readback(editor, MORPH_ROUTE + ".depth", 0.0, 0)
    if staged is not None:
        editor.client.library_program("a", "morph_clear_b", staged["slot"], bank=staged["bank"], guard=(0, 0))


def _stage_morph_engine(controls, editor, outgoing, mapping, engine, lfo_hz, previous):
    """Timbre A carries engine with B staged as A plus the B overrides; LFO and routes match in A and B."""
    _clear_morph(editor, outgoing, mapping, previous)
    controls.select_mix((engine, "sub"))
    _set_readback(editor, TIMBRE_MUTE, 1, 1)
    _set_readback(editor, TIMBRE_MUTE, 0, 0)
    controls.set("linear.mode", "off", 0)
    sound_a = {**MORPH_SOUND_A, **MORPH_ENGINE_SOUND_A.get(engine, {})}
    sound_b = {**MORPH_SOUND_B, **MORPH_ENGINE_SOUND_B.get(engine, {})}
    settings = {**MORPH_COMMON, **MORPH_ENGINE_SETTINGS.get(engine, {}), "mod.lfo.1.rate": lfo_hz,
                MORPH_ROUTE + ".source": "L1", MORPH_ROUTE + ".destination": MORPH_DESTINATION, **sound_b}
    for name, value in settings.items():
        _set_readback(editor, name, value, 0)
    staged = stage_morph_b(editor.client, (0,))["a"]
    for name, value in sound_a.items():
        _set_readback(editor, name, value, 0)
    if editor.client.live_status()["timbre"][0]["morph_state"] != MORPH_STATE_ACTIVE:
        raise RuntimeError(f"morph B is not active on {engine}")
    return staged


def _morph_cases(arguments, report, path, reaper, capture, controls, editor, outgoing, mapping):
    window = (CAPTURE_PREROLL_SECONDS + MORPH_SCORE_SKIP_SECONDS,
              CAPTURE_PREROLL_SECONDS + MORPH_HOLD_SECONDS - MORPH_SCORE_END_MARGIN_SECONDS)
    staged = None
    try:
        for engine in arguments.only or MORPH_ENGINES:
            references = None
            for lfo_hz in MORPH_LFO_RATES_HZ.get(engine, MORPH_DEFAULT_LFO_RATES_HZ):
                label = f"{engine}-{lfo_hz:g}hz"
                row = {"engine": engine, "lfo_hz": lfo_hz, "timing": {}}
                report["cases"].append(row)
                staged = _stage_morph_engine(controls, editor, outgoing, mapping, engine, lfo_hz, staged)
                if references is None:
                    references = []
                    for amount in MORPH_PATH_AMOUNTS:
                        name = f"{engine}-path-{round(amount * 100)}"
                        reference, row["timing"][name] = _morph_take(
                            reaper, capture, editor, outgoing, mapping, name, engine, amount, 0.0)
                        references.append(reference)
                modulated, row["timing"]["modulated"] = _morph_take(
                    reaper, capture, editor, outgoing, mapping, label, engine, MORPH_KNOB, 1.0)
                row["audio"] = score_morph_captures(
                    references, modulated, window, lfo_hz, lfo_hz == min(MORPH_DEFAULT_LFO_RATES_HZ),
                    MORPH_KICK_INTERVAL_SECONDS if engine == "kick" else None)
                row["passed"] = row["audio"]["passed"] and all(item["passed"] for item in row["timing"].values())
                print(label, row["passed"], {name: round(row["audio"][name], 3) for name in
                                             ("axis_db", "position_low", "position_high", "rate_hz")},
                      row["audio"]["checks"], flush=True)
                write_json(path, report)
    finally:
        _clear_morph(editor, outgoing, mapping, staged)
        _set_readback(editor, TIMBRE_MUTE, 0, 1)


def run_morph_modulation(arguments):
    """LFO1 to MORPH at 100% depth on each engine, located on the path of static captures from A to B."""
    arguments.output.mkdir(parents=True)
    path = arguments.output / "morph-modulation.json"
    report = {"passed": False, "mode": "morph-modulation", "cases": [],
              "runner_sha256": sha256_file(Path(__file__)),
              "scorer_sha256": sha256_file(ROOT / "tools/slate_tools/device/morph_audio.py")}
    reaper = None
    try:
        exit_session = arguments.dfu_exit or fresh_timing(arguments)
        report["image"] = dfu_identity(exit_session, "timing")
        expected = artifacts.inspection("application", timing=True)["developer_image"]
        if report["image"]["source_identity_sha256"] != expected["source_identity_sha256"]:
            raise ValueError("Timing DFU evidence differs from the current verified build")
        usb_audio_setting.enable(arguments.usb_port)
        reaper = ReaperCapture(arguments)
        report["reaper"] = reaper.start()
        with MidiPort(arguments.usb_port, incoming=True) as incoming, MidiPort(arguments.usb_port) as outgoing:
            capture = Capture(incoming, outgoing)
            check_identity(capture.read(protocol.PROFILE_STATUS), expected)
            capture.read()
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            definition, _ = parameters.inputs()
            controls = PerformanceControls(capture)
            mapping = read_json(MIDI_MAP)
            editor = PublicParameterEditor(client, mapping, definition)
            controls.set("midi.usb.rx", 1)
            controls.set("midi.usb.rx.groups", midi_group_mask(definition["midi_groups"]))
            _stage_channels(controls)
            controls.command("transport.command", "stop")
            controls.set(OUTPUT_MODE, "mix")
            _morph_cases(arguments, report, path, reaper, capture, controls, editor, outgoing, mapping)
        report["passed"] = bool(report["cases"]) and all(row["passed"] for row in report["cases"])
    except Exception as error:
        report["error"] = error_text(error)
        print(report["error"], flush=True)
    finally:
        write_json(path, report)
        if reaper is not None:
            reaper.close()
    return 0 if report["passed"] else 1


def run_kick(arguments):
    cases = []
    for engines in KICK_MIXES:
        for reverse in ((False, True) if engines == "kick-kick" else (False,)):
            for beater in ("TAP", "KNOK", "METL"):
                for direct in ("ON", "OFF"):
                    order = "-reverse" if reverse else ""
                    label = f"{engines}{order}-{beater.lower()}-{direct.lower()}"
                    values = {"engine.kick.click.beater": beater, "engine.kick.body.direct": direct}
                    cases.append((label, engines, values, {"reverse": reverse, "bank_edits": "both"}))
    return _run_dual_workloads(arguments, "kick", cases)


def run_modulation(arguments):
    return _run_dual_workloads(arguments, "modulation", [
        (engines, engines, {}) for engines in ("sub-sub", "wavetable-sub", "wavetable-acid", "fm-sub")])


ACID_FILTER_CASES = (
    ("acid-diode18", {}),
    ("acid-clean12", {"filter.synthesis.lowpass.type": 0}),
    ("acid-diode18-drive", {"filter.synthesis.lowpass.drive": 1.0}),
)


WAVETABLE_ENGINE_PAIRS = ("wavetable-sub", "sub-wavetable", "wavetable-acid", "acid-wavetable")
WAVETABLE_COUPLED = {
    "engine.wt.fm.depth": 6.0, "engine.wt.fm.ratio": "ratio_3_2",
    "engine.wt.osc1.phase_warp": 0.75, "engine.wt.osc2.phase_warp": -0.65,
    "engine.wt.ring_mod": 0.5, "engine.wt.osc1.start_phase": 0.25,
    "engine.wt.osc2.start_phase": 0.75,
}

WAVETABLE_WARP_MODES = ("MIRROR", "SYNC", "PWM", "QUANT")

def run_wavetable_normal(arguments):
    image = dfu_identity(arguments.dfu_exit, "normal")
    if image["source_identity_sha256"] != image_source_identity("application").hex():
        raise ValueError("Normal DFU receipt differs from the current source")
    usb_audio_setting.enable(arguments.usb_port)
    definition, ledger = parameters.inputs()
    oracle = Oracle(definition, ledger)
    settings = {**WAVETABLE_COUPLED, "engine.wt.osc1.bank": WAVETABLE_BANK_PAIR[0],
                "engine.wt.osc2.bank": WAVETABLE_BANK_PAIR[1]}
    edits = {(0, name): value for name, value in settings.items()}
    takes = [(PROGRAM, "a", ("wavetable",))]
    arguments.output.mkdir(parents=True)
    report = {"image": image, "mode": "wavetable-normal", "cases": [],
              "panel": [], "restored_targets": [], "passed": False}
    path = arguments.output / "wavetable-normal-reaper.json"
    reaper = None
    try:
        with MidiPort(arguments.usb_port, incoming=True) as incoming, MidiPort(arguments.usb_port) as outgoing:
            client = public_sysex.Client(incoming, outgoing)
            client.verify_identity()
            panel = Panel(client, report["panel"])
            reaper = ReaperCapture(arguments)
            report["reaper"] = reaper.start()
            originals = {target: client.export(target) for _, target, _ in takes}
            for target, wire in originals.items():
                (arguments.output / f"original-{target}.bin").write_bytes(wire)
            try:
                for kind, target, engines in takes:
                    record = Record(kind, engines, edits)
                    wire = preset_frame(kind, oracle.payload(record), 0, portable=True)
                    round_trip(client, target, wire, confirm=lambda _: panel.press("push"))
                    reaper.record(target)
                    try:
                        time.sleep(CAPTURE_PREROLL_SECONDS)
                        outgoing.short(NOTE_ON, LINEAR_ROOT, NOTE_VELOCITY)
                        time.sleep(PLAYBACK_SECONDS)
                    finally:
                        outgoing.short(NOTE_OFF, LINEAR_ROOT, 0)
                    time.sleep(CAPTURE_TAIL_SECONDS)
                    recorded = reaper.stop()
                    report["cases"].append({"label": target, "portable_sha256": sha256(wire).hexdigest(),
                                            "audio": score_audio(recorded["path"])})
                    write_json(path, report)
            except Exception as error:
                report["error"] = error_text(error)
            finally:
                for target in originals:
                    try:
                        if client.export(target) != originals[target]:
                            round_trip(client, target, originals[target], confirm=lambda _: panel.press("push"))
                        report["restored_targets"].append(target)
                    except Exception as error:
                        report.setdefault("restore_errors", []).append(
                            dict(target=target, error=error_text(error)))
                    write_json(path, report)
            report["passed"] = ("error" not in report and "restore_errors" not in report and
                                len(report["cases"]) == len(takes) and
                                all(row["audio"]["passed"] for row in report["cases"]))
    except Exception as error:
        report["error"] = error_text(error)
    finally:
        try:
            if reaper is not None:
                reaper.close()
        finally:
            write_json(path, report)
    return 0 if report["passed"] else 1


def run_wavetable(arguments):
    common = {"filter.synthesis.lowpass.type": "LADDER24", "filter.synthesis.lowpass.drive": 1.0}
    coupled = {**common, **WAVETABLE_COUPLED}
    catalog = parameter_catalog(engines=("wavetable",))
    uncoupled = {**common, **{name: catalog[name][1]["defaults"]["wavetable.neutral"]
                              for name in WAVETABLE_COUPLED}}
    pairs = (arguments.wavetable_pair,) if arguments.wavetable_pair else WAVETABLE_ENGINE_PAIRS
    reference = arguments.wavetable == "reference"
    label, settings = ("uncoupled", uncoupled) if reference else ("coupled", coupled)
    cases = []
    if not reference and not arguments.wavetable_pair:
        cases = [(f"banks-{edits}", "wavetable-sub", uncoupled) for edits in ("steady", "single", "both")]
    cases.extend((f"{engines}-{label}-both", engines, settings) for engines in pairs)
    if not reference and not arguments.wavetable_pair:
        cases.extend((f"wavetable-sub-warp-{mode.lower()}-both", "wavetable-sub",
                      {**coupled, "engine.wt.osc1.warp_mode": mode, "engine.wt.osc2.warp_mode": mode})
                     for mode in WAVETABLE_WARP_MODES)
    return _run_dual_workloads(arguments, "wavetable", cases)


def run_fm(arguments):
    """Record and measure feed-forward and cyclic algorithms paired with SUB."""
    return _run_dual_workloads(arguments, "fm", [
        (name, "fm-sub", {"engine.fm.algorithm": name}) for name in FM_QUALIFICATION_ALGORITHMS])


FM_SINE_OPERATORS = {f"engine.fm.op{operator}.waveform": "sine" for operator in range(1, 5)}
FM_WT_OPERATORS = {f"engine.fm.op{operator}.waveform": "wt" for operator in range(1, 5)}
WAVEFORM_BASELINE_ALGORITHM = "dual_mutual"


def run_waveform_baseline(arguments):
    """Measure the shared-waveform baseline matrix on the Timing image through stereo USB capture.

    Dual SUB runs through LINEAR and direct USB notes; four-operator sine FM and four-operator WT FM run
    with SUB."""
    return _run_dual_workloads(arguments, "waveform-baseline", [
        ("sub-linear", "sub-sub", {}),
        ("sub-direct", "sub-sub", {}, {"case": "direct-usb"}),
        ("fm-sine-sub", "fm-sub",
         {"engine.fm.algorithm": WAVEFORM_BASELINE_ALGORITHM, **FM_SINE_OPERATORS}),
        ("fm-wt-sub", "fm-sub",
         {"engine.fm.algorithm": WAVEFORM_BASELINE_ALGORITHM, **FM_WT_OPERATORS}),
    ])


DIRECT_SOURCES = {
    "engine.sub.osc.sub_level": 1.0, "engine.sub.osc.sub_shape": "SINE_1OCT",
    "engine.wt.sub.level": 1.0, "engine.wt.sub.shape": "SQUARE", "engine.wt.sub.octave": "OCT_MINUS_1",
}
DIRECT_ROUTES = {"engine.sub.osc.sub_direct": "ON", "engine.wt.sub.direct": "ON"}


def run_direct(arguments):
    """Measure the Direct routes at full sub level, each with Direct off and on: coupled Wavetable+SUB
    and the two heaviest FM algorithms paired with SUB."""
    common = {"filter.synthesis.lowpass.type": "LADDER24", "filter.synthesis.lowpass.drive": 1.0}
    off = {name: "OFF" for name in DIRECT_ROUTES}
    cases = []
    for label, engines, values in (
            ("wavetable-sub", "wavetable-sub", {**common, **WAVETABLE_COUPLED}),
            *((f"fm-sub-{name}", "fm-sub", {"engine.fm.algorithm": name})
              for name in FM_QUALIFICATION_ALGORITHMS[1:])):
        values = {**DIRECT_SOURCES, **values}
        cases.extend(((f"{label}-direct-off", engines, {**values, **off}),
                      (f"{label}-direct-on", engines, {**values, **DIRECT_ROUTES})))
    return _run_dual_workloads(arguments, "direct", cases)


def run_filters(arguments):
    return _run_dual_workloads(arguments, "filters", [
        *((label, "sub-sub", values) for label, values in FILTER_CASES),
        *((label, "acid-acid", values) for label, values in ACID_FILTER_CASES)])


def score_existing(arguments):
    source_path = arguments.score_existing.resolve()
    source = read_json(source_path)
    for row in source.get("cases", ()):
        audio = row.get("audio")
        if audio and not Path(audio["path"]).is_absolute():
            audio["path"] = str((source_path.parent / audio["path"]).resolve())
    arguments.output.mkdir(parents=True)
    report = {
        "passed": False,
        "mode": "score-existing",
        "source_report": str(source_path),
        "source_report_sha256": sha256_file(source_path),
        "scorer_sha256": sha256_file(ROOT / "tools/slate_tools/device/sequencer_audio.py"),
        "cases": [],
    }
    output = arguments.output / "sequencer-reaper.json"
    try:
        if source.get("mode") == "output-controls":
            report["scorer_sha256"] = sha256_file(Path(__file__))
            if tuple(row["engine_mix"] for row in source["cases"]) != tuple(map("-".join, OUTPUT_CONTROL_MIXES)):
                raise ValueError("output-control report does not cover the required engine mixes")
            for row in source["cases"]:
                audio = _output_capture_score(dict(path=Path(row["audio"]["path"])), row["windows"])
                if audio["sha256"] != row["audio"]["sha256"]:
                    raise ValueError("output-control WAV differs from the recorded capture")
                report["cases"].append({"engine_mix": row["engine_mix"], "audio": audio, "passed": audio["passed"]})
        elif source.get("mode") == "filter-gain":
            report["scorer_sha256"] = sha256_file(Path(filter_gain.__file__))
            report["resonance"] = source["resonance"]
            report["cases"], report["summary"] = filter_gain.rescore(source)
            write_filter_gain_matrix(arguments.output / FILTER_GAIN_MATRIX, report["cases"])
            print_filter_gain_summary(report["summary"])
        elif source.get("mode") in ("kick", "modulation", "filters", "wavetable", "direct", "wavetable-normal"):
            report["scorer_sha256"] = sha256_file(Path(__file__))
            for row in source["cases"]:
                audio = score_audio(Path(row["audio"]["path"]))
                if audio["sha256"] != row["audio"]["sha256"]:
                    raise ValueError("modulation WAV differs from the recorded capture")
                report["cases"].append({"label": row["label"], "audio": audio, "passed": audio["passed"]})
        elif source.get("mode") == "direct-pitch-shape":
            report["scorer_sha256"] = sha256_file(Path(__file__))
            for row in source["cases"]:
                report["cases"].append({"label": row["label"], **rescore_pitch_shape(row, source_path.parent)})
        elif source.get("mode") == "launch-timing":
            report["scorer_sha256"] = sha256_file(Path(__file__))
            for row in source["cases"]:
                audio_path = Path(row["audio"]["path"])
                audio = score_audio(audio_path, row["seconds"])
                if audio["sha256"] != row["audio"]["sha256"]:
                    raise ValueError("launch-timing WAV differs from the recorded capture")
                placement = score_launch(audio_path, row["launch"], row["placement"]["commit_seconds"], row["seconds"])
                report["cases"].append({"launch": row["launch"], "audio": audio, "placement": placement,
                                        "passed": audio["passed"] and placement["passed"]})
        elif source.get("mode") == "key-edits":
            report["scorer_sha256"] = sha256_file(Path(__file__))
            for row in source["cases"]:
                audio_path = Path(row["audio"]["path"])
                audio = score_audio(audio_path, row["seconds"])
                if audio["sha256"] != row["audio"]["sha256"]:
                    raise ValueError("KEY-edit WAV differs from the recorded capture")
                bar_shapes = key_edit_bars(row["case"], row["seconds"])
                bars = None if bar_shapes is None else score_key_bars(audio_path, bar_shapes)
                report["cases"].append({"case": row["case"], "audio": audio, "key_bars": bars,
                                        "passed": audio["passed"] and (bars is None or bars["passed"])})
        else:
            scores = rescore_report(source)
            for source_row, score in zip(source["cases"], scores):
                report["cases"].append({"take": source_row["take"], "score": score,
                                        "passed": score["passed"]})
        report["passed"] = (bool(report["cases"]) and all(row["passed"] for row in report["cases"]) and
                            report.get("pitch_shape", {"passed": True})["passed"] and
                            report.get("summary", {"passed": True})["passed"])
    except Exception as error:
        report["error"] = error_text(error)
    write_json(output, report)
    return 0 if report["passed"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--preflight", action="store_true")
    mode.add_argument("--direct-pitch-shape", action="store_true",
                      help="record held direct USB notes unshaped and pitch-shaped on the Timing image")
    mode.add_argument("--key-edits", action="store_true",
                      help="record sequencer playback while KEY edits arrive, profiling each window through USB capture")
    mode.add_argument("--launch-timing", action="store_true",
                      help="record a running ACID Pattern replaced under each Launch mode and place its first new note")
    parser.add_argument("--launch-clock", choices=LAUNCH_CLOCKS, default="internal",
                        help="with --launch-timing: internal clock runs every mode; usb runs Next Bar on a jittered "
                             "external clock after START and SPP")
    mode.add_argument("--phase-lock", action="store_true",
                      help="record Euclid and sequencer lane pairs while Euclid parameters are edited and restored, "
                           "scoring every onset against the transport grid and loop conditions")
    mode.add_argument("--capture-latency", action="store_true",
                      help="Slate Capture latency and stability across fresh REAPER sessions")
    mode.add_argument("--capture-release", action="store_true",
                      help="Slate Capture frees the input while REAPER audio is stopped, on the running image")
    mode.add_argument("--midi-out", action="store_true",
                      help="Generated MIDI on DIN and USB under internal, USB and DIN clock, with REAPER audio")
    mode.add_argument("--integration", action="store_true",
                      help="run the fixed 112-take integration matrix")
    mode.add_argument("--output-controls", action="store_true",
                      help="score live MIX, SPLIT and Mute through stereo USB capture")
    mode.add_argument("--filters", action="store_true",
                      help="record and measure each low-pass character type on dual SUB")
    mode.add_argument("--filter-gain", action="store_true",
                      help="record the filter matrix takes of --filter-window through stereo USB capture")
    parser.add_argument("--filter-window", type=Path,
                        help="with --filter-gain: JSON {takes: [...]} written by qualify_filter_matrix.py")
    mode.add_argument("--wavetable-normal", action="store_true",
                      help="recall a Wavetable Program over public MIDI and record Normal playback")
    mode.add_argument("--wavetable", nargs="?", const="expansion", choices=("expansion", "reference"),
                      help="measure the expansion or the same opposed bank edits with neutral oscillator controls")
    parser.add_argument("--wavetable-pair", choices=WAVETABLE_ENGINE_PAIRS,
                        help="measure a single opposed-bank engine assignment for --wavetable")
    mode.add_argument("--fm", action="store_true",
                      help="record and measure FM qualification algorithms paired with SUB through stereo USB capture")
    mode.add_argument("--waveform-baseline", action="store_true",
                      help="measure dual SUB (LINEAR and direct), and four-operator sine FM through stereo USB capture")
    mode.add_argument("--kick", action="store_true",
                      help="record Click and Direct variants of each candidate Kick pairing")
    mode.add_argument("--morph-modulation", action="store_true",
                      help="LFO1 to MORPH on every engine against static A and B captures")
    mode.add_argument("--modulation", action="store_true",
                      help="measure and record combined modulation workloads through stereo USB capture")
    mode.add_argument("--direct", action="store_true",
                      help="measure coupled Wavetable+SUB and FM+SUB with the Direct routes on through stereo USB capture")
    mode.add_argument("--case", choices=SEMANTIC_CASES,
                      help="run every repeated take for one semantic case")
    mode.add_argument("--take", metavar="LABEL",
                      help="run one default-plan take by label")
    mode.add_argument("--score-existing", type=Path, metavar="REPORT",
                      help="score retained WAVs without device or REAPER access")
    parser.add_argument("--dfu-exit", type=Path,
                        help="reuse one current Timing exit session instead of reflashing")
    parser.add_argument("--detail", action="store_true",
                        help="record the per-operation producer scopes of each measured window")
    parser.add_argument("--only", nargs="+", metavar="LABEL",
                        help="measure only the named cases of --wavetable, --fm, --direct, --modulation, "
                             "--filters or --waveform-baseline")
    parser.add_argument("--hot-path", choices=("dsp", "runtime"),
                        help="attribute filter or Wavetable capture cost with the selected Timing probes")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--seconds", type=float,
                        help="measured window per case; the default and maximum keep the run within "
                             f"{LIVE_RUN_LIMIT_SECONDS} s")
    parser.add_argument("--usb-port", default=APPLICATION_PORT)
    add_din_port_argument(parser)
    add_reaper_arguments(parser)
    arguments = parser.parse_args()
    if arguments.wavetable_pair and not arguments.wavetable:
        parser.error("--wavetable-pair requires --wavetable")
    if arguments.only and not (arguments.phase_lock or arguments.wavetable or arguments.fm or arguments.direct or arguments.modulation
                               or arguments.filters or arguments.kick or arguments.morph_modulation
                               or arguments.waveform_baseline):
        parser.error("--only applies only to --phase-lock, --wavetable, --fm, --direct, --modulation, --morph-modulation, "
                     "--filters, --kick and --waveform-baseline")
    if arguments.filter_gain and arguments.filter_window is None:
        parser.error("--filter-gain requires --filter-window")
    if arguments.filter_window is not None and not arguments.filter_gain:
        parser.error("--filter-window applies only to --filter-gain")
    if arguments.preflight:
        result = preflight(arguments)
        print(result)
        raise SystemExit(0 if result["passed"] else 1)
    if arguments.output is None:
        parser.error("qualification requires --output")
    if arguments.score_existing is not None:
        if arguments.dfu_exit is not None:
            parser.error("--score-existing does not use --dfu-exit")
        raise SystemExit(score_existing(arguments))
    if arguments.dfu_exit is not None:
        rom_entry.reboot(arguments.usb_port)
    if arguments.direct_pitch_shape:
        raise SystemExit(run_direct_pitch_shape(arguments))
    if arguments.key_edits:
        raise SystemExit(run_key_edits(arguments))
    if arguments.launch_timing:
        raise SystemExit(run_launch_timing(arguments))
    if arguments.phase_lock:
        raise SystemExit(run_phase_lock(arguments))
    if arguments.integration:
        raise SystemExit(run_integration(arguments))
    if arguments.midi_out:
        raise SystemExit(run_midi_out(arguments))
    if arguments.capture_latency:
        raise SystemExit(run_capture_latency(arguments))
    if arguments.capture_release:
        raise SystemExit(run_capture_release(arguments))
    if arguments.output_controls:
        raise SystemExit(run_output_controls(arguments))
    if arguments.kick:
        raise SystemExit(run_kick(arguments))
    if arguments.morph_modulation:
        raise SystemExit(run_morph_modulation(arguments))
    if arguments.modulation:
        raise SystemExit(run_modulation(arguments))
    if arguments.wavetable_normal:
        if arguments.dfu_exit is None:
            parser.error("--wavetable-normal requires the guarded Normal --dfu-exit receipt")
        raise SystemExit(run_wavetable_normal(arguments))
    if arguments.wavetable:
        raise SystemExit(run_wavetable(arguments))
    if arguments.filters:
        raise SystemExit(run_filters(arguments))
    if arguments.filter_gain:
        raise SystemExit(run_filter_gain(arguments))
    if arguments.fm:
        raise SystemExit(run_fm(arguments))
    if arguments.direct:
        raise SystemExit(run_direct(arguments))
    if arguments.waveform_baseline:
        raise SystemExit(run_waveform_baseline(arguments))
    raise SystemExit(run_semantic(arguments))


if __name__ == "__main__":
    main()
