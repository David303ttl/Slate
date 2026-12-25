# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Regression checks for the public Python command and the PowerShell wrapper."""

from __future__ import annotations

import ast
from concurrent.futures import Future
import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import ModuleType
from unittest.mock import patch

from slate_tools.command_contract import DEVICE_TASK_SET
from slate_tools.common.paths import ROOT
from slate_tools.environment import SETUP_COMMAND


def _test_development_task_boundaries() -> None:
    from slate_tools import contract
    from slate_tools.checks import host_tests
    calls = []
    preparation = object()
    with contextlib.ExitStack() as patches:
        def replace(owner, name, label, result=None):
            return patches.enter_context(patch.object(owner, name,
                side_effect=lambda *args, **kwargs: calls.append((label, args, kwargs)) or result))
        replace(contract.production, "check_build_inputs", "inputs")
        replace(contract.production, "prepare_build", "prepare", preparation)
        replace(contract.production, "build", "build")
        replace(contract.qualification, "run", "qualification")
        replace(contract, "_runtime_tests", "runtime")
        replace(host_tests, "run_target", "focused")
        replace(contract, "_verify_normal_application", "verify-normal-application")
        replace(contract, "_verify_bootloader", "verify-bootloader")
        replace(contract, "_verify_timing", "verify-timing")
        replace(contract, "_verify_assets", "verify-assets")
        replace(contract, "_generate_banks", "generate-banks")
        replace(contract, "_prepare_bank", "prepare-bank")
        replace(contract, "_verify_capture", "verify-capture")
        replace(contract, "_verify_editor", "verify-editor")
        from slate_tools.build import manager_package
        replace(manager_package, "package", "package-manager")
        from slate_tools.guide import render as guide_render
        replace(guide_render, "build", "build-quickstart")
        replace(guide_render, "build_all", "build-docs")
        from slate_tools.build import release_package
        replace(release_package, "pack", "pack-release")
        regressions = replace(contract, "_verify_all_regressions", "verify-all-regressions")
        replace(contract.commands, "record_verification", "receipt")
        tasks = ("test", "build", "build-timing", "package-manager", "build-quickstart", "build-docs", "pack-release",
                 "verify", "verify-timing", "verify-assets", "generate-banks", "prepare-bank",
                 "verify-capture", "verify-editor", "verify-all")
        for task in tasks:
            calls.clear()
            if task == "prepare-bank":
                argv = [task, "--source", "fixture.json", "--min-distance", "0"]
            else:
                argv = [task]
            request = contract.parser("fixture", public=True).parse_args(argv)
            assert contract.dispatch(request) == 0
            labels = [name for name, _, _ in calls]
            if task == "test":
                assert labels == ["inputs", "runtime"]
                assert calls[-1][2] == {}
            elif task in ("build", "build-timing"):
                assert labels == ["build"]
                assert calls[0][2] == dict(timing=task == "build-timing")
            elif task in ("package-manager", "build-quickstart", "build-docs", "pack-release"):
                assert labels == [task]
            elif task == "verify-all":
                assert labels == ["qualification", "verify-capture", "verify-editor", "verify-normal-application",
                                  "verify-all-regressions", "verify-bootloader", "verify-timing",
                                  "verify-assets", *("receipt",) * 7]
                assert calls[0][1] == ("verify",)
                assert calls[1][2] == {}
                assert calls[2][2] == {}
                assert calls[3][2] == {}
                assert [call[2]["profile"] for call in calls[-7:]] == [
                    "normal", "bootloader", "timing",
                    "wavetable", "preset-bank", "capture", "editor"]
            elif task == "verify":
                assert labels == ["verify-normal-application", "verify-bootloader", "receipt", "receipt"]
                assert [call[2]["profile"] for call in calls[-2:]] == ["normal", "bootloader"]
            elif task == "verify-assets":
                assert labels == ["verify-assets", "receipt", "receipt"]
                assert [call[2]["profile"] for call in calls[-2:]] == ["wavetable", "preset-bank"]
            elif task in ("generate-banks", "prepare-bank"):
                assert labels == [task]
                if task == "prepare-bank":
                    assert calls[0][1][0].source == Path("fixture.json") and request.min_distance == 0
            else:
                profile = task.removeprefix("verify-") if task != "verify" else "normal"
                assert labels == ["verify-" + profile, "receipt"]
                assert calls[-1][2] == {"profile": profile}
        calls.clear()
        request = contract.parser("fixture", public=True).parse_args(["test", "--target", "usb"])
        assert contract.dispatch(request) == 0
        assert calls == [("focused", ("usb",), {})]
        calls.clear()
        request = contract.parser("fixture", public=True).parse_args(["verify-all"])
        regressions.side_effect = RuntimeError("fixture final suite failed")
        with contextlib.redirect_stderr(io.StringIO()):
            assert contract.dispatch(request) == 1
        assert not any(name == "receipt" for name, _, _ in calls)
        failed = Future()
        failed.set_exception(RuntimeError("fixture pooled suite failed"))
        calls.clear()
        request = contract.parser("fixture", public=True).parse_args(["verify-assets"])
        with patch.dict(contract._suites, {"fixture": failed}), patch("slate_tools.build.parallel.cancel") as cancel, \
                contextlib.redirect_stderr(io.StringIO()):
            assert contract.dispatch(request) == 1
            cancel.assert_called_once_with()
        assert [name for name, _, _ in calls] == ["verify-assets"]
    print("PASS development tasks: incremental builds, scoped tests, verification and failure-before-receipt")


