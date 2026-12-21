# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Host checks for production runtime status and timing presentation."""

from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT
from slate_tools.device import diagnostic_snapshot as snapshot

def run():
    from slate_tools.checks.host_tests import build_targets
    build_targets("application_status_normal", "application_status_timing")
    directory = ROOT / "build/host-tests"
    for timing, name in ((False, "application_status_normal"), (True, "application_status_timing")):
        executable = directory / (name + toolchain.host_executable_suffix())
        output = toolchain.run([executable], capture=True)
        if timing:
            words = [int(output[start:start + 8], 16) for start in range(0, len(output), 8)]
            before = snapshot.decode(snapshot.WIRE.pack(*words))
            assert before["dac_current_cycles"] == 123 and before["usb_generation"] == 9
            assert before["timbre_a_state_word"] != 0 and before["timbre_a_event_word"] != 0
            assert before["timbre_b_state_word"] != 0 and before["timbre_b_event_word"] != 0
            after = dict(before, captured_us=100, dac_samples=11, producer_samples=11, foreground_samples=11, dac_sequence=11, producer_sequence=11, foreground_sequence=11)
            assert snapshot.nominal_window(before, after)["passed"]
            assert snapshot.nominal_window(before, after)["elapsed_us"] == 116
            assert not snapshot.nominal_window(before, before)["passed"]
            pristine = dict(before, **{field: 0 for field in
                (*snapshot.NOMINAL_ERRORS, *snapshot.TIMBRE_EVENT_FIELDS)})
            assert snapshot.pristine_snapshot(pristine)['passed']
            for field in snapshot.NOMINAL_ERRORS:
                assert not snapshot.pristine_snapshot(dict(pristine, **{field: 1}))['passed']
            for field in snapshot.TIMBRE_EVENT_FIELDS:
                assert snapshot.pristine_snapshot(dict(pristine, **{field: 1 << snapshot.INPUT_ERROR_BITS}))['passed']
                assert not snapshot.pristine_snapshot(dict(pristine, **{field: 1}))['passed']
                assert not snapshot.nominal_window(before, dict(after, **{field: before[field] ^ 1}))['passed']
            assert snapshot.service_cycle_ceiling(168000000) == 16800
            stack_start = dict(before, stack_high_water_bytes=4096)
            stack_end = dict(after, stack_high_water_bytes=8192)
            measured = snapshot.stack_window(stack_start, stack_end)
            assert measured["passed"] and measured["high_water_bytes"] == 8192
            assert measured["remaining_bytes"] == snapshot.APPLICATION_STACK_BYTES - 8192
            assert snapshot.stack_window(stack_start, stack_start)["passed"]
            for changes in ({"stack_high_water_bytes": 0},
                            {"stack_high_water_bytes": 4095},
                            {"stack_high_water_bytes": 8193},
                            {"stack_high_water_bytes": snapshot.APPLICATION_STACK_BYTES},
                            {"stack_high_water_bytes": snapshot.APPLICATION_STACK_BYTES + 1},
                            {"timing_available": 0}):
                assert not snapshot.stack_window(stack_start, dict(stack_end, **changes))["passed"]
            assert not snapshot.stack_window(dict(stack_start, stack_high_water_bytes=0), stack_end)["passed"]
            saturated = dict(before, **{scope + "_samples": snapshot.COUNTER_MASK for scope in snapshot.SCOPES})
            live = dict(after, **{scope + "_samples": snapshot.COUNTER_MASK for scope in snapshot.SCOPES})
            assert snapshot.nominal_window(saturated, live)["passed"]
            for scope in snapshot.SCOPES:
                stopped = dict(live, **{scope + "_sequence": saturated[scope + "_sequence"]})
                assert not snapshot.nominal_window(saturated, stopped)["passed"]
            wrapped = dict(saturated, **{scope + "_sequence": snapshot.COUNTER_MASK for scope in snapshot.SCOPES})
            advanced = dict(live, **{scope + "_sequence": 0 for scope in snapshot.SCOPES})
            assert snapshot.nominal_window(wrapped, advanced)["passed"]
            for field in snapshot.NOMINAL_ERRORS:
                failed = dict(after)
                failed[field] ^= 1
                assert not snapshot.nominal_window(before, failed)["passed"], field
            for bad in (b"", snapshot.WIRE.pack(snapshot.SNAPSHOT_VERSION + 1, *words[1:])):
                try:
                    snapshot.decode(bad)
                except ValueError:
                    pass
                else:
                    raise AssertionError("invalid snapshot accepted")
    print("PASS application status: aligned cycles and percentages, unavailable readings, overflow and diagnostic counters")
