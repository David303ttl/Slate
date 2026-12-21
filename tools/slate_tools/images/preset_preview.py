# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Read-only musical summaries of local Program and Pattern payloads."""

from dataclasses import dataclass
from pathlib import PurePosixPath
import struct

from slate_tools.common.preset_files import (
    PROGRAM, PROJECT, local_limits, name_bytes, pattern_kinds, unpack_acid_pitch, unpack_step_code,
)
from slate_tools.generation.preset_bindings import ACID_METADATA_BYTES, EUCLIDEAN_RHYTHM
from slate_tools.images.preset_oracle import FM_OPERATOR_COUNT, SELECTOR, bank_lanes
from slate_tools.images.preset_reader import LINEAR_STEP, bounded, catalog, choice_label, scalar_list, sound
from slate_tools.images.wavetable_bank import bank_file

PITCH_NAMES = ("C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B")
REFERENCE_OCTAVE = 3


@dataclass(frozen=True)
class Step:
    label: str
    mark: str = ""

    @property
    def hit(self):
        return self not in (REST, TIE)


REST = Step("·")
TIE = Step("Tie")
PULSE = Step("●")


@dataclass(frozen=True)
class Envelope:
    name: str
    attack: float
    decay: float
    sustain: float
    release: float


@dataclass(frozen=True)
class Preview:
    summary: str
    detail: str = ""
    steps: tuple[Step, ...] = ()
    legend: str = ""
    envelopes: tuple[Envelope, ...] = ()


def _choice(name, index):
    return catalog().fields[name]["choices"][index]


def _condition_mark(name, code):
    """The COND label of a step, empty for the always-on 1:1."""
    if code >= len(catalog().fields[name]["choices"]):
        raise ValueError(f"Invalid COND for {name}")
    return _choice(name, code)["label"] if code else ""


def _acid(data):
    capacity = catalog().fields["acid.length"]["native"]["max"]
    if len(data) != 2 * capacity + ACID_METADATA_BYTES:
        raise ValueError("Invalid ACID size")
    length, meter, grid = data[-ACID_METADATA_BYTES:]
    bounded("acid.length", length)
    pitches = []
    for packed in data[:capacity]:
        raw_note, raw_octave, accent, slide = unpack_acid_pitch(packed)
        note = bounded("acid.pitch_note", raw_note)
        octave = _choice("acid.pitch_octave", raw_octave)
        extra, pitch = divmod(note, len(PITCH_NAMES))
        label = f"{PITCH_NAMES[pitch]}{REFERENCE_OCTAVE + int(octave['label']) + extra}"
        mark = ("A" if accent else "") + ("↗" if slide else "")
        pitches.append(Step(label, mark))
    timing = [(_choice("acid.time_kind", kind_code)["name"],
               _condition_mark("acid.time_condition", condition_code))
              for kind_code, condition_code in (unpack_step_code(code) for code in data[capacity:2 * capacity])]
    notes = iter(pitches)
    steps = []
    for event, condition in timing[:length]:
        if event != "note":
            steps.append({"rest": REST, "tie": TIE}[event])
            continue
        pitch = next(notes)
        steps.append(Step(pitch.label, " ".join(filter(None, (pitch.mark, condition)))))
    steps = tuple(steps)
    detail = f"{_choice('acid.meter', meter)['label']}  ·  {_choice('acid.grid', grid)['label']}"
    return _melody(steps, detail, "C3 reference     A  Accent     ↗  Slide out     ·  Rest")


def _linear(data):
    length = bounded("linear.length", data[0])
    if not length or len(data) != 1 + length * LINEAR_STEP.size:
        raise ValueError("Invalid LINEAR size")
    steps = []
    for code, offset, velocity in LINEAR_STEP.iter_unpack(data[1:]):
        kind_code, condition_code = unpack_step_code(code)
        kind = _choice("linear.step_kind", kind_code)["name"]
        condition = _condition_mark("linear.step_condition", condition_code)
        bounded("linear.step_offset", offset)
        bounded("linear.step_velocity", velocity)
        steps.append({"note": Step(f"{offset:+d}" if offset else "0", " ".join(filter(None, (str(velocity), condition)))),
                      "rest": REST, "tie": TIE}[kind])
    return _melody(tuple(steps), "", "Semitones from root     Velocity below     ·  Rest")