def _public_module():
    tools_directory = str(ROOT / "tools")
    if tools_directory not in sys.path:
        sys.path.insert(0, tools_directory)
    import slate
    return slate


def _test_dispatch_contract() -> None:
    slate = _public_module()
    forwarded = []
    contract = ModuleType("slate_tools.contract")
    original_argv = sys.argv
    original_values = list(sys.argv)

    def fake_dispatch(arguments) -> int:
        if sys.argv is not original_argv or sys.argv != original_values:
            raise RuntimeError("task dispatch mutated process arguments")
        forwarded.append(vars(arguments).copy())
        return 37

    contract.dispatch = fake_dispatch
    cases = (
        ["service-bootloader", "--hardware-boot", "--worker-directory", "build/hardware/fixture"],
        ["exit-rom-dfu", "--session",
         "20260101T000000Z-0123456789abcdef0123456789abcdef"],
        ["flash-application", "--profile", "timing"],
        ["measure-runtime", "--midi-port", "Slate", "--din-port", "DIN test"],
        ["prepare-bank", "--source", "fixture.json", "--project", "4", "--bank", "3", "--min-distance", "0", "--replace"],
    )
    for argv in [[task] for task in slate.TASKS] + list(cases):
        public = slate.parser("fixture", public=True).parse_args(argv)
        internal = slate.parser("fixture", public=False).parse_args(["--task", *argv])
        assert vars(public) == vars(internal)
    with patch.dict(sys.modules, {"slate_tools.contract": contract}):
        for argv in cases:
            arguments = slate.parser("fixture", public=True).parse_args(argv)
            expected = vars(arguments).copy()
            if slate._dispatch(arguments) != 37 or forwarded[-1] != expected:
                raise RuntimeError("task dispatch changed arguments or exact exit code")
        with patch.object(contract, "dispatch", side_effect=RuntimeError("fixture failure")):
            try:
                slate._dispatch(arguments)
            except RuntimeError:
                pass
            else:
                raise RuntimeError("task dispatch swallowed failure")
    if sys.argv is not original_argv or sys.argv != original_values:
        raise RuntimeError("failed dispatch mutated process arguments")

    calls = []
    environment_calls = []
    with patch.object(slate, "validate_environment",
                         side_effect=lambda **kwargs: environment_calls.append(kwargs) or {}), \
            patch.object(slate, "_dispatch", side_effect=lambda args: calls.append(vars(args).copy()) or 0):
        for task in slate.TASKS:
            argv = [task]
            if task == "service-bootloader":
                argv.append("--hardware-boot")
            if task == "prepare-bank":
                argv += ["--source", "fixture.json"]
            if slate.main(argv) != 0:
                raise RuntimeError(f"public command did not forward {task!r}")
    if [call["task"] for call in calls] != list(slate.ALL_TASKS):
        raise RuntimeError("public command task list differs from the internal contract")
    if environment_calls != [{"task": task} for task in slate.ALL_TASKS]:
        raise RuntimeError("public command did not scope environment validation to each task")
    if "serial" in calls[-1] or not calls[-1]["hardware_boot"]:
        raise RuntimeError("public command retained serial selection or lost service arguments")

    for task in DEVICE_TASK_SET:
        for public, argv in ((True, [task, "--serial", "fixture123"]),
                             (False, ["--task", task, "--serial", "fixture123"])):
            with contextlib.redirect_stderr(io.StringIO()):
                try:
                    slate.parser("fixture", public=public).parse_args(argv)
                except SystemExit as error:
                    if error.code != 2:
                        raise RuntimeError(f"removed serial option changed parse exit for {task}: {error.code}") from error
                else:
                    interface = "public" if public else "worker"
                    raise RuntimeError(f"{interface} parser for device task {task!r} still accepts --serial")

    with contextlib.redirect_stderr(io.StringIO()):
        try:
            slate.main(["unknown"])
        except SystemExit as error:
            if error.code != 2:
                raise RuntimeError(f"unknown task exit code changed: {error.code}") from error
        else:
            raise RuntimeError("unknown public task was accepted")
    print("PASS Python command: task forwarding, device arguments and exact exit propagation")


