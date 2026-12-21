# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Decode persisted parameter lists and embedded sounds using the canonical field identities."""

from functools import cache
import struct

from slate_tools.common.preset_files import PROGRAM, local_limits
from slate_tools.generation import parameters
from slate_tools.images.preset_oracle import ENGINES, SELECTOR, Oracle, Record

FIELD = struct.Struct("<HBB")
COUNT = struct.Struct("<H")
LINEAR_STEP = struct.Struct("<BbB")
_SCALAR_CODECS = local_limits()["scalar_codecs"]
CODECS = {
    "float32": (_SCALAR_CODECS["float32"], struct.Struct("<f")),
    "int32": (_SCALAR_CODECS["int32"], struct.Struct("<i")),
    "enum_token": (_SCALAR_CODECS["enum_token"], None),
    "asset_ref": (_SCALAR_CODECS["asset_ref"], struct.Struct("<B")),
}


@cache
def catalog():
    return Oracle(*parameters.inputs())


@cache
def _identities():
    return {identity: name for name, identity in catalog().ids.items()}


@cache
def _sound_names(engine):
    return set(catalog().sound(Record(PROGRAM, (engine,)), 0))


def choice_label(name, token):
    for choice in catalog().fields[name]["choices"]:
        if choice["name"] == token:
            return choice["label"]
    raise ValueError(f"Unknown choice for {name}")


@cache
def _bounds(name):
    field = catalog().fields[name]
    limits = field["native"]["min"], field["native"]["max"]
    if field["persistence"]["codec"] == "float32":
        return struct.unpack("<ff", struct.pack("<ff", *limits))
    return limits


def bounded(name, value):
    low, high = _bounds(name)
    if not low <= value <= high:
        raise ValueError(f"Out of range: {name}")
    return value


def _field(payload, position):
    identity, tag, size = FIELD.unpack_from(payload, position)
    position += FIELD.size
    name = _identities()[identity]
    codec = catalog().fields[name]["persistence"]["codec"]
    expected, layout = CODECS[codec]
    data = payload[position:position + size]
    if tag != expected or len(data) != size:
        raise ValueError(f"Invalid field: {name}")
    if layout is None:
        value = data.decode("ascii")
        choice_label(name, value)
    else:
        value, = layout.unpack(data)
        bounded(name, value)
    return name, value, position + size


def scalar_list(payload, position):
    count, = COUNT.unpack_from(payload, position)
    position += COUNT.size
    values = {}
    for _ in range(count):
        name, value, position = _field(payload, position)
        if name in values:
            raise ValueError(f"Duplicate field: {name}")
        values[name] = value
    return values, position


def sound(payload, position):
    selector, engine, position = _field(payload, position)
    if selector != SELECTOR or engine not in ENGINES:
        raise ValueError("Invalid engine selector")
    values, end = scalar_list(payload, position)
    if end != len(payload) or values.keys() != _sound_names(engine):
        raise ValueError("Invalid sound fields")
    return engine, values
