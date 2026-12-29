# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Build Slate Editor and run its core, UI and host view tests."""

import os
import shutil

from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT
from slate_tools.device.verification import PLUGIN_BUNDLES
from slate_tools.images.sanitization import require_clean_bundle

WINDOWS_TESTS = ("slate_editor_core_test", "slate_editor_ui_test", "slate_editor_view_test")
LINUX_TESTS = ("slate_editor_core_test", "slate_editor_ui_test")


def run():
    cmake = toolchain.tool("SLATE_CMAKE")
    directory = "build/slate-editor"
    bundle = ROOT / PLUGIN_BUNDLES["editor"]
    shutil.rmtree(bundle, ignore_errors=True)
    if os.name == "nt":
        toolchain.run([cmake, "-S", "tools/slate_editor", "-B", directory, "-A", "x64", "-DBUILD_TESTING=ON"])
        toolchain.run([cmake, "--build", directory, "--config", "Release", "--target",
                       "slate_editor", "slate_editor_render", *WINDOWS_TESTS])
        for name in WINDOWS_TESTS:
            toolchain.run([str(ROOT / directory / "bin" / "Release" / f"{name}.exe")])
    else:
        toolchain.run([
            cmake, "-S", "tools/slate_editor", "-B", directory,
            "-G", "Ninja",
            f"-DCMAKE_MAKE_PROGRAM={toolchain.tool('SLATE_NINJA')}",
            f"-DCMAKE_C_COMPILER={toolchain.tool('SLATE_HOST_CC')}",
            f"-DCMAKE_CXX_COMPILER={toolchain.tool('SLATE_HOST_CXX')}",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DBUILD_TESTING=ON",
        ])
        toolchain.run([cmake, "--build", directory, "--target", "slate_editor", *LINUX_TESTS])
        for name in LINUX_TESTS:
            toolchain.run([str(ROOT / directory / "bin" / "Release" / name)])
    require_clean_bundle(bundle)
