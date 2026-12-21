# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Production startup, command, object and image rejection tests."""

from slate_tools.build import compile_commands
from slate_tools.build import production, toolchain
from slate_tools.common.paths import ROOT
from slate_tools.common.files import write_json
import json
import os
import re
from pathlib import Path
import shlex
import struct
import tempfile
from unittest.mock import call, patch

from slate_tools.build import production as p
from slate_tools.build import production_policy as policy
from slate_tools.checks.arm_fixture_support import compile_fixture, copy_image, link_fixture, reject
from slate_tools.generation import diagnostics, dsp, maintenance, memory_layout, parameters
from slate_tools.common import licensing
from slate_tools.images import artifacts as image_artifacts


def test_prepare_build_checks_shared_inputs_once():
    identities = {"bootloader": b"bootloader", "application": b"application"}

    def image_identity(image, *, timing=False):
        return b"timing-application" if timing else identities[image]

    with patch.object(p, "configuration") as configuration, \
            patch.object(memory_layout, "generate") as memory_layout_generate, \
            patch.object(parameters, "generate") as parameters_generate, \
            patch.object(maintenance, "generate") as maintenance_generate, \
            patch.object(diagnostics, "generate") as diagnostics_generate, \
            patch.object(dsp, "generate") as dsp_generate, \
            patch.object(licensing, "check") as licensing_check, \
            patch.object(p.production_policy, "check") as policy_check, \
            patch.object(p, "image_source_identity", side_effect=image_identity):
        preparation = p.prepare_build()

    assert preparation.owners == p.IMAGES
    assert preparation.timing is False
    assert preparation.source_identities == tuple(identities[image] for image in p.IMAGES)
    configuration.assert_called_once_with()
    for generate in (memory_layout_generate, parameters_generate, maintenance_generate, diagnostics_generate,
                     dsp_generate):
        generate.assert_called_once_with(check=True)
    licensing_check.assert_called_once_with()
    policy_check.assert_called_once_with()

    with patch.object(p, "image_source_identity", side_effect=image_identity):
        assert p.validate_preparation(preparation) == preparation.source_identities
    for invalid in (p._BuildPreparation(preparation.owners, preparation.timing,
                                        preparation.source_identities, object()), object()):
        try:
            p.validate_preparation(invalid)
        except TypeError:
            pass
        else:
            raise AssertionError("forged build preparation accepted")
    changed_identities = dict(identities, bootloader=b"changed")
    with patch.object(p, "image_source_identity",
                      side_effect=lambda image, *, timing=False: changed_identities[image]):
        try:
            p.validate_preparation(preparation)
        except RuntimeError:
            pass
        else:
            raise AssertionError("stale build preparation accepted")


def test_preparation_owner_scopes():
    identities = {
        ("application", False): b"application-normal",
        ("bootloader", False): b"bootloader-normal",
        ("application", True): b"application-timing",
    }

    def image_identity(image, *, timing=False):
        return identities[(image, timing)]

    with patch.object(p, "check_build_inputs"), \
            patch.object(p, "image_source_identity", side_effect=image_identity) as source_identity:
        timing = p.prepare_build(timing=True)
        recovery = p.prepare_build(owners=("bootloader",))
        assert timing.owners == ("application",) and timing.timing
        assert recovery.owners == ("bootloader",) and not recovery.timing
        assert timing.source_identities == (identities[("application", True)],)
        assert recovery.source_identities == (identities[("bootloader", False)],)
        assert p.validate_preparation(timing, timing=True) == timing.source_identities
        assert p.validate_preparation(recovery, owners=("bootloader",)) == recovery.source_identities
        source_identity.reset_mock()
        p.prepare_build(timing=True)
        assert source_identity.call_args_list == [call("application", timing=True)]
        source_identity.reset_mock()
        p.prepare_build(owners=("bootloader",))
        assert source_identity.call_args_list == [call("bootloader", timing=False)]


def test_fresh_build_skips_immediate_identity_recheck():
    preparation = p._BuildPreparation(("application",), True, (b"identity",), p._PREPARATION_MARKER)
    with patch.object(p, "prepare_build", return_value=preparation) as prepare, \
            patch.object(p, "_build_prepared") as build_prepared:
        p.build(timing=True)
    prepare.assert_called_once_with(timing=True, owners=("application",))
    build_prepared.assert_called_once_with(timing=True, owners=("application",),
                                           preparation=preparation, validate_before=False)


