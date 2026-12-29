# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Host checks for bounded stack watermarking and conservative usage reporting."""

from slate_tools.build import toolchain
from slate_tools.common.paths import HOST_TESTS



def run():
    from slate_tools.checks.host_tests import build_targets
    build_targets("stack_usage_test")
    executable = HOST_TESTS / ("stack_usage_test" + toolchain.host_executable_suffix())
    toolchain.run([executable])
    print("PASS stack watermark bounds: active guard untouched and reported usage monotonic")


if __name__ == "__main__":
    run()
