# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Negative fixtures for source ownership and linked runtime policies."""

from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT
from pathlib import Path
import shutil
import subprocess
import sys

from slate_tools.build import production as p
from slate_tools.build import production_policy as policy
from slate_tools.checks import arm_fixture_support as fixtures
def run():
    directory = ROOT / "build/policy-tests"
    directory.mkdir(parents=True, exist_ok=True)
    checks = 0
    for source, rule in (
        ("float render(float x) { return x * 2.5f; }", "numeric literal"),
        ("float f() { return 0x1p2f; }", "numeric literal"),
        ("float f() { return 0x1.8p+2f; }", "numeric literal"),
        ("float f() { return .25e-1f; }", "numeric literal"),
        ("float f() { return.25f; }", "numeric literal"),
        ("float f() { return.25e+1f; }", "numeric literal"),
        ("auto f() { return 42_ticks; }", "unsupported numeric token"),
        ("constexpr auto duration = 42_ticks;", "unsupported numeric token"),
        ("#define DURATION 42_ticks", "unsupported numeric token"),
        ("enum Duration { delay = 42_ticks };", "unsupported numeric token"),
        ("float f() { return 1e+; }", "unsupported numeric token"),
        ("float f() { return 0x1.8; }", "unsupported numeric token"),
        ('const char* text = R"tag(before\\\nafter)tag";', "unsupported line splice"),
        ("unsigned f() { return 1'024u; }", "numeric literal"),
        ("unsigned f() { return 0xDEAD'BEEF; }", "numeric literal"),
        ("unsigned f() { return 0b10'10; }", "numeric literal"),
        ("unsigned f() { return 1'0; }", "numeric literal"),
        ("auto f() { return 1.0_ms; }", "unsupported numeric token"),
        ("auto f() { return 0x1p2_cycles; }", "unsupported numeric token"),
        ("constexpr int value = 1''2;", "unsupported numeric token"),
        ('const char* text = R"tag(unclosed";', "unterminated raw string"),
        ("#define SLATE_LAYOUT_FLASH_SIZE_BYTES 1", "duplicate generated authority"),
        ("#define SLATE_APPLICATION_COMMIT_VALUE 1", "duplicate generated authority"),
        ("#define SLATE_APPLICATION_DIGEST_OFFSET_BYTES 1", "duplicate generated authority"),
        ("static int counter = 0;", "hidden static"),
        ("void f() { RATE_HZ = 48000; }", "numeric literal"),
        ("RATE_HZ = 48000;", "numeric literal"),
        ("namespace { int counter; }", "hidden static"),
        ("namespace nested { namespace { int counter = 0; } }", "hidden static"),
        ("static int* cursor;", "hidden static"),
        ("static const int* cursor = nullptr;", "hidden static"),
        ("void f() { static int* cursor = nullptr; }", "hidden static"),
        ("int state = initialize();", "dynamic initialization"),
        ("constexpr int f() { return 42; }", "numeric literal"),
        ("constexpr unsigned table[2] = {compute(17), 42};", "numeric literal"),
        ("constexpr int size_bytes = 32; int f() { return 64; }", "numeric literal"),
        ("void f() { strdup(0); }", "allocation"),
        ("void f() { new State{}; }", "allocation"),
        ("void f() { new State[count]; }", "allocation"),
        ("void f() { new (memory) State[count]; }", "allocation"),
        ("void f() { new (allocate()) State{}; }", "allocation"),
        ("void* operator new(size_t bytes, void* memory);", "allocation"),
        ("void f() { __builtin_alloca(0); }", "allocation"),
        ("#define ALLOC ma##lloc\nvoid f() { ALLOC(0); }", "unsupported preprocessor token construction"),
        (r"void f() { \u006dalloc(0); }", "unsupported preprocessor token construction"),
        ("void f() { __asm__(\"nop\"); }", "target assembly outside platform"),
        ("void filter_oversampled();", "non-native DSP rate"),
        ("void downsample();", "non-native DSP rate"),
        ("float internal_rate = sample_rate_hz * rate_multiplier;", "non-native DSP rate"),
        ('#include <core_cm4.h>', "device header"),
        ("virtual void render();", "virtual dispatch"),
        ("#define SHARED_PRIORITY_ADDRESS 0xE000E400", "shared register address"),
        ("constexpr unsigned rcc_address = 1073887232;", "shared register address"),
        ("#define DEVICE_BASE 0x50000000", "shared register address"),
        ("constexpr unsigned device = 0x40004800;", "shared register address"),
    ):
        checks += fixtures.reject(lambda: policy.inspect_source(Path("firmware/application/rejected.cpp"), source), rule)
    for source in ("constexpr unsigned algorithm_words[2] = {0x42, 0x74};", "constexpr unsigned queue_capacity_bytes = 32;", "float f(float x) { return x + 1; }",
                   '// malloc(8)\nconst char *name = "oversample";',
                   'enum class Rate { RATE_HZ = 48000 };',
                   'namespace { void f() { int cursor = 0; } }',
                   'static int* const cursor = nullptr;',
                   'constexpr float gain = 0x1p2f;',
                   "constexpr unsigned capacity = 1'024u;",
                   'const char* text = R"tag(42_ticks \" malloc(8) /*)tag";',
                   "char f() { return 'a'; }",
                   'float f() { return 1; }'):
        policy.inspect_source(Path("firmware/application/accepted.cpp"), source)
    function_defaults = ("namespace slate { struct Kernel { "
                         "void release(const bool* admission_selection = nullptr); "
                         "void repair(const bool* admission_selection = nullptr); }; }")
    if list(policy.constant_owners(function_defaults)):
        raise RuntimeError("function default arguments are not constant owners")
    for label, files, rule in (
        ("application_digest_authority", {"application/a.h": "#define SLATE_APPLICATION_DIGEST_OFFSET_BYTES 1\n"}, "duplicate generated authority"),
        ("application_authority", {"application/a.h": "#define SLATE_APPLICATION_COMMIT_VALUE 1\n"}, "duplicate generated authority"),
        ("duplicate", {"application/a.h": "#define SHARED_CAPACITY_BYTES 32\n",
                       "application/b.h": "#define SHARED_CAPACITY_BYTES 32\n"}, "duplicate constant owner"),
        ("decimal_layout", {"application/a.cpp": "constexpr unsigned flash_address = 134217728;",
                    "generated/target/memory_layout.h": "#define SLATE_LAYOUT_FLASH_BASE_ADDRESS 0x08000000"}, "copied generated layout"),
        ("decimal_size", {"application/a.cpp": "constexpr unsigned flash_bytes = 1048576;",
                    "generated/target/memory_layout.h": "#define SLATE_LAYOUT_FLASH_SIZE_BYTES 1048576"}, "copied generated layout"),
        ("cpp_duplicate", {"application/a.h": "namespace slate { constexpr unsigned capacity = 32; }",
                    "application/b.h": "namespace slate { constexpr unsigned capacity = 64; }"}, "duplicate constant owner"),
        ("generated_cpp_duplicate", {"application/a.h": "namespace slate { constexpr unsigned diagnostic_snapshot_words = 44; }",
                    "generated/diagnostics/a.h": "namespace slate { constexpr unsigned diagnostic_snapshot_words = 44; }"}, "duplicate generated authority"),
        ("anonymous_duplicate", {"application/a.cpp": "namespace { constexpr unsigned capacity = 32; }",
                    "application/b.cpp": "namespace { constexpr unsigned capacity = 32; }"}, "duplicate constant owner"),
        ("angle_transitive", {"application/a.cpp": '#include <wrapper.h>\n',
                    "application/wrapper.h": '#include <device.h>\n',
                    "platform/device.h": '#include <stm32f4xx.h>\n'}, "transitive device header"),
        ("layout", {"application/a.cpp": "constexpr unsigned flash_address = 0x08000000;",
                    "generated/target/memory_layout.h": "#define SLATE_LAYOUT_FLASH_BASE_ADDRESS 0x08000000"}, "copied generated layout"),
        ("transitive", {"application/a.cpp": '#include "device.h"\n',
                        "platform/device.h": '#include <stm32f4xx.h>\n'}, "transitive device header"),
        ("register_leak", {"application/a.cpp": '#include "registers.h"\n',
                           "platform/registers.h": '#define SLATE_REGISTER(address) (*(volatile unsigned*)(address))\n'}, "transitive device header"),
        ("arithmetic_register_leak", {"engines/a.cpp": '#include "signed_multiply.h"\n',
                                      "platform/signed_multiply.h": '#include <core_cm4.h>\n'}, "transitive device header"),
        ("arithmetic_assembly_leak", {"engines/a.cpp": '#include "signed_multiply.h"\n',
                                      "platform/signed_multiply.h": 'static inline void f() { __asm__("dsb"); }\n'}, "transitive device header"),
        ("display_authority", {"application/a.h": '#define SLATE_DISPLAY_COLUMNS 1\n',
                               "generated/common/display_geometry.h": '#define SLATE_DISPLAY_COLUMNS 20\n'}, "duplicate generated authority"),
        ("language", {"application/a.c": "void f(void) {}"}, "C++17"),
        ("format", {"application/a.py": ""}, "unsupported production source"),
        ("macro", {"application/a.cpp": "#include DEVICE_HEADER"}, "unsupported macro include"),
        ("board_pin", {"platform/audio.c": "#define SLATE_AUDIO_CS_PIN 4\n"}, "board pin outside pin owner"),
        ("renamed_pin", {"platform/custom.h": "#define SLATE_CUSTOM_CS_PIN 4\n"}, "board pin outside pin owner"),
        ("board_port", {"platform/custom.h": "#define SLATE_CUSTOM_GPIO_PORT SLATE_GPIOA_BASE\n"}, "board pin outside pin owner"),
        ("platform_application", {"platform/wrapper.h": '#include "status.h"\n',
                                  "application/status.h": 'struct Status {};\n'}, "lower layer depends on application"),
        ("common_application", {"common/wrapper.h": '#include "status.h"\n',
                                "application/status.h": 'struct Status {};\n'}, "lower layer depends on application"),
        ("generated_application", {"generated/diagnostics/metadata.h": '#include "status.h"\n',
                                   "application/status.h": 'struct Status {};\n'}, "generated metadata depends on application"),
        ("generated_application_transitive", {"generated/diagnostics/metadata.h": '#include "readings.h"\n',
                                              "generated/diagnostics/readings.h": '#include "status.h"\n',
                                              "application/status.h": 'struct Status {};\n'}, "generated metadata depends on application"),
        ("core_engine", {"core/utility.h": '#include "source.h"\n',
                         "engines/source.h": 'struct Source {};\n'}, "shared core depends on engine"),
        ("core_engine_transitive", {"core/utility.h": '#include "wrapper.h"\n',
                                    "common/wrapper.h": '#include "source.h"\n',
                                    "engines/source.h": 'struct Source {};\n'}, "shared core depends on engine"),
    ):
        root = directory / label
        if root.exists():
            shutil.rmtree(root)
        for name, source in files.items():
            target = root / "firmware" / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(source)
        checks += fixtures.reject(lambda: policy.check(root), rule)
        # Exercise a process failure, rather than only catching an exception in-process.
        command = [sys.executable, "-E", "-S", "-c",
                   "import sys; from pathlib import Path; sys.path.insert(0, sys.argv[1]); "
                   "from slate_tools.build import production_policy; production_policy.check(Path(sys.argv[2]))",
                   str(ROOT / "tools"), str(root)]
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode == 0 or rule not in result.stderr:
            raise RuntimeError(f"{label}: source policy did not fail closed: {result.stderr}")
        checks += 1
    for symbol in ("_free_r", "sbrk", "strdup", "__aeabi_unwind_cpp_pr0", "pthread_create",
                   "_ZTI5State", "_Znwm", "__cxa_throw", "_ZSt4cout", "_ZNSt6thread4joinEv"):
        case = directory / symbol
        obj = fixtures.compile_fixture(case, f"void {symbol}(void) {{}}")
        checks += fixtures.reject(lambda: p.audit_object(obj), "forbidden runtime symbol")
        fixtures.link_fixture("application", case, obj, (symbol,))
        checks += fixtures.reject(lambda: p.audit_image("application", case), "forbidden runtime symbol")
    for section in (".init_array.100", ".gcc_except_table", ".ARM.extab", ".ARM.exidx", ".heap"):
        obj = fixtures.compile_fixture(directory / section, f'const unsigned char item[4] __attribute__((section("{section}"))) = {{0}};')
        checks += fixtures.reject(lambda: p.audit_object(obj), "forbidden initialization")
    case = directory / "dynamic_initializer"
    case.mkdir(parents=True, exist_ok=True)
    source, obj = case / "state.cpp", case / "state.o"
    source.write_text("extern int initialize(); int state = initialize();")
    toolchain.run([toolchain.tool("SLATE_ARM_GXX"), *toolchain.arm_flags("cxxFlags"), *toolchain.load_lock()["commonCompileFlags"],
            *p.image_compile_flags("application", "cxx"), "-c", source, "-o", obj])
    checks += fixtures.reject(lambda: p.audit_object(obj), "forbidden initialization")
    print(f"PASS policy: {checks} source/process/object/link rejection checks")