def test_image_source_identity_scope():
    production_config = {
        "sharedSources": ["firmware/common/shared.cpp"],
        "imageSources": {
            "application": ["firmware/application/app.cpp"],
            "bootloader": ["firmware/bootloader/boot.cpp"],
        },
        "includeDirectories": ["firmware/common", "firmware/application", "firmware/bootloader"],
        "pathPrefixOptions": ["-ffile-prefix-map="],
        "compileFlags": ["-Wdouble-promotion"],
        "imageOptimization": {
            "application": {"c": "-O2", "cxx": "-O3"},
            "bootloader": {"c": "-O2", "cxx": "-O2"},
        },
        "linkFlags": ["-nostdlib"],
        "imageLinkFlags": {"application": ["-Wl,--undefined=app"], "bootloader": []},
        "imageLibraries": {"application": ["m"], "bootloader": []},
        "runtimeArchiveMembers": {"libm.a": ["member.o"]},
    }
    lock = {"commonCompileFlags": ["-ffunction-sections"], "production": production_config}
    with tempfile.TemporaryDirectory(prefix="slate-image-identity-") as temporary:
        root = Path(temporary)
        files = {
            "CMakeLists.txt": "project(slate LANGUAGES C CXX)\n",
            "firmware/common/shared.cpp": '#include "shared.h"\nint shared() { return 1; }\n',
            "firmware/common/shared.h": "int shared();\n",
            "firmware/application/app.cpp": '#include "app.h"\n#include "shared.h"\n',
            "firmware/application/app.h": "int application();\n",
            "firmware/bootloader/boot.cpp": '#include "boot.h"\n#include "shared.h"\n',
            "firmware/bootloader/boot.h": "int bootloader();\n",
            "firmware/generated/target/memory_layout.json": "{}\n",
            "firmware/generated/target/application_memory.ld": "app linker\n",
            "firmware/generated/target/bootloader_memory.ld": "boot linker\n",
            "cmake/SlateCompileProfiles.cmake": "set(PROFILE 1)\n",
            "cmake/SlateImages.cmake": "set(IMAGES 1)\n",
            "cmake/SlatePreProject.cmake": "set(PRE_PROJECT 1)\n",
            "cmake/SlateProjectSetup.cmake": "set(PROJECT 1)\n",
            "cmake/SlateApplicationImage.cmake": "slate_add_image(application)\n",
            "cmake/SlateBootloaderImage.cmake": "slate_add_image(bootloader)\n",
            "cmake/arm-none-eabi-toolchain.cmake": "set(TOOLCHAIN 1)\n",
            "cmake/SlateHostTests.cmake": "set(HOST 1)\n",
            "CMakePresets.json": json.dumps({
                "version": 6,
                "cmakeMinimumRequired": {"major": 3, "minor": 25, "patch": 0},
                "configurePresets": [
                    {"name": "host", "binaryDir": "build/host"},
                    {"name": "firmware", "binaryDir": "build/firmware"},
                    {"name": "firmware-timing", "inherits": "firmware",
                     "binaryDir": "build/timing", "cacheVariables": {"SLATE_TIMING": "ON"}},
                ],
                "buildPresets": [
                    {"name": "host", "configurePreset": "host"},
                    {"name": "firmware", "configurePreset": "firmware"},
                    {"name": "firmware-timing", "configurePreset": "firmware-timing"},
                ],
            }),
            "definitions/presets/programs.json": '{"programs": []}\n',
            "definitions/wavetables/factory.json": '{"banks": []}\n',
        }
        for relative, content in files.items():
            path = root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")
        with patch.object(p, "ROOT", root), patch.object(p.toolchain, "load_lock", return_value=lock):
            app = p.image_source_identity("application")
            boot = p.image_source_identity("bootloader")
            timing = p.image_source_identity("application", timing=True)
            assert p.image_source_identity("application") == app
            assert p.image_source_identity("bootloader") == boot

            (root / "CMakePresets.json").write_text(
                (root / "CMakePresets.json").read_text(encoding="utf-8").replace(
                    '"binaryDir": "build/host"', '"binaryDir": "build/host-changed"'),
                encoding="utf-8")
            (root / "cmake/SlateHostTests.cmake").write_text("set(HOST 2)\n", encoding="utf-8")
            assert p.image_source_identity("application") == app
            assert p.image_source_identity("bootloader") == boot

            presets = json.loads((root / "CMakePresets.json").read_text(encoding="utf-8"))
            presets["configurePresets"][2]["cacheVariables"]["SLATE_TIMING"] = "OFF"
            (root / "CMakePresets.json").write_text(json.dumps(presets), encoding="utf-8")
            assert p.image_source_identity("application") == app
            assert p.image_source_identity("application", timing=True) != timing
            timing = p.image_source_identity("application", timing=True)
            assert p.image_source_identity("bootloader") == boot

            (root / "cmake/SlateApplicationImage.cmake").write_text(
                "slate_add_image(application)\nset(APP_IMAGE 1)\n", encoding="utf-8")
            assert p.image_source_identity("application") != app
            assert p.image_source_identity("bootloader") == boot
            app = p.image_source_identity("application")
            (root / "cmake/SlateBootloaderImage.cmake").write_text(
                "slate_add_image(bootloader)\nset(BOOT_IMAGE 1)\n", encoding="utf-8")
            assert p.image_source_identity("application") == app
            assert p.image_source_identity("bootloader") != boot
            boot = p.image_source_identity("bootloader")

            production_config["imageLinkFlags"]["application"].append("-Wl,--app-only")
            assert p.image_source_identity("application") != app
            assert p.image_source_identity("bootloader") == boot
            app = p.image_source_identity("application")

            (root / "firmware/application/app.h").write_text("int application(); int changed();\n", encoding="utf-8")
            assert p.image_source_identity("application") != app
            assert p.image_source_identity("bootloader") == boot
            app = p.image_source_identity("application")

            (root / "firmware/common/shared.h").write_text("int shared(); int changed();\n", encoding="utf-8")
            assert p.image_source_identity("application") != app
            assert p.image_source_identity("bootloader") != boot

            app = p.image_source_identity("application")
            boot = p.image_source_identity("bootloader")
            (root / "definitions/presets/programs.json").write_text('{"programs": [1]}\n', encoding="utf-8")
            (root / "definitions/wavetables/factory.json").write_text('{"banks": [1]}\n', encoding="utf-8")
            assert p.image_source_identity("application") == app
            assert p.image_source_identity("bootloader") == boot


def test_arm_build_identity_scope():
    from slate_tools import environment
    platform_id = environment.host_platform()
    packages = [{"id": "arm", "destination": "arm", "sha256": "11" * 32},
                {"id": "cmake", "destination": "cmake", "sha256": "66" * 32}]
    lock = {
        "commonCompileFlags": ["-ffunction-sections"],
        "tools": {role: {"version": f"{role} 1"} for role in
                  ("armGcc", "armGxx", "armAr", "armRanlib", "armObjcopy", "cmake")},
        "platforms": {platform_id: {"packages": packages}},
    }
    commands = [dict(image="application", kind="compile", arguments=["@armGxx@", "-std=c++17"])]
    with patch.object(p.toolchain, "load_lock", return_value=lock), \
            patch.object(p.toolchain, "compiler_profile", return_value={"cFlags": ["-std=c11"],
                                                                          "cxxFlags": ["-std=c++17"]}):
        baseline = p._build_identity(commands)
        packages[1]["sha256"] = "88" * 32
        lock["tools"]["cmake"]["version"] = "cmake 2"
        assert p._build_identity(commands) == baseline
        packages[0]["sha256"] = "99" * 32
        assert p._build_identity(commands) != baseline


def test_incremental_build_preserves_audits():
    identity = bytes(range(32))
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        for timing, owners in ((False, None), (True, None), (False, ("bootloader",))):
            preset = "firmware-timing" if timing else "firmware"
            directory = root / "build" / preset
            directory.mkdir(parents=True, exist_ok=True)
            selected = p._images_for(timing=timing, owners=owners)
            with patch.object(p, "ROOT", root), \
                    patch.object(p, "validate_preparation",
                                 return_value=tuple(identity for _ in selected)) as validate, \
                    patch.object(p.toolchain, "tool", return_value="cmake"), \
                    patch.object(p.toolchain, "run", return_value="") as execute, \
                    patch.object(p, "image_source_identity", return_value=identity) as source_identity, \
                    patch.object(p, "_build_identity", return_value=identity) as build_identity, \
                    patch.object(p, "_audit_commands") as audit_commands, \
                    patch.object(p, "audit_image", side_effect=lambda image, unused: {"image": image}) as audit_image, \
                    patch.object(p, "audit_timing") as audit_timing, \
                    patch.object(p, "package_application", return_value={}) as package, \
                    patch.object(p.image_artifacts, "version", return_value="0.01"), \
                    patch.object(p.image_artifacts, "publish") as publish:
                preparation = object()
                p.build(timing=timing, owners=owners, preparation=preparation)
                configure, build = [call.args[0] for call in execute.call_args_list]
                assert configure == ["cmake", "--preset", preset]
                assert build[:4] == ["cmake", "--build", "--preset", preset]
                assert "--clean-first" not in build
                if set(selected) != set(p._images_for(timing=timing)):
                    assert build[-2:] == ["--target", "slate_bootloader"]
                assert [call.args for call in validate.call_args_list] == [(preparation,), (preparation,)]
                assert all(call.kwargs == {"timing": timing, "owners": selected}
                           for call in validate.call_args_list)
                audit_commands.assert_called_once_with(directory, timing=timing, owners=selected)
                assert [call.args for call in audit_image.call_args_list] == [
                    (image, directory) for image in selected]
                source_identity.assert_not_called()
                assert [call.kwargs for call in build_identity.call_args_list] == [
                    {"image": image} for image in selected]
                audit_timing.assert_called_once_with(directory, timing=timing, owners=selected)
                if "application" in selected:
                    package.assert_called_once()
                else:
                    package.assert_not_called()
                publish.assert_called_once()
                assert publish.call_args.args[0] == directory
                assert publish.call_args.kwargs == {"timing": timing}
                for audit in (audit_commands, audit_image, audit_timing):
                    publish.reset_mock()
                    audit.side_effect = RuntimeError("fixture audit failure")
                    reject(lambda: p.build(timing=timing, owners=owners,
                                           preparation=preparation),
                           "fixture audit failure")
                    publish.assert_not_called()
                    audit.side_effect = (lambda image, unused: {"image": image}) if audit is audit_image else None