def _run_cli(python: str, arguments: list[str], environment: dict[str, str]) -> subprocess.CompletedProcess:
    return subprocess.run([python, "-I", "-S", str(ROOT / "tools" / "slate.py"), *arguments],
                          cwd=ROOT, env=environment, text=True, capture_output=True, check=False)


def _run_without_toolchain(arguments: list[str], injected: dict[str, str]) -> subprocess.CompletedProcess:
    """Run the public command against an empty toolchain directory."""
    python = os.environ.get("SLATE_PYTHON", sys.executable)
    with tempfile.TemporaryDirectory(prefix="slate empty toolchain ") as temporary:
        environment = dict(os.environ)
        environment["SLATE_TOOLCHAIN_DIR"] = temporary
        environment.update(injected)
        return _run_cli(python, arguments, environment)


def _test_missing_toolchain_and_ambient_scrub() -> None:
    injected = ("CFLAGS", "CXXFLAGS", "LDFLAGS", "GCC_EXEC_PREFIX", "CPATH", "CMAKE_PROJECT_INCLUDE")
    result = _run_without_toolchain(["check"], {name: "injected" for name in injected})
    output = result.stdout + result.stderr
    if result.returncode == 0 or "is not installed" not in output or SETUP_COMMAND not in output:
        raise RuntimeError(f"a missing toolchain did not direct the user to setup: {output}")
    if f"ignoring inherited build variables: {', '.join(injected)}" not in output:
        raise RuntimeError(f"inherited compiler and CMake variables were not scrubbed: {output}")
    print("PASS Python command process: a missing toolchain points to setup; inherited build variables are scrubbed")


def _test_device_worker_import() -> None:
    python = os.environ.get("SLATE_PYTHON", sys.executable)
    result = subprocess.run([python, "-E", "-S", str(ROOT / "tools" / "run.py"),
                             "--task", "unknown"], cwd=ROOT, text=True,
                            capture_output=True, check=False)
    if result.returncode != 2 or "invalid choice" not in result.stderr:
        raise RuntimeError(f"isolated device worker cannot import its task contract: "
                           f"{result.stdout}{result.stderr}")
    print("PASS isolated device worker: task contract import and argument rejection")


def _test_startup_import_isolation() -> None:
    python = os.environ.get("SLATE_PYTHON", sys.executable)
    with tempfile.TemporaryDirectory(prefix="slate Python isolation ") as temporary:
        hostile = Path(temporary) / "hostile"
        hostile.mkdir()
        marker = Path(temporary) / "injected-module-executed.txt"
        (hostile / "argparse.py").write_text(
            f"from pathlib import Path\nPath({str(marker)!r}).write_text('executed', encoding='utf-8')\n"
            "raise RuntimeError('injected argparse module executed')\n", encoding="utf-8")
        environment = dict(os.environ)
        environment["PYTHONPATH"] = str(hostile)
        environment["SLATE_TOOLCHAIN_DIR"] = temporary
        result = subprocess.run([python, str(ROOT / "tools" / "slate.py"), "check"], cwd=ROOT,
                                env=environment, text=True, capture_output=True, check=False)
        output = result.stdout + result.stderr
        if result.returncode == 0 or marker.exists() or "is not installed" not in output:
            raise RuntimeError(f"public command did not isolate application imports: exit={result.returncode}, "
                               f"marker={marker.exists()}, output={output}")
    print("PASS Python command startup: hostile PYTHONPATH modules are excluded before application imports")


