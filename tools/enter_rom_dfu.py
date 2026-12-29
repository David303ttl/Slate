# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Stop a running Slate application and enter ROM DFU through the replay-protected public SysEx reset."""
import argparse
from datetime import datetime, timezone
from pathlib import Path
import sys
import uuid

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit('Run with the pinned Python: python -I -S tools/enter_rom_dfu.py')
sys.path.insert(0, str(Path(__file__).resolve().parent))

from slate_tools.common.files import write_json
from slate_tools.common.paths import HARDWARE_SESSIONS
from slate_tools.device.rom_entry import enter
from slate_tools.device.midi_transport import APPLICATION_PORT


def run(midi_port):
    identity = enter(midi_port)
    evidence = HARDWARE_SESSIONS / (datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ') +
                                         '-rom-entry-' + uuid.uuid4().hex)
    evidence.mkdir(parents=True, exist_ok=False)
    write_json(evidence / 'result.json', dict(success=True, task='enter-rom-dfu',
               midi_port=midi_port, device=identity, writes_flash=False))
    print('ROM DFU ready; exactly one compatible USB identity recorded. Evidence:', evidence)
    return 0


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--midi-port', default=APPLICATION_PORT)
    raise SystemExit(run(parser.parse_args().midi_port))