def test_posix_production_edge_policy():
    name = "slate_bootloader"
    build_directory = Path("/slate/build/firmware")
    link = ["/qualified/arm-none-eabi-g++", "-mcpu=cortex-m4", "-mfloat-abi=hard", "-o", f"{name}.elf"]
    elf_path = str(build_directory / f"{name}.elf")
    binary = ["/qualified/arm-none-eabi-objcopy", "-O", "binary", elf_path, f"{name}.bin"]
    ihex = ["/qualified/arm-none-eabi-objcopy", "-O", "ihex", elf_path, f"{name}.hex"]

    def edge(commands, *, cd=False):
        values = [shlex.join(command) for command in commands]
        if cd:
            values.insert(1, "cd .")
        return ": && " + " && ".join(values) + " && :"

    valid = p._parse_posix_production_edge(name, edge([link, binary, ihex], cd=True), build_directory=build_directory)
    if valid != [link, binary, ihex]:
        raise RuntimeError("POSIX CMake/Ninja edge parser changed the accepted linker and conversion commands")
    p._audit_posix_link_arguments(name, valid[0], link)
    p._parse_posix_production_edge(name, edge([link, binary, ihex]), build_directory=build_directory)
    absolute_working_directory = (": && " + shlex.join(link) + " && cd " + shlex.quote(str(build_directory)) + " && "
                                 + shlex.join(binary) + " && " + shlex.join(ihex) + " && :")
    if p._parse_posix_production_edge(name, absolute_working_directory,
                                      build_directory=build_directory) != [link, binary, ihex]:
        raise RuntimeError("POSIX link edge rejected the exact CMake build-directory change")
    reject(lambda: p._parse_posix_production_edge(name, edge([link, binary, ihex, ["touch", "marker"]], cd=True), build_directory=build_directory),
           "one link and two conversions")
    reject(lambda: p._parse_posix_production_edge(name, edge([link, binary]), build_directory=build_directory),
           "one link and two conversions")
    reject(lambda: p._parse_posix_production_edge(name, edge([link, ihex, binary]), build_directory=build_directory),
           "invalid binary conversion")
    duplicate = ["/qualified/arm-none-eabi-objcopy", "-O", "binary", f"{name}.elf", f"{name}.bin"]
    reject(lambda: p._parse_posix_production_edge(name, edge([link, binary, duplicate]), build_directory=build_directory),
           "invalid ihex conversion")
    wrong_directory = ": && " + shlex.join(link) + " && cd /tmp/other && " + shlex.join(binary) + " && " + shlex.join(ihex) + " && :"
    reject(lambda: p._parse_posix_production_edge(name, wrong_directory, build_directory=build_directory),
           "unsupported working-directory change")
    reject(lambda: p._audit_posix_link_arguments(name, link + ["-fshort-enums"], link),
           "unexpected POSIX link arguments")
    print("PASS POSIX production edge audit: exact linker and ordered image conversions required")


def cpp_link_fixture(name, code, root, recurrence_audits=()):
    case = ROOT / 'build/production-tests' / name
    case.mkdir(parents=True, exist_ok=True)
    source, obj = case / 'fixture.cpp', case / 'fixture.o'
    source.write_text(licensing.notice(source) + code, encoding='utf-8')
    toolchain.run([toolchain.tool('SLATE_ARM_GXX'), *toolchain.arm_flags('cxxFlags'),
        *toolchain.load_lock()['commonCompileFlags'], *p.image_compile_flags('application', 'cxx'),
        *['-I' + str(ROOT / name) for name in p.configuration()['includeDirectories']],
        '-c', source, '-o', obj])
    p.audit_object(obj)
    link_fixture('application', case, obj, roots=(root,))
    report = p.audit_image('application', case)
    write_json(case / 'inspection.json', report)
    baseline = p.audit_image('application')
    delta = report['flash_used_bytes'] - baseline['flash_used_bytes']
    ram_delta = {bank: used - baseline['ram_used_bytes'][bank]
                 for bank, used in report['ram_used_bytes'].items()}
    print(f'PASS {name} ARM link: all production operations retained; Flash +{delta} bytes '
          f'including call probe; static RAM delta {ram_delta}')
    if recurrence_audits:
        disassembly = toolchain.run([toolchain.tool('SLATE_ARM_OBJDUMP'), '-d', '-C',
                                   case / 'slate_application.elf'], capture=True)
        (case / 'disassembly.txt').write_text(disassembly, encoding='utf-8')
        for audit in recurrence_audits:
            audit(disassembly)
    return case


def test_sub_pitch_arm_link():
    cpp_link_fixture('sub-pitch', '''#include "articulated_pitch.h"
extern "C" void slate_pitch_link_fixture(slate::ArticulatedPitch* pitch,
    const slate::PreparedControls* controls, const slate::EngineNoteAction* action,
    slate::EngineBlockContext block, slate::PhaseIncrementSpan& increments) {
    static_assert(sizeof(increments) == 32, "ARM compact pitch trajectory bound");
    pitch->reset();
    pitch->prepare_block(*controls, block.frames);
    slate::EnvelopeActionKind kind{};
    pitch->apply_action(*action, block, kind);
    pitch->prepare_span(increments, block.frames, block);
}
''', 'slate_pitch_link_fixture')


def test_sub_source_arm_link():
    cpp_link_fixture('sub-source', '''#include "sub_source.h"
extern "C" void slate_source_link_fixture(slate::ArticulatedPitch* pitch,
    slate::SubSourceControls* controls, slate::SubSource* source, slate::SubSourceSpan* span,
    const slate::PreparedControls* input, const slate::EngineNoteAction* action,
    const slate::VoiceInitializationContext* identity, slate::EngineBlockContext block,
    slate::PhaseIncrementSpan& increments, float* output) {
    constexpr size_t maximum_span_bytes = 576;
    constexpr size_t maximum_scratch_bytes = 704;
    static_assert(sizeof(*source) == slate::sub_source_state_bytes, "ARM source history");
    static_assert(sizeof(*controls) == slate::sub_source_controls_bytes, "ARM timbre source controls");
    static_assert(sizeof(*span) <= maximum_span_bytes, "ARM prepared source span bound");
    static_assert(sizeof(*span) + sizeof(float) * SLATE_AUDIO_BLOCK_FRAMES <= maximum_scratch_bytes,
                  "ARM reusable scratch bound");
    controls->reset();
    controls->prepare_block(*input, block.frames);
    source->initialize(*identity, *controls);
    pitch->reset();
    pitch->prepare_block(*input, block.frames);
    slate::EnvelopeActionKind kind{};
    pitch->apply_action(*action, block, kind);
    pitch->prepare_span(increments, block.frames, block);
    controls->prepare_span(increments, block.frames, block, *span);
    const slate::RowHint hint{};
    source->render(*span, increments, hint, output);
}
''', 'slate_source_link_fixture', recurrence_audits=(audit_sub_source_recurrence,))
    print('PASS SUB ARM recurrence: retained float32/integer loops and fixed span helpers; '
          'no division, fused arithmetic or other calls')


