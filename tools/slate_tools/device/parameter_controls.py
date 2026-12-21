# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Resolve generated parameter identities for R5 tools."""
import re
import struct
import time

from slate_tools.common.paths import ROOT
from slate_tools.device import diagnostic_protocol as protocol
from slate_tools.generation.parameters import inputs
from slate_tools.generation.parameter_validation import parameter_law, symbol


def scalar_bits(record, value):
    if record['type'] == 'enum' and isinstance(value, str):
        names = [choice['name'] for choice in record['choices']]
        if value not in names:
            raise ValueError(f"{record['name']}: unknown choice {value!r}; choices {names}")
        value = names.index(value)
    return int.from_bytes(struct.pack('<f' if record['type'] == 'continuous' else '<i', value), 'little')


def scalar_value(record, bits):
    """Decode a readback word to its native number or enum choice name."""
    value, = struct.unpack('<f' if record['type'] == 'continuous' else '<i', bits.to_bytes(4, 'little'))
    return record['choices'][value]['name'] if record['type'] == 'enum' else value


PARAMETER_TIMEOUT_SECONDS = 5
PARAMETER_POLL_SECONDS = 0.002


def set_value(capture, catalog, name, value, *, timbre=0):
    """Write one parameter through the diagnostic protocol and wait for its readback."""
    parameter, record = catalog[name]
    bits = scalar_bits(record, value)
    deadline = time.monotonic() + PARAMETER_TIMEOUT_SECONDS
    written = False
    while time.monotonic() < deadline:
        if not written:
            reply = capture.read(protocol.PARAMETER_WRITE, timbre=timbre, parameter=parameter, value_bits=bits)
            result = protocol.FORMAT['parameter']['results'][reply['result']]
            if result == 'invalid':
                raise RuntimeError('parameter rejected: ' + name)
            written = result == 'success'
        if written:
            reply = capture.read(protocol.PARAMETER_READ, timbre=timbre, parameter=parameter)
            if reply['result'] == 0 and reply['value_bits'] == bits:
                return
        time.sleep(PARAMETER_POLL_SECONDS)
    raise TimeoutError('parameter publication was not observed: ' + name)


def parameter_catalog(*, include_system=False, engines=('sub',)):
    definition, _ = inputs()
    header = (ROOT / 'firmware/generated/parameters/parameters.h').read_text(encoding='utf-8')
    records = {}
    for record in definition['parameters']:
        if record['owner'] == 'timbre':
            if not any(engine in record['engines'] for engine in engines):
                continue
        elif not include_system:
            continue
        match = re.search(r'^#define SLATE_PARAMETER_' + symbol(record['name']) + r' (\d+)u$', header, re.M)
        if match is None:
            raise ValueError('generated parameter ID unavailable: ' + record['name'])
        records[record['name']] = (int(match[1]), {**record, 'law': parameter_law(definition, record)})
    return records
