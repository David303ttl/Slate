# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Retain existing foreground-slice attribution around live control operations."""
from contextlib import contextmanager

from slate_tools.device import diagnostic_protocol as protocol, profile_snapshot, profile_report
from slate_tools.device import diagnostic_snapshot as health
from slate_tools.device.runtime_campaign import arm_window, release_stale_window, wait_profile_state


@contextmanager
def foreground_window(capture, workload, reports):
    if reports is None:
        yield
        return
    before = capture.read()
    phase_before = capture.read(protocol.PHASE_SNAPSHOT)
    status = release_stale_window(capture)
    epoch = arm_window(capture, status, profile_snapshot.PROFILE['groups']['foreground'])
    try:
        yield
    finally:
        capture.read(protocol.PROFILE_STOP, epoch=epoch)
        wait_profile_state(capture, epoch, profile_snapshot.FROZEN)
        after = capture.read()
        phase_after = capture.read(protocol.PHASE_SNAPSHOT)
        pages = [capture.read(protocol.PROFILE_PAGE, epoch=epoch, page=index)
                 for index in range(profile_snapshot.CONSTANTS['page_count'])]
        report = profile_report.make(profile_snapshot.assemble(pages), workload, before, after, {})
        report.update(pages=pages, stack=health.stack_window(phase_before, phase_after),
                      output_safety=health.output_safety_window(phase_before, phase_after))
        reports.append(report)
        print('foreground', workload,
              {row['name']: row['maximum_cycles'] for row in report['scopes']
               if row['unit'] == 'slice' and row['invocations']},
              'overruns', after['foreground_overruns'] - before['foreground_overruns'], flush=True)