def audit_sub_source_recurrence(disassembly, timing_profile=False):
    owner_prefix = 'slate::SubSource::render('
    pitch_modes = ('false', 'true')
    render_prefixes = tuple(f'bool slate::SubSource::render_prepared<{pitch}>(' for pitch in pitch_modes)
    full_row_prefixes = tuple(f'void slate::SubSource::render_full_row<{gains}, {sine}, {pitch}>('
                              for gains in ('true', 'false') for sine in ('true', 'false') for pitch in pitch_modes)
    fade_prefixes = tuple(f'void slate::SubSource::render_full_row_fade<{sine}, {pitch}>('
                          for sine in ('true', 'false') for pitch in pitch_modes)
    span_prefixes = (*full_row_prefixes, *fade_prefixes, 'slate::SubSource::render_general_span(',
                     'slate::SubSource::render_transition_span(')
    bodies = recurrence_bodies(disassembly, (owner_prefix,), optional=render_prefixes + span_prefixes)
    owner = next(name for name in bodies if name.startswith(owner_prefix))
    renders = [name for name in bodies if name.startswith(render_prefixes)]
    spans = [name for name in bodies if name.startswith(span_prefixes)]
    fixed_edges = {(owner, helper) for helper in renders + spans}
    fixed_edges.update((render, span) for render in renders for span in spans)
    allowed = set(fixed_edges)
    if timing_profile:
        allowed.update((owner, probe) for probe in (
            'slate::ProfileProbe::ProfileProbe(slate_timing_scope, unsigned short)',
            'slate::ProfileProbe::~ProfileProbe()'))
    audit_prepared_recurrences(bodies, allowed, fixed_edges)


def recurrence_bodies(disassembly, prefixes, optional=()):
    symbols = re.findall(r'^[0-9a-f]+ <([^\n]+)>:\n(.*?)(?=\n\n|\Z)', disassembly, re.S | re.M)
    selected = {}
    for prefix in (*prefixes, *optional):
        match = prefix.match if isinstance(prefix, re.Pattern) else lambda name: name.startswith(prefix)
        matches = [(name, body) for name, body in symbols if match(name)]
        if not matches and prefix in optional:
            continue
        if len(matches) != 1:
            raise RuntimeError(f'recurrence helper was discarded or duplicated: {prefix}')
        name, body = matches[0]
        selected[name] = body
    return selected


def audit_prepared_recurrences(bodies, permitted_calls, permitted_tail_calls=(), callback_owners=()):
    for owner, body in bodies.items():
        if re.search(r'\b(?:[us]div|vdiv|vfma|vfms|vfnma|vfnms)(?:\.[\w]+)?\b|\bv\w+\.f64\b', body):
            raise RuntimeError('recurrence contains division, fused arithmetic or double arithmetic')
        for line in body.splitlines():
            instruction = re.match(r'\s*[0-9a-f]+:\s+(?:[0-9a-f]{2,8}\s+)+([a-z][a-z0-9.]*)\s*(.*)', line)
            if instruction is None:
                continue
            mnemonic, operands = instruction.groups()
            opcode = mnemonic.split('.')[0]
            indirect_branch = re.fullmatch(r'(?:bx|blx)(?:eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?', opcode)
            if opcode.startswith('bx') and operands.strip() == 'lr':
                continue
            if opcode == 'mov' and re.fullmatch(r'pc,\s*lr', operands):
                continue
            if opcode == 'ldr' and re.fullmatch(r'pc,\s*\[sp\],\s*#4', operands):
                continue
            if (opcode.startswith('ldm') and re.match(r'sp!?,', operands)) or opcode == 'pop':
                continue
            register_call = (re.fullmatch(r'blx(?:eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?', opcode)
                             and re.fullmatch(r'(?:r\d+|sl|fp|ip)', operands.strip()))
            if register_call and owner in callback_owners:
                continue
            if (indirect_branch or opcode in {'tbb', 'tbh'} or
                    re.match(r'pc\s*,', operands) or
                    (opcode.startswith('ldm') and re.search(r'\bpc\b', operands))):
                raise RuntimeError('recurrence contains indirect dispatch')
            if re.fullmatch(r'bl?(?:eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?|cbn?z', opcode):
                target = re.search(r'<(.+)>$', operands)
                if target is not None:
                    symbol = target[1]
                    is_call = re.fullmatch(r'bl(?:eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?', opcode)
                    fixed_helper_call = is_call and (owner, symbol) in permitted_calls
                    fixed_helper_tail = opcode == 'b' and (owner, symbol) in permitted_tail_calls
                    if fixed_helper_call or fixed_helper_tail or (not is_call and
                            (symbol == owner or symbol.startswith(owner + '+0x'))):
                        continue
                raise RuntimeError(f'recurrence contains an unprepared call or branch: {line.strip()}')


def audit_filter_recurrences(disassembly, timing_profile=False):
    synthesis = 'slate::SynthesisFilter::'
    prefixes = ('slate::UtilityFilter::render(', synthesis + 'render(', synthesis + 'render_type(',
                synthesis + 'render_character(')
    bodies = recurrence_bodies(disassembly, prefixes)
    render, render_type, render_character = (
        next(name for name in bodies if name.startswith(prefix)) for prefix in prefixes[1:])
    calls, tails = {(render, render_type)}, {(render_type, render_character)}
    if timing_profile:
        observer = {(owner, 'slate::timing_record_filter_resets(unsigned long)') for owner in bodies}
        calls |= observer
        tails |= observer
    audit_prepared_recurrences(bodies, calls, tails)


def audit_gain_output_recurrence(disassembly, timing_profile=False):
    stages_prefix = 'slate::(anonymous namespace)::finish_stages('
    conversion_prefix = 'void slate::BlockHandoff::convert_output_samples<'
    bodies = recurrence_bodies(disassembly, ('slate::apply_amplifier_block(',
        'slate::advance_filter_envelope(', conversion_prefix + 'false>('),
        optional=(stages_prefix, conversion_prefix + 'true>('))
    amplifier = next(name for name in bodies if name.startswith('slate::apply_amplifier_block('))
    advance = next(name for name in bodies if name.startswith('slate::advance_filter_envelope('))
    conversions = [name for name in bodies if name.startswith(conversion_prefix)]
    stages = next((name for name in bodies if name.startswith(stages_prefix)), None)
    allowed = {(amplifier, stages), (advance, stages)} if stages is not None else set()
    tails = set()
    if timing_profile:
        observer = 'slate::timing_output_conversion_valid(bool)'
        for conversion in conversions:
            allowed.add((conversion, observer))
            tails.add((conversion, observer))
    # The decay-capture callback runs once per stage transition, never per sample.
    callback_owners = {stages} if stages is not None else {amplifier, advance}
    audit_prepared_recurrences(bodies, allowed, tails, callback_owners)
    kernel = recurrence_bodies(disassembly, (
        re.compile(r'slate::BasicSynthesisKernel<slate::EngineSet<[^>]+> >::render_block\('),))
    for body in kernel.values():
        if re.search(r'\b(?:[us]div|vdiv|vfma|vfms|vfnma|vfnms)(?:\.[\w]+)?\b|\bv\w+\.f64\b|'
                     r'__aeabi_(?:d|f2d)|<(?:pow|exp|log|slate_parameter_)', body):
            raise RuntimeError('kernel render contains unprepared sample arithmetic')


