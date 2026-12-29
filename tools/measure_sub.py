# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Run verified fixed SUB workloads on the connected R5 timing image."""
import sys
from pathlib import Path

if not sys.flags.isolated or not sys.flags.no_site:
    raise SystemExit('Run with the pinned Python: python -I -S tools/measure_sub.py')
sys.path.insert(0, str(Path(__file__).resolve().parent))

import argparse
import math
from measure_linear import PerformanceControls
from slate_tools.device.runtime_campaign import Capture
from slate_tools.device.midi_transport import APPLICATION_PORT, add_din_port_argument
from slate_tools.device.windows_midi import MidiPort
from slate_tools.device.sub_workload_campaign import CASES, MAXIMUM_SECONDS, run

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--midi-port', default=APPLICATION_PORT)
    add_din_port_argument(parser)
    parser.add_argument('--seconds', type=float,
                        help='Short intermediate comparison; never full-duration qualification')
    parser.add_argument('--cases', nargs='+', choices=CASES)
    parser.add_argument('--hot-path', choices=('dsp', 'runtime'),
                        help='Add the selected Timing-only probes to the short comparison')
    arguments = parser.parse_args()
    if arguments.seconds is not None and (
            not math.isfinite(arguments.seconds) or not 0 < arguments.seconds <= MAXIMUM_SECONDS):
        parser.error('--seconds must be positive, finite and at most ' + str(MAXIMUM_SECONDS))
    if arguments.hot_path and arguments.seconds is None:
        parser.error('--hot-path requires --seconds')
    with MidiPort(arguments.midi_port, incoming=True) as incoming, MidiPort(arguments.midi_port) as outgoing:
        PerformanceControls(Capture(incoming, outgoing)).select_mix(('sub', 'sub'))
    raise SystemExit(run(arguments.midi_port, arguments.din_port, arguments.seconds, arguments.cases,
                         hot_path=arguments.hot_path))
