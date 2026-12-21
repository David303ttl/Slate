# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Production USB descriptors, EP0 requests and bounded register service checks."""
from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT


def run():
    from slate_tools.checks.host_tests import build_targets
    names = ("usb_control", "usb_device", "usb_host_port")
    build_targets(*names)
    directory = ROOT / "build/host-tests"
    for name in names:
        executable = directory / (name + toolchain.host_executable_suffix())
        toolchain.run([executable])
    print("PASS USB: MIDI/UAC1 descriptors, mode reconnect, MIDI delivery, PCM16 packets and endpoint recovery")