def _summary(hits, noun, count):
    return f"{hits} {noun}{'s' if hits != 1 else ''} / {count} step{'s' if count != 1 else ''}"


def _melody(steps, detail, legend):
    notes = sum(step.hit for step in steps)
    return Preview(_summary(notes, "note", len(steps)), detail, steps, legend)


def _euclidean(data):
    fields, end = scalar_list(data, 0)
    cells = data[end:]
    limits = local_limits()
    if len(cells) != limits["euclidean_cell_count"] * limits["euclidean_cell_bytes"] or fields.keys() != set(EUCLIDEAN_RHYTHM):
        raise ValueError("Invalid rhythm fields")
    count, pulses = fields["euclidean.steps"], fields["euclidean.pulses"]
    rotation, lock = fields["euclidean.rotation"], fields["euclidean.density_lock"]
    if pulses > count or rotation >= count or fields["euclidean.reference_pulses"] > fields["euclidean.reference_steps"]:
        raise ValueError("Invalid rhythm")
    steps = [REST] * count
    for position in range(count):
        if (position * pulses) % count < pulses:
            index = (position + rotation) % count
            cell = index * limits["euclidean_cell_bytes"]
            steps[index] = Step(PULSE.label, _condition_mark("euclidean.step_condition", cells[cell]))
    rate = choice_label("euclidean.source_division", fields["euclidean.source_division"])
    detail = f"Rotation {rotation}  ·  {rate}  ·  Density lock {'on' if lock else 'off'}"
    return Preview(_summary(pulses, "pulse", count), detail,
                   tuple(steps), "●  Pulse     ·  Rest")


def _program(data):
    engine, values = sound(data, 0)

    def label(name):
        return choice_label(name, values[name])

    lanes = {part: f"{PurePosixPath(bank_file(values[bank])).stem} frame {values[frame]}"
             for part, bank, frame in bank_lanes(engine, values)}
    if engine == "sub":
        sources = [name.title() for name in ("saw", "pulse", "sub", "noise")
                   if values[f"engine.sub.osc.{name}_level"]]
        oscillators = label("engine.sub.osc.register") + "  " + (" + ".join(sources) or "Oscillators off")
    elif engine == "acid":
        oscillators = label("engine.acid.osc.waveform")
    elif engine == "wavetable":
        oscillators = "    ".join(f"{part}  {bank}" for part, bank in lanes.items())
    elif engine == "kick":
        oscillators = "    ".join(f"{part}  {label('engine.kick.' + field)}" for part, field in
                                  (("Body", "body.wave"), ("Punch", "punch.wave"), ("Click", "click.beater")))
    else:
        operators = []
        for index in range(1, FM_OPERATOR_COUNT + 1):
            part = f"OP{index}"
            wave = lanes.get(part) or label(f"engine.fm.op{index}.waveform")
            operators.append(f"{part}  {wave}")
        oscillators = label("engine.fm.algorithm") + "    " + "    ".join(operators)
    envelopes = []
    for env, title in (("amp", "Amp"), ("filter", "Filter"), ("mod1", "Mod 1"), ("mod2", "Mod 2")):
        prefix = f"env.{env}."
        if prefix + "attack.duration" in values:
            envelopes.append(Envelope(title, *(values[prefix + key] for key in
                                              ("attack.duration", "decay.duration", "sustain_ramp.target",
                                               "release.duration"))))
    summary = f"{choice_label(SELECTOR, engine)}  ·  {label('filter.synthesis.lowpass.type')}"
    return Preview(summary, oscillators, envelopes=tuple(envelopes))


_PATTERNS = {"acid_pattern": _acid, "linear_pattern": _linear, "euclidean_pattern": _euclidean}


def describe(kind, payload):
    """A missing preview never changes a slot's occupancy or its editable bytes."""
    if kind == PROJECT:
        return Preview("Project snapshot")
    try:
        decoder = _program if kind == PROGRAM else _PATTERNS[pattern_kinds()[kind]["key"]]
        offset = local_limits()['program_metadata_bytes'] if kind == PROGRAM else name_bytes(kind)
        return decoder(payload[offset:])
    except (IndexError, KeyError, ValueError, struct.error):
        return Preview("Preview unavailable", "The stored fields could not be decoded.")
