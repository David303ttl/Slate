# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Build Slate Capture and run its buffer and driver tests."""

import os
import shutil

from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT
from slate_tools.device.verification import PLUGIN_BUNDLES
from slate_tools.images.sanitization import require_clean_bundle


def run():
    cmake = toolchain.tool("SLATE_CMAKE")
    directory = "build/slate-capture"
    bundle = ROOT / PLUGIN_BUNDLES["capture"]
    shutil.rmtree(bundle, ignore_errors=True)
    if os.name == "nt":
        toolchain.run([cmake, "-S", "tools/slate_capture", "-B", directory, "-A", "x64", "-DBUILD_TESTING=ON"])
        toolchain.run([cmake, "--build", directory, "--config", "Release", "--target",
                       "slate_capture", "slate_capture_buffer_test", "slate_capture_driver_test",
                       "slate_capture_input_probe"])
        for test in ("slate_capture_buffer_test", "slate_capture_driver_test"):
            toolchain.run([str(ROOT / directory / "bin" / "Release" / f"{test}.exe")])
    else:
        toolchain.run([
            cmake, "-S", "tools/slate_capture", "-B", directory,
            "-G", "Ninja",
            f"-DCMAKE_MAKE_PROGRAM={toolchain.tool('SLATE_NINJA')}",
            f"-DCMAKE_C_COMPILER={toolchain.tool('SLATE_HOST_CC')}",
            f"-DCMAKE_CXX_COMPILER={toolchain.tool('SLATE_HOST_CXX')}",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DBUILD_TESTING=ON",
        ])
        toolchain.run([cmake, "--build", directory, "--target", "slate_capture", "slate_capture_buffer_test"])
        toolchain.run([str(ROOT / directory / "bin" / "Release" / "slate_capture_buffer_test")])
    require_clean_bundle(bundle)
