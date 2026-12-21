# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Host checks of production audio publication, encoding and cycle arithmetic."""
from pathlib import Path

from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT


def _reject_invalid_engine_declarations(directory: Path) -> None:
    profile = toolchain.compiler_profile("host")
    includes = ["-I" + str(ROOT / path) for path in (
        "firmware/common", "firmware/core", "firmware/engines", "firmware/generated/parameters",
        "firmware/generated/common", "firmware/generated/midi", "firmware/generated/wavetables", "firmware/generated/dsp", "firmware/platform", "firmware/application",
        "firmware/generated/boot", "firmware/generated/diagnostics", "tests/host")]
    compiler = [toolchain.tool("SLATE_HOST_CXX"), *profile["cxxFlags"],
                *toolchain.load_lock()["commonCompileFlags"], *includes]
    source = ROOT / "tests/host/synthesis_kernel.cpp"
    cases = {
        "SLATE_TEST_INVALID_ALIGNMENT": "engine state alignment exceeds the kernel limit",
        "SLATE_TEST_MISSING_RENDER": "invalid closed engine declaration",
        "SLATE_TEST_INVALID_LAYOUT": "invalid closed engine declaration",
    }
    for definition, diagnostic in cases.items():
        try:
            toolchain.run([*compiler, f"-D{definition}=1", "-c", source,
                           "-o", directory / (definition + toolchain.object_suffix("host"))],
                          capture=True)
        except RuntimeError as error:
            if diagnostic in str(error):
                continue
            raise AssertionError(f"{definition} failed for an unexpected reason: {error}") from error
        raise AssertionError(f"invalid engine declaration compiled: {definition}")


def run():
    from slate_tools.checks.host_tests import build_targets
    build_targets("slate_host_tests")
    directory = ROOT / "build/host-tests"
    normal = (directory / 'sub-runtime-normal.bin').read_bytes()
    timing = (directory / 'sub-runtime-timing.bin').read_bytes()
    assert normal and normal == timing, 'normal/timing production SUB samples differ'
    print(f'PASS production SUB profile parity: {len(normal)} bytes of identical musical DAC samples')
    _reject_invalid_engine_declarations(directory)
    diagnostic_executable = directory / ("diagnostic_midi" + toolchain.host_executable_suffix())
    from slate_tools.device import diagnostic_protocol
    from slate_tools.device import profile_snapshot
    from slate_tools.checks import profile_tests
    replies = [bytes.fromhex(line) for line in toolchain.run([diagnostic_executable], capture=True).splitlines()]
    diagnostic_vectors = 6
    assert len(replies) == diagnostic_vectors + profile_snapshot.CONSTANTS['page_count'], "snapshot and profile wire vectors required"
    for reply in replies[:2]:
        decoded = diagnostic_protocol.reply(reply, 1)
        assert decoded["usb_accepted"] == 0xFEDCBA98 and decoded["producer_maximum_cycles"] == 2000
    for reply in replies[2:4]:
        decoded = diagnostic_protocol.reply(reply, 1)
        assert decoded["version"] == diagnostic_protocol.SNAPSHOT_VERSION and decoded["timing_available"] == 1
        assert decoded["block_budget_cycles"] == 127904
        assert decoded["producer_maximum_cycles"] == 2000
        assert decoded["block_prepare_maximum_cycles"] == 101
        assert decoded["event_collection_maximum_cycles"] == 202
        assert decoded["event_render_maximum_cycles"] == 303
        assert decoded["output_conversion_maximum_cycles"] == 404
        assert decoded["clipped_samples"] == 27
        assert decoded["non_finite_samples"] == 3 and decoded["conversion_saturations"] == 2
        assert decoded['filter_state_resets'] == 0
        assert decoded["next_pause_transaction"] == 0
    after_pause = diagnostic_protocol.reply(replies[4], 2)
    assert after_pause["version"] == diagnostic_protocol.SNAPSHOT_VERSION and after_pause["next_pause_transaction"] == 3
    workload = diagnostic_protocol.reply(replies[5], 3)
    assert workload == {
        "version": diagnostic_protocol.SNAPSHOT_VERSION,
        "requested_selector": diagnostic_protocol.FORMAT["operations"]["workload_full_open"],
        "staged_timbre_mask": 3,
        "exact_active_values_match_mask": 3,
        "receive_channel_match_mask": 3,
        "failure_code": 0,
        "generation_a_low": 0x9ABCDEF0,
        "generation_a_high": 0x12345678,
        "generation_b_low": 0x76543210,
        "generation_b_high": 0xFEDCBA98,
    }
    profile_tests.run([diagnostic_protocol.reply(reply, 1) for reply in replies[diagnostic_vectors:]])
    for reply in (replies[0], replies[2]):
        for index in range(len(reply)):
            bad = bytearray(reply)
            bad[index] ^= 1
            try:
                diagnostic_protocol.reply(bad, 1)
            except ValueError:
                pass
            else:
                raise AssertionError("corrupted diagnostic reply accepted")
    from slate_tools.checks import sub_workload_tests
    sub_workload_tests.run()
    print("PASS peripherals: DAC wire/reload order, foreground refill/pause recovery, USART IRQ/errors, panel mapping/ABI/bounce, display addressing/resynchronization")
    print("PASS MIDI: ABI, running status/realtime, USB validation, ordinary rejection, protected reserve and source recovery")
    print("PASS audio: full/wrap/publication, concurrent ordering, encoding, producer recovery and cycle arithmetic")