def test_gain_output_recurrence_inlining():
    amplifier = 'slate::apply_amplifier_block(slate::EnvelopeState&)'
    advance = 'slate::advance_filter_envelope(slate::EnvelopeState&)'
    stages = 'slate::(anonymous namespace)::finish_stages(slate::EnvelopeState&)'
    conversion = 'void slate::BlockHandoff::convert_output_samples<false>(slate_audio_frame*, bool, bool*)'
    tracked = conversion.replace('<false>', '<true>')
    observer = 'slate::timing_output_conversion_valid(bool)'

    def assembly(include_stages, advance_body='vmul.f32 s0, s1, s2'):
        bodies = [f'0000 <{amplifier}>:\n 0: 0000 bx lr',
                  f'0010 <{advance}>:\n 10: 0000 {advance_body}',
                  f'0020 <{conversion}>:\n 20: 0000 bx lr',
                  '0040 <slate::BasicSynthesisKernel<slate::EngineSet<slate::SubEngine> >::render_block()>:'
                  '\n 40: 0000 bx lr']
        if include_stages:
            bodies.append(f'0030 <{stages}>:\n 30: 0000 bx lr')
            bodies[0] = f'0000 <{amplifier}>:\n 0: 0000 bl 30 <{stages}>'
            bodies[1] = f'0010 <{advance}>:\n 10: 0000 bl 30 <{stages}>'
        return '\n\n'.join(bodies)

    audit_gain_output_recurrence(assembly(include_stages=False))
    audit_gain_output_recurrence(assembly(include_stages=True))
    timing = assembly(include_stages=False).replace(
        f'0020 <{conversion}>:\n 20: 0000 bx lr',
        f'0020 <{conversion}>:\n 20: 0000 b.w 50 <{observer}>\n\n0050 <{tracked}>:\n 50: 0000 bl 60 <{observer}>')
    audit_gain_output_recurrence(timing, timing_profile=True)
    checks = reject(lambda: audit_gain_output_recurrence(
        assembly(include_stages=False, advance_body='bl 40 <sinf>')), 'unprepared call')
    outlined = assembly(include_stages=True)
    stages_body = f'0030 <{stages}>:\n 30: 0000 bx lr'
    conversion_body = f'0020 <{conversion}>:\n 20: 0000 bx lr'
    callback = outlined.replace(stages_body, stages_body.replace('bx lr', 'blx r6'))
    audit_gain_output_recurrence(callback)
    audit_gain_output_recurrence(assembly(include_stages=False, advance_body='blx r6'))
    checks += reject(lambda: audit_gain_output_recurrence(
        callback.replace(conversion_body, conversion_body.replace('bx lr', 'blx r6'))), 'indirect dispatch')
    checks += reject(lambda: audit_gain_output_recurrence(
        outlined.replace(stages_body, stages_body.replace('bx lr', 'bx r3'))), 'indirect dispatch')
    print(f'PASS envelope recurrence audit: {checks} rejection checks; inline and outlined helpers')


def test_sub_runtime_arm_images():
    for profile in ('firmware', 'firmware-timing'):
        if profile == 'firmware-timing':  # The task builds the normal images before this suite.
            production.build(timing=True)
        directory = ROOT / 'build' / profile
        assembly = toolchain.run([toolchain.tool('SLATE_ARM_OBJDUMP'), '-d', '-C',
                                 directory / 'slate_application.elf'], capture=True)
        (directory / 'sub-disassembly.txt').write_text(assembly, encoding='utf-8')
        audit_sub_source_recurrence(assembly, timing_profile=profile == 'firmware-timing')
        audit_filter_recurrences(assembly, timing_profile=profile == 'firmware-timing')
        audit_gain_output_recurrence(assembly, timing_profile=profile == 'firmware-timing')
        print(f'PASS {profile} SUB source, filter, envelope and output recurrences')


def test_filter_recurrence_rejections():
    utility = 'slate::UtilityFilter::render(float const*, float*, unsigned short)'
    render = 'slate::SynthesisFilter::render(float const*, float*, unsigned short)'
    render_type = ('slate::SynthesisFilter::render_type(slate::CharacterFilterType, float const*, float*, '
                   'unsigned short)')
    character = ('slate::SynthesisFilter::render_character(slate::CharacterFilterType, float const*, float*, '
                 'unsigned short)')

    def assembly(instruction, owner=utility, render_body='bl 20 <%s>' % render_type,
                 render_type_body='b.w 30 <%s>' % character):
        bodies = {utility: 'bx lr', render: render_body, render_type: render_type_body, character: 'bx lr'}
        bodies[owner] = instruction
        return '\n\n'.join(f'{index:04x} <{name}>:\n {index:x}: 0000 {body}'
                            for index, (name, body) in enumerate(bodies.items()))

    audit_filter_recurrences(assembly('vmul.f32 s0, s1, s2'))
    audit_filter_recurrences(assembly('vmul.f32 s0, s1, s2', owner=character))
    observer_call = assembly('bl 40 <slate::timing_record_filter_resets(unsigned long)>', owner=character)
    audit_filter_recurrences(observer_call, timing_profile=True)
    observer_tail = assembly('b.w 40 <slate::timing_record_filter_resets(unsigned long)>', owner=character)
    audit_filter_recurrences(observer_tail, timing_profile=True)
    checks = reject(lambda: audit_filter_recurrences(observer_call), 'unprepared call')
    checks += reject(lambda: audit_filter_recurrences(observer_tail), 'unprepared call')
    for owner in (utility, render, render_type, character):
        for instruction in ('vdiv.f32 s0, s1, s2', 'vadd.f64 d0, d1, d2',
                            'b.w 40 <__aeabi_fdiv>', 'bl 40 <sinf>', 'mov pc, r3'):
            checks += reject(lambda: audit_filter_recurrences(assembly(instruction, owner=owner)),
                             'recurrence contains')
    checks += reject(lambda: audit_filter_recurrences(
        assembly('bl 40 <sinf>', owner=render_type, render_type_body='bl 40 <sinf>')), 'unprepared call')
    checks += reject(lambda: audit_filter_recurrences(assembly(
        'bx lr', render_body='bl 20 <%s>' % character)), 'unprepared call')
    checks += reject(lambda: audit_filter_recurrences(''), 'discarded')
    print(f'PASS filter recurrence audit: {checks} rejection checks')


