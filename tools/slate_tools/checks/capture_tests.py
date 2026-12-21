# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Build Slate Capture and run its buffer test."""

import os
import shutil

from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT


def run():
    cmake = toolchain.tool("SLATE_CMAKE")
    directory = "build/slate-capture"
    shutil.rmtree(ROOT / "distr" / "Slate Capture.vst3", ignore_errors=True)
    if os.name == "nt":
        toolchain.run([cmake, "-S", "tools/slate_capture", "-B", directory, "-A", "x64", "-DBUILD_TESTING=ON"])
        toolchain.run([cmake, "--build", directory, "--config", "Release", "--target",
                       "slate_capture", "slate_capture_buffer_test"])
        toolchain.run([str(ROOT / directory / "bin" / "Release" / "slate_capture_buffer_test.exe")])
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
