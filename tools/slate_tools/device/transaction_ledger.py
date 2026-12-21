# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Public SysEx transaction IDs that keep increasing across tool runs until the device restarts.

The device keeps a per-port mutation high-water mark for the life of a source session, so a new tool
process must continue above its predecessor. Each port records a reserved ceiling ahead of use; a device
restart (flash handoff, reboot, ROM DFU reset) clears the records.
"""

import json
import os
from pathlib import Path

LEDGER = Path(os.environ.get('LOCALAPPDATA', Path.home())) / 'Slate' / 'sessions' / 'public_sysex_ids.json'
RESERVE = 64
# A ledger above this value restarts at zero: the device is assumed to have restarted since.
RESTART_ABOVE = 0x2000
_used = {}
_ceilings = {}


def _load():
    try:
        data = json.loads(LEDGER.read_text())
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def _store(records):
    LEDGER.parent.mkdir(parents=True, exist_ok=True)
    temporary = LEDGER.with_suffix('.tmp')
    temporary.write_text(json.dumps(records, sort_keys=True))
    os.replace(temporary, LEDGER)


def next_id(port):
    """Return the next transaction ID for `port`, shared by every client in this process."""
    if port not in _used:
        start = _load().get(port, 0)
        _used[port] = start if isinstance(start, int) and 0 <= start <= RESTART_ABOVE else 0
        _ceilings[port] = _used[port]
    _used[port] += 1
    if _used[port] > _ceilings[port]:
        _ceilings[port] = _used[port] + RESERVE
        records = _load()
        records[port] = _ceilings[port]
        _store(records)
    return _used[port]


def forget():
    """Drop every record after the device restarts and begins fresh source sessions."""
    _used.clear()
    _ceilings.clear()
    try:
        LEDGER.unlink()
    except FileNotFoundError:
        pass