def _test_plain_invocation_process_contract() -> None:
    python = os.environ.get("SLATE_PYTHON", sys.executable)
    with tempfile.TemporaryDirectory(prefix="slate Ωżółć command path with spaces ") as temporary:
        root = Path(temporary)
        tools = root / "tools"
        common = tools / "slate_tools" / "common"
        common.mkdir(parents=True)
        (tools / "slate_tools" / "__init__.py").write_text("", encoding="utf-8")
        (tools / "slate_tools" / "common" / "__init__.py").write_text("", encoding="utf-8")
        shutil.copyfile(ROOT / "tools" / "slate_tools" / "command_contract.py",
                        tools / "slate_tools" / "command_contract.py")
        (common / "paths.py").write_text(f"from pathlib import Path\nROOT = Path({str(root)!r})\n", encoding="utf-8")
        (tools / "slate_tools" / "environment.py").write_text(
            "def pinned_python(): return None\n"
            "def validate_environment(task): return {}\n", encoding="utf-8")
        (tools / "slate_tools" / "contract.py").write_text("def dispatch(arguments): return 37\n", encoding="utf-8")
        shutil.copyfile(ROOT / "tools" / "slate.py", tools / "slate.py")
        environment = dict(os.environ)
        environment.pop("PYTHONPATH", None)
        environment.pop("PYTHONHOME", None)

        unknown = subprocess.run([python, str(tools / "slate.py"), "unknown task"], cwd=root,
                                 env=environment, text=True, capture_output=True, check=False)
        if unknown.returncode != 2 or "invalid choice" not in (unknown.stdout + unknown.stderr):
            raise RuntimeError(f"plain Python invocation changed unknown-task exit: {unknown.returncode}; "
                               f"{unknown.stdout}{unknown.stderr}")

        forwarded = subprocess.run([python, str(tools / "slate.py"), "doctor"], cwd=root,
                                   env=environment, text=True, capture_output=True, check=False)
        if forwarded.returncode != 37:
            raise RuntimeError(f"plain Python invocation changed child exit 37 to {forwarded.returncode}: "
                               f"{forwarded.stdout}{forwarded.stderr}")
    print("PASS Python command process: ASCII, non-ASCII and spaced paths; exact 37 exit propagation")


def _test_powershell_wrapper() -> None:
    if os.name != "nt":
        return
    system_root = Path(os.environ.get("SystemRoot", r"C:\Windows"))
    hosts = [system_root / "System32" / "WindowsPowerShell" / "v1.0" / "powershell.exe"]
    pwsh = shutil.which("pwsh")
    if pwsh:
        hosts.append(Path(pwsh))
    available = [host for host in hosts if host.is_file()]
    if not available:
        print("NOT RUN PowerShell wrapper: no supported PowerShell host is installed")
        return

    for host in available:
        with tempfile.TemporaryDirectory(prefix="slate wrapper ") as temporary:
            root = Path(temporary)
            (root / "environment").mkdir()
            wrapper = root / "slate.ps1"
            shutil.copyfile(ROOT / "tools/slate.ps1", wrapper)
            (root / "environment" / "toolchain.lock.json").write_text(
                json.dumps({"platforms": {"windows-x86_64": {"toolPaths": {"python": "python.cmd"}, "packages": []}}}),
                encoding="utf-8")
            toolchain = root / "toolchain"
            toolchain.mkdir()
            record = root / "arguments.txt"
            environment = dict(os.environ)
            environment["SLATE_TOOLCHAIN_DIR"] = str(toolchain)

            missing = subprocess.run([str(host), "-NoProfile", "-File", str(wrapper), "doctor"],
                                     cwd=ROOT, env=environment, text=True, capture_output=True, check=False)
            if missing.returncode == 0 or "slate.ps1 setup" not in missing.stdout + missing.stderr:
                raise RuntimeError(f"wrapper ran without a pinned Python under {host}: {missing.stdout}{missing.stderr}")

            (toolchain / "python.cmd").write_text(
                f"@echo off\r\necho %* > \"{record}\"\r\nexit /b 37\r\n", encoding="utf-8")
            for arguments, expected in (
                (["service-bootloader", "--hardware-boot"], ("-I", "-S", "slate.py", "service-bootloader", "--hardware-boot")),
                (["flash-application", "--profile", "timing"], ("--profile timing",)),
                (["test", "--target", "usb"], ("--target usb",)),
                (["prepare-bank", "--source", "a bank.json", "--project", "4", "--min-distance", "0", "--replace"],
                 ("--source", "a bank.json", "--project 4", "--min-distance 0", "--replace")),
                (["measure-runtime", "--midi-port", "Slate USB", "--din-port", "DIN test"],
                 ("--midi-port", "Slate USB", "--din-port", "DIN test")),
            ):
                result = subprocess.run([str(host), "-NoProfile", "-File", str(wrapper), *arguments],
                                        cwd=ROOT, env=environment, text=True, capture_output=True, check=False)
                if result.returncode != 37 or not record.is_file():
                    raise RuntimeError(f"wrapper changed child exit status under {host}: {result.stdout}{result.stderr}")
                forwarded = record.read_text(encoding="utf-8")
                for value in expected:
                    if value not in forwarded:
                        raise RuntimeError(f"wrapper lost {value!r} under {host}: {forwarded}")
    print(f"PASS PowerShell wrapper: missing-toolchain guidance, argument passthrough and exact child exit status "
          f"({len(available)} host(s))")