def test_sub_source_recurrence_rejections():
    render_symbol = ('slate::SubSource::render(slate::SubSourceSpan const&, slate::PhaseIncrementSpan const&, '
                     'slate::RowHint const&, float*, slate::DirectLane*)')
    render = f'0000 <{render_symbol}>:\n'
    prepared_symbol = ('bool slate::SubSource::render_prepared<true>(slate::SubSourceSpan const&, '
                       'slate::PhaseIncrementSpan const&, float*, float*, '
                       'slate::RowBlendOf<slate::PackedSawRow> const&)')
    steady_symbol = ('void slate::SubSource::render_full_row<true, false, true>(slate::SubSourceSpan const&, '
                     'float*, unsigned short, unsigned short, slate::PhaseIncrementSpan const&, '
                     'slate::PhaseIncrementCursor&, slate::PackedSawRow const&)')
    fading_symbol = ('void slate::SubSource::render_full_row_fade<false, true>(slate::SubSourceSpan const&, '
                     'float*, unsigned short, unsigned short, slate::PhaseIncrementSpan const&, '
                     'slate::PhaseIncrementCursor&, slate::RowBlendOf<slate::PackedSawRow> const&)')
    prepared = f'0010 <{prepared_symbol}>:\n'
    steady_full = f'0020 <{steady_symbol}>:\n'
    fading = f'0040 <{fading_symbol}>:\n'
    spans = (prepared, steady_full, fading)
    def assembly(instruction, target=render):
        return '\n\n'.join(header + ' 0: 0000 ' + (instruction if header == target else 'bx lr')
                           for header in (render, *spans)) + '\n'
    audit_sub_source_recurrence(assembly('vmul.f32 s0, s1, s2'))
    probe = 'bl 40 <slate::ProfileProbe::ProfileProbe(slate_timing_scope, unsigned short)>'
    audit_sub_source_recurrence(assembly(probe), timing_profile=True)
    reject(lambda: audit_sub_source_recurrence(assembly(probe)), 'unprepared call')
    reject(lambda: audit_sub_source_recurrence(assembly(probe, steady_full), timing_profile=True), 'unprepared call')
    for instruction in (
        f'b.n 8 <{render_symbol}+0x8>',
        f'beq.w 8 <{render_symbol}+0x8>',
        f'cbnz r0, 8 <{render_symbol}+0x8>',
        f'cbz r0, 8 <{render_symbol}+0x8>',
        f'b.w 10 <{prepared_symbol}>',
        f'bl 20 <{steady_symbol}>',
        'bx lr', 'bxeq lr', 'mov pc, lr', 'pop {r4, pc}', 'ldmia.w sp!, {r4, pc}',
        'ldr.w pc, [sp], #4',
    ):
        audit_sub_source_recurrence(assembly(instruction))
    audit_sub_source_recurrence(assembly(f'bl 20 <{steady_symbol}>', prepared))
    checks = 0
    for instruction, rule in (
        ('vdiv.f32 s0, s1, s2', 'division'),
        ('sdiv r0, r1, r2', 'division'),
        ('vfma.f32 s0, s1, s2', 'fused'),
        ('bl 0 <__aeabi_dmul>', 'unprepared call'),
        ('blne 20 <sinf>', 'unprepared call'),
        ('blx r3', 'indirect dispatch'),
        ('bx r3', 'indirect dispatch'),
        ('bxeq r3', 'indirect dispatch'),
        ('b.w 20 <__aeabi_fdiv>', 'unprepared call'),
        ('b.n 20 <__aeabi_dmul>', 'unprepared call'),
        ('b 20 <sinf>', 'unprepared call'),
        ('beq.w 20 <sinf>', 'unprepared call'),
        ('cbnz r0, 20 <sinf>', 'unprepared call'),
        ('mov pc, r3', 'indirect dispatch'),
        ('mov.w pc, r3', 'indirect dispatch'),
        ('ldr pc, [r3]', 'indirect dispatch'),
        ('ldmia r3!, {r4, pc}', 'indirect dispatch'),
        ('tbb [pc, r3]', 'indirect dispatch'),
        ('b.w 20', 'unprepared call'),
    ):
        for target in (render, *spans):
            checks += reject(lambda: audit_sub_source_recurrence(assembly(instruction, target)), rule)
    checks += reject(lambda: audit_sub_source_recurrence(''), 'discarded')
    audit_sub_source_recurrence(assembly('bx lr'))
    duplicated = assembly('bx lr') + '\n' + fading.replace('0040', '0050') + ' 10: 0000 bx lr\n'
    checks += reject(lambda: audit_sub_source_recurrence(duplicated), 'duplicated')
    print(f'PASS SUB recurrence audit: {checks} rejection checks')


def test_configuration_options():
    checks = 0
    for flag in ('-std=c++20', '-mfloat-abi=soft', '-fexceptions', '-frtti', '-ffp-contract=fast',
                 '-ffast-math', '-funsafe-math-optimizations', '-Ofast', '-ffinite-math-only',
                 '-fno-signed-zeros', '-fassociative-math', '-freciprocal-math'):
        config = p.configuration()
        config['compileFlags'].append(flag)
        checks += reject(lambda: p.validate_configuration(config), 'override the locked')
    for flag in ('-O', '-O2', '-O3', '-Os', '-Ofast'):
        config = p.configuration()
        checks += reject(lambda: p.validate_configuration(config, [flag]), 'override the locked')
        config = p.configuration()
        config['compileFlags'].append(flag)
        checks += reject(lambda: p.validate_configuration(config), 'override the locked')
    for image in p.IMAGES:
        for language in p.LANGUAGES:
            for value in ('-O', '-Ofast', '-O2 -O3'):
                config = p.configuration()
                config['imageOptimization'][image][language] = value
                checks += reject(lambda: p.validate_configuration(config), 'one locked optimization level')
    for flag in ('-fno-fast-math', '-fno-finite-math-only', '-fsigned-zeros',
                 '-fno-associative-math', '-fno-reciprocal-math', '-fno-omit-frame-pointer'):
        config = p.configuration()
        if flag not in config['compileFlags']:
            config['compileFlags'].append(flag)
        p.validate_configuration(config)
    config = p.configuration()
    p.validate_configuration(config, toolchain.load_lock()['commonCompileFlags'])
    for image in p.IMAGES:
        for language in p.LANGUAGES:
            optimization = config['imageOptimization'][image][language]
            flags = p.image_compile_flags(image, language)
            if [flag for flag in flags if flag.startswith('-O')] != [optimization]:
                raise RuntimeError(f'{image} {language} has an incomplete optimization profile')
    return checks


def expected_vector_order():
    fixture = ROOT / "tests/fixtures/target/stm32f405_vectors.txt"
    entries = []
    for line in fixture.read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        slot, symbol = line.split()
        if int(slot) != len(entries):
            raise RuntimeError(f"{fixture}: nonsequential vector slot {slot}")
        entries.append(None if symbol == "-" else symbol)
    if len(entries) != 98:
        raise RuntimeError(f"{fixture}: expected all 98 F405 vector slots")
    return entries


def verify_vector_order(actual, expected):
    if len(actual) != len(expected):
        raise RuntimeError("F405 vector order: incorrect slot count")
    for slot, (binding, required) in enumerate(zip(actual, expected)):
        if binding != required:
            raise RuntimeError(f"F405 vector order: slot {slot}: expected {required}, got {binding}")