def _test_port_validation():
    from slate_tools import contract
    from slate_tools.device import runtime_campaign
    slate = _public_module()
    for entry, prefix in ((contract.main, ["--task"]), (slate.main, [])):
        with patch.object(slate, "validate_environment", return_value={}):
            for option in ('--midi-port', '--din-port'):
                for value in ('', ' ', '\t'):
                    with patch.object(runtime_campaign, 'run') as campaign, contextlib.redirect_stderr(io.StringIO()):
                        assert entry([*prefix, 'measure-runtime', option, value]) == 1
                        campaign.assert_not_called()
                with patch.object(contract.commands, 'run') as device, contextlib.redirect_stderr(io.StringIO()):
                    assert entry([*prefix, 'device-info', option, 'port']) == 1
                    device.assert_not_called()
            for option in ('--worker-directory', '--session'):
                with patch.object(contract.qualification, 'run') as qualification, contextlib.redirect_stderr(io.StringIO()):
                    assert entry([*prefix, 'doctor', option, '']) == 1
                    qualification.assert_not_called()
            for options, ports in (([], ('Slate', None)), (['--midi-port', 'USB exact', '--din-port', 'DIN exact'], ('USB exact', 'DIN exact'))):
                with patch.object(runtime_campaign, 'run', return_value=37) as campaign:
                    assert entry([*prefix, 'measure-runtime', *options]) == 37
                    campaign.assert_called_once_with(*ports)
    print('PASS MIDI CLI: shared task validation, omission defaults and explicit empty/blank rejection')


def _test_validation_precedes_execution():
    slate = _public_module()
    from slate_tools import contract
    for argv in (["doctor", "--profile", "timing"],
                 ["measure-runtime", "--midi-port="], ["flash-application", "--hardware-boot"],
                 ["build", "--target", "usb"], ["verify-assets", "--output", "elsewhere"],
                 ["prepare-bank"]):
        with patch.object(slate, "validate_environment") as environment, \
                patch.object(slate, "_dispatch") as dispatch, contextlib.redirect_stderr(io.StringIO()):
            assert slate.main(argv) == 1
            environment.assert_not_called()
            dispatch.assert_not_called()
        request = slate.parser("fixture", public=True).parse_args(argv)
        original = vars(request).copy()
        with patch.object(contract.qualification, "run") as qualification, \
                patch.object(contract.commands, "run") as device, contextlib.redirect_stderr(io.StringIO()):
            assert contract.dispatch(request) == 1
            qualification.assert_not_called()
            device.assert_not_called()
        assert vars(request) == original
    with patch.object(slate, "validate_environment", side_effect=RuntimeError("fixture environment")), \
            patch.object(slate, "_dispatch") as dispatch, contextlib.redirect_stderr(io.StringIO()):
        assert slate.main(["doctor"]) == 1
        dispatch.assert_not_called()


def _test_runner_import_guards() -> None:
    """Importing a runner must never parse arguments or reach a device."""
    for path in sorted((ROOT / "tools").glob("*.py")):
        for node in ast.parse(path.read_text(encoding="utf-8")).body:
            if isinstance(node, ast.If) and "__name__" in ast.unparse(node.test):
                continue
            assert not isinstance(node, (ast.Raise, ast.Try, ast.With, ast.For, ast.While)), (path.name, node.lineno)
            assert isinstance(node, (ast.FunctionDef, ast.ClassDef)) or "parse_args" not in ast.unparse(node), (
                path.name, node.lineno)


def _test_focused_suites_run_in_aggregate() -> None:
    from slate_tools.checks.host_tests import PYTHON_RUNNERS
    from slate_tools import contract
    aggregate = {name.partition(".")[0] for group in (
        contract.NORMAL_SUITES, contract.ASSET_SUITES, contract.TOOL_SUITES, contract.REGRESSION_SUITES,
        ("boot_tests", "boot_control_tests", "application_status_tests", "diagnostic_definition_tests"))
        for name in group}
    missing = {module for module, _ in PYTHON_RUNNERS.values() if "." not in module} - aggregate
    assert not missing, f"focused suites outside verify-all: {missing}"


def run() -> None:
    _test_runner_import_guards()
    _test_focused_suites_run_in_aggregate()
    _test_dispatch_contract()
    _test_development_task_boundaries()
    _test_missing_toolchain_and_ambient_scrub()
    _test_device_worker_import()
    _test_startup_import_isolation()
    _test_plain_invocation_process_contract()
    _test_powershell_wrapper()
    _test_port_validation()
    _test_validation_precedes_execution()


if __name__ == "__main__":
    run()