def verify_linked_vectors(image, directory, expected):
    name = f"slate_{image}"
    symbols = {}
    for line in toolchain.run([toolchain.tool("SLATE_ARM_NM"), "--defined-only", directory / f"{name}.elf"], capture=True).splitlines():
        parts = line.split()
        if len(parts) == 3:
            symbols[parts[2]] = int(parts[0], 16)
    vectors = struct.unpack_from("<" + "I" * len(expected), (directory / f"{name}.bin").read_bytes())
    for slot, (word, binding) in enumerate(zip(vectors, expected)):
        required = 0 if binding is None else symbols[binding]
        if slot and binding is not None:
            required |= 1
        if word != required:
            raise RuntimeError(f"{image}: F405 linked vector slot {slot}: expected {binding}")


def test_fp64_rejections():
    checks = 0
    path = Path('firmware/application/arithmetic.cpp')
    for source in ('double f(double x) { return x; }', 'long double value;',
                   '_Float64 value;', '_Float32x value;', '__float128 value;',
                   'typedef float wide __attribute__((mode(DF)));',
                   'typedef float wide __attribute__((__mode__(__DF__)));',
                   'constexpr double constant = 1;', 'float f(float x) { return x + 0.5; }',
                   '#define FRACTION 0x1p-2\nfloat value = FRACTION;'):
        checks += reject(lambda: policy.inspect_source(path, source), 'FP64')
    policy.inspect_source(path, 'constexpr float fraction = 0.5f; float f(float x) { return x * fraction; }')
    for timing in (False, True):
        for label, source in (
                ('arithmetic', 'double fp64(double x) { return x * x + x; }'),
                ('conversion', 'double fp64(float x) { return (double)x; }'),
                ('wide', 'long double fp64(long double x) { return x / x; }'),
                ('library', 'extern double floor(double); double fp64(double x) { return floor(x); }')):
            case = ROOT / 'build/production-tests' / ('fp64-timing-' if timing else 'fp64-normal-') / label
            obj = compile_fixture(case, source, ('-DSLATE_TIMING=1',) if timing else ())
            checks += reject(lambda: p.audit_object(obj), 'forbidden runtime symbol')
        case = ROOT / 'build/production-tests' / ('promotion-timing' if timing else 'promotion-normal')
        case.mkdir(parents=True, exist_ok=True)
        source = case / 'promotion.c'
        source.write_text('float implicit_promotion(float x) { return x + 0.5; }\n')
        try:
            toolchain.run([toolchain.tool('SLATE_ARM_GCC'), *toolchain.arm_flags('cFlags'),
                *toolchain.load_lock()['commonCompileFlags'], *p.image_compile_flags('application', 'c'),
                *(['-DSLATE_TIMING=1'] if timing else []), '-c', source, '-o', case / 'promotion.o'], capture=True)
        except RuntimeError as error:
            if 'double-promotion' not in str(error): raise
            checks += 1
        else:
            raise AssertionError('implicit FP64 promotion compiled')
    for symbol in ('__aeabi_dadd', '__aeabi_dmul', '__aeabi_f2d', '__aeabi_ui2d', '__aeabi_ul2d',
                   '__aeabi_cdcmpeq', '__adddf3', '__extendsfdf2', '__truncdfsf2', 'floor', 'round', 'powl',
                   'ilogb', 'lrint', 'lround', 'llrint', 'llround', 'scalbln', 'nexttoward', 'nan'):
        assert p.ELF_FORBIDDEN_SYMBOLS.search(symbol), symbol
    print(f'PASS production binary32/integer policy: {checks} source, promotion and ARM object rejections')


def run():
    test_fp64_rejections()
    test_prepare_build_checks_shared_inputs_once()
    test_preparation_owner_scopes()
    test_fresh_build_skips_immediate_identity_recheck()
    test_image_source_identity_scope()
    test_incremental_build_preserves_audits()
    test_posix_production_edge_policy()
    test_sub_pitch_arm_link()
    test_sub_source_arm_link()
    test_sub_runtime_arm_images()
    test_sub_source_recurrence_rejections()
    test_gain_output_recurrence_inlining()
    test_filter_recurrence_rejections()
    directory = ROOT / "build" / "production-tests"
    directory.mkdir(parents=True, exist_ok=True)
    checks = test_configuration_options()
    from slate_tools.checks.host_tests import build_targets
    build_targets("section_memory")
    executable = ROOT / "build" / "host-tests" / ("section_memory" + toolchain.host_executable_suffix())
    toolchain.run([executable])
    expected_vectors = expected_vector_order()
    verify_vector_order(["__slate_stack_top__", "Reset_Handler", *p.vector_bindings()], expected_vectors)
    for image in p.IMAGES:
        verify_linked_vectors(image, p.BUILD, expected_vectors)
    # Swap valid IRQ names in an isolated definition: weak aliases can have
    # identical addresses, so the symbolic order must also be checked.
    definition = (ROOT / "firmware/platform/vectors.def").read_text()
    swapped = definition.replace("USART1_IRQHandler", "SWAPPED_IRQHandler").replace(
        "USART2_IRQHandler", "USART1_IRQHandler").replace("SWAPPED_IRQHandler", "USART2_IRQHandler")
    mutated_definition = directory / "swapped_vectors.def"
    mutated_definition.write_text(swapped)
    checks += reject(lambda: verify_vector_order(
        ["__slate_stack_top__", "Reset_Handler", *p.vector_bindings(mutated_definition)], expected_vectors),
        "expected USART1_IRQHandler, got USART2_IRQHandler")
    original = (p.BUILD / "compile_commands.json").read_bytes()

    def rejects_commands(entries):
        with patch.object(p, "read_json", return_value=entries):
            return reject(p._audit_commands, "production compiler/profile mismatch")

    for old, new in (("-std=c11", "-std=c99"), ("-mfloat-abi=hard", "-mfloat-abi=soft"),
                     ("-fno-exceptions", "-fexceptions"), ("-fno-rtti", "-frtti")):
        entries = json.loads(original)
        entry = next(e for e in entries if old in e["command"])
        entry["command"] = entry["command"].replace(old, new)
        checks += rejects_commands(entries)
    entries = json.loads(original)
    entry = next(e for e in entries if e["file"].endswith(".cpp"))
    includes = [part for part in compile_commands.compile_arguments(entry) if part.startswith("-I")]
    if len(includes) < 2:
        raise RuntimeError("production include-order fixture requires two include directories")
    first, second = includes[:2]
    entry["command"] = entry["command"].replace(first, "INCLUDE_SWAP", 1).replace(second, first, 1).replace(
        "INCLUDE_SWAP", second, 1)
    checks += rejects_commands(entries)
    commands = toolchain.run([toolchain.tool("SLATE_NINJA"), "-C", p.BUILD, "-t", "commands"], capture=True)
    for image in p.IMAGES:
        name = f"slate_{image}"
        line = next(line for line in commands.splitlines() if f" -o {name}.elf" in line)
        if os.name == "nt":
            tail = line.split(' /C "cd . && ', 1)[1].split(" && ", 1)[1].strip()
            for old, new in (("-O binary", "-O ihex"), ("-O binary", "--strip-all -O binary")):
                checks += reject(lambda: p._audit_conversion_commands(name, tail.replace(old, new, 1)),
                                 "unexpected conversion command")
        else:
            edge = p._parse_posix_production_edge(name, line)
            for mutation in (
                    [edge[1], edge[0]],
                    [edge[1] + ["--strip-all"], edge[2]],
                    [edge[2], edge[1]],
                    [edge[1], edge[1]]):
                checks += reject(lambda mutation=mutation: p._audit_conversion_commands(name, mutation),
                                 "unexpected conversion command")
    for source, rule in (
        ("void f(void) { malloc(1); }", "allocation"), ("void f() { new int; }", "allocation"),
        ("void f() { throw 1; }", "exceptions"), ("void f() { typeid(int); }", "RTTI"),
        ('#include <vector>', "allocating runtime"), ('#include "stm32f4xx.h"', "device header"),
        ("void oversample();", "non-native DSP rate"),
        ('const char *url = "http://"; void f() { malloc(1); }', "allocation"),
        ('void f() { mal\\\nloc(1); }', "allocation"),
    ):
        checks += reject(lambda: policy.inspect_source(Path("firmware/application/mutation.cpp"), source), rule)
    dependency_root = directory / "dependency_fixture"
    headers = dependency_root / "firmware" / "application"
    headers.mkdir(parents=True, exist_ok=True)
    (headers / "a.h").write_text('#include "b.h"\n')
    (headers / "b.h").write_text('#include "a.h"\n')
    checks += reject(lambda: policy.check(dependency_root), "cyclic production dependency")
    for section in (".preinit_array", ".init_array", ".fini_array", ".ctors", ".dtors", ".init", ".fini", ".eh_frame"):
        case = directory / ("forbidden" + section.replace(".", "_"))
        obj = compile_fixture(case, f'const unsigned char entry[4] __attribute__((section("{section}"))) = {{0}};')
        checks += reject(lambda: p.audit_object(obj), "forbidden initialization")
        link_fixture("application", case, obj, rejection="forbidden initialization")
        checks += 1
    for section in (".debug_frame", ".debug_line_str"):
        case = directory / ("allocated" + section.replace(".", "_"))
        obj = compile_fixture(case, f'const unsigned char debug_metadata[4] __attribute__((section("{section}"))) = {{0}};')
        for image in p.IMAGES:
            link_fixture(image, case, obj, ("debug_metadata",), rejection="allocatable metadata sections")
            checks += 1
    soft = compile_fixture(directory / "soft_abi", "void incompatible(void) {}", ("-mfloat-abi=soft",))
    checks += reject(lambda: p.audit_object(soft), "lacks")
    for image in p.IMAGES:
        case = directory / image / "ram_sections"
        roots = ("primary", "cleared", "secondary", "secondary_cleared", "core", "core_cleared", "preserved")
        source = ('unsigned char primary = 0x12; unsigned char cleared;\n'
                  'unsigned char secondary __attribute__((section(".sram2_data"))) = 0x34;\n'
                  'unsigned char secondary_cleared __attribute__((section(".sram2_bss")));\n'
                  'unsigned char core __attribute__((section(".ccm"))) = 0x56;\n'
                  'unsigned char core_cleared __attribute__((section(".ccm_bss")));\n'
                  'unsigned char preserved __attribute__((section(".noinit")));')
        obj = compile_fixture(case, source)
        link_fixture(image, case, obj, roots)
        baseline = image_artifacts.inspection(image)["ram_used_bytes"]
        fixture_bytes = {"sram1": 3, "sram2": 2, "ccm": 2}
        expected_ram = {bank: baseline[bank] + added for bank, added in fixture_bytes.items()}
        if p.audit_image(image, case)["ram_used_bytes"] != expected_ram:
            raise RuntimeError("populated fixture lost RAM ownership")
        reservation = p._layout()["reservations"][0]
        stack = next(s for s in p._layout()["stacks"] if s["image_name"] == image)
        for section, address, rule in ((".sram2_bss", reservation["start_address"], "SRAM2"),
                                       (".noinit", stack["start_address"], "SRAM1")):
            link_fixture(image, case, obj, roots, (f"-Wl,--section-start={section}={address:#x}",), rule)
            checks += 1
        flash = next(r for r in p._layout()["regions"] if r["name"] == image)
        case = directory / image / "overflow"
        obj = compile_fixture(case, f'const unsigned char overflow[{flash["size_bytes"] + 1}] = {{1}};')
        link_fixture(image, case, obj, ("overflow",), rejection="FLASH")
        checks += 1
        case = directory / image / "override"
        obj = compile_fixture(case, '#include "image.h"\nvoid USART2_IRQHandler(void) { slate_platform_halt(); }')
        link_fixture(image, case, obj)
        p.audit_image(image, case)
        verify_linked_vectors(image, case, expected_vectors)
        for label, source, root in (("allocation", "void *malloc(unsigned n) { (void)n; return (void *)0; }", "malloc"),
                                   ("guard", "int __cxa_guard_acquire(void *p) { (void)p; return 0; }", "__cxa_guard_acquire")):
            case = directory / image / label
            obj = compile_fixture(case, source)
            checks += reject(lambda: p.audit_object(obj), "forbidden runtime symbol")
            link_fixture(image, case, obj, (root,))
            checks += reject(lambda: p.audit_image(image, case), "forbidden runtime symbol")
        for label, offset, value, rule in (("stack", 0, reservation["start_address"], "invalid vector"),
                                          ("reset", 4, flash["start_address"], "invalid vector"),
                                          ("reserved", 28, flash["start_address"] | 1, "incorrect vector binding")):
            case = directory / image / label
            copy_image(image, case)
            binary = case / f"slate_{image}.bin"
            data = bytearray(binary.read_bytes())
            struct.pack_into("<I", data, offset, value)
            binary.write_bytes(data)
            checks += reject(lambda: p.audit_image(image, case), rule)
        case = directory / image / "corrupt_payload"
        copy_image(image, case)
        binary = case / f"slate_{image}.bin"
        data = bytearray(binary.read_bytes())
        data[-1] ^= 1
        binary.write_bytes(data)
        checks += reject(lambda: p.audit_image(image, case), "bin differs from ELF")
        case = directory / image / "missing_abi"
        copy_image(image, case)
        elf = case / f"slate_{image}.elf"
        toolchain.run([toolchain.tool("SLATE_ARM_OBJCOPY"), "--remove-section=.ARM.attributes", elf])
        checks += reject(lambda: p.audit_image(image, case), "lacks")
        case = directory / image / "elf_float_abi"
        copy_image(image, case)
        elf = case / f"slate_{image}.elf"
        data = bytearray(elf.read_bytes())
        # ELF32 test vector: e_flags offset and ARM soft/hard-float ABI bits.
        flags = struct.unpack_from("<I", data, 36)[0]
        struct.pack_into("<I", data, 36, (flags & ~0x400) | 0x200)
        elf.write_bytes(data)
        checks += reject(lambda: p.audit_image(image, case), "wrong ELF header float ABI")
    print(f"PASS production: startup memory boundaries, F405 vectors, both-image IRQ overrides/populated RAM; {checks} rejection checks")
