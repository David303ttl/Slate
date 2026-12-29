# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Recording-ROM tests for ownership, protocol failure and readback enforcement."""

from slate_tools.common.paths import ROOT
from copy import deepcopy
import struct
import tempfile
from pathlib import Path
import json
import os
import subprocess
from types import SimpleNamespace
from unittest.mock import patch

from slate_tools.build import production
from slate_tools.device import midi_transport
from slate_tools.device import developer_flash as flash
from slate_tools.device import rom_dfu as protocol
from slate_tools.device import rom_exit
from slate_tools.device import commands
from slate_tools.device import verification
from slate_tools.common.files import write_json
from slate_tools.images import artifacts
from slate_tools.images import sanitization
from slate_tools.device import usb_transport, windows_usb


class RecordingRom:
    """Stateful USB fixture; explicit wire test vectors are independent of host constants."""
    def __init__(self, layout):
        self.layout = layout
        self.base = layout["flash"]["base_address"]
        self.memory = bytearray(b"\x53" * (layout["flash"]["end_address_exclusive"] - self.base))
        self.options = bytes.fromhex("edaa1255ffffffffffff0000ffffffff")
        self.state = 2
        self.pending = None
        self.pointer = self.base
        self.alt = 0
        self.calls = []
        self.mutations = []
        self.short_read = False
        self.corrupt_read = False
        self.fail_write = False
        self.status_override = None
        self.short_status = False
        self.closed = False
        self.configuration_override = None
        self.leave_pending = False
        self.leave_address = None
        self.leave_state = 7

    def close(self):
        self.closed = True

    def descriptor(self, kind, **_):
        if kind == 1:
            return struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0200, 0, 0, 0, 64, 0x0483, 0xDF11, 0x2200, 1, 2, 3, 1)
        if kind == 2:
            if self.configuration_override is not None:
                return self.configuration_override
            return (struct.pack("<BBHBBBBB", 9, 2, 36, 1, 1, 0, 128, 50)
                    + bytes.fromhex("0904000000fe0102040904000100fe01020509210bff0000081a01"))
        raise AssertionError("unexpected descriptor")

    def string(self, index):
        return {3: "317735563434", 4: "@Internal Flash /0x08000000/04*016Kg,01*064Kg,07*128Kg",
                5: "@Option Bytes /0x1FFFC000/01*016 e"}[index]

    def alternate(self, number):
        self.alt = number

    def control(self, request_type, request, value=0, index=0, data=b"", length=0):
        self.calls.append((request_type, request, value, data, length))
        if request == 3:
            if self.short_status:
                return b"\x00"
            if self.status_override is not None:
                return self.status_override
            if self.leave_pending:
                self.leave_pending = False
                self.leave_address = self.pointer
                self.state = self.leave_state
                return bytes([0, 0, 0, 0, self.state, 0])
            if self.pending is not None:
                action, self.pending = self.pending, None
                action()
                self.state = 5
                return bytes.fromhex("000000000400")
            return bytes([0, 0, 0, 0, self.state, 0])
        if request in (4, 6):
            self.state = 2
            return b""
        if request == 1:
            if not data:
                assert value == 2, "leave request used an unexpected block number"
                self.leave_pending = True
                self.state = 6
                return b""
            if value == 0:
                assert len(data) == 5, "mass erase or unprotect command emitted"
                address = struct.unpack_from("<I", data, 1)[0]
                if data[0] == 0x21:
                    self.pending = lambda: setattr(self, "pointer", address)
                elif data[0] == 0x41:
                    sector = next(row for row in self.layout["flash"]["sectors"] if row["start_address"] == address)
                    def erase():
                        self.mutations.append(("erase", address, sector["size_bytes"]))
                        offset = address - self.base
                        self.memory[offset:offset + sector["size_bytes"]] = b"\xff" * sector["size_bytes"]
                    self.pending = erase
                else:
                    raise AssertionError("unsupported mutation command")
            else:
                if self.fail_write:
                    raise OSError("disconnected during programming")
                assert self.alt == 0 and value >= 2
                address = self.pointer + (value - 2) * 2048
                def write():
                    self.mutations.append(("write", address, len(data)))
                    offset = address - self.base
                    self.memory[offset:offset + len(data)] = data
                self.pending = write
            self.state = 3
            return b""
        if request == 2:
            assert self.state in (2, 9) and value >= 2
            self.state = 9
            address = self.pointer + (value - 2) * 2048
            if self.alt == 1:
                assert address == 0x1FFFC000 and length == 16
                return self.options
            offset = address - self.base
            result = bytes(self.memory[offset:offset + length])
            if self.short_read:
                return result[:-1]
            if self.corrupt_read and self.mutations:
                return bytes([result[0] ^ 1]) + result[1:]
            return result
        raise AssertionError("unexpected request")


def run():
    layout = production._layout()
    image = artifacts.programming_path("application").read_bytes()
    prepared = flash.plan(layout, "application", image)
    checks = 0
    from slate_tools.checks import verification_tests
    checks += verification_tests.run()

    def reject(action, message):
        nonlocal checks
        try:
            action()
        except (ValueError, RuntimeError, OSError) as error:
            if message not in str(error):
                raise RuntimeError(f"expected {message!r}, got {error!r}") from error
            checks += 1
            return
        raise RuntimeError("unsafe device operation accepted: " + message)

    def create():
        backend = RecordingRom(layout)
        return backend, protocol.RomDfu(backend, sleep=lambda _: None)

    description = dict(alternates=[dict(number=0, name="@Internal Flash /0x08000000/04*016Kg,01*064Kg,07*128Kg"),
                                  dict(number=1, name="@Option Bytes /0x1FFFC000/01*016 e")])
    flash.check_flash_descriptor(description, layout)
    checks += 1
    for name in ("@Internal Flash /0x08000000/12*128Kg", "@Internal Flash /0x08020000/04*016Kg",
                 "@Internal Flash /0x08000000/04*016Ka,01*064Kg,07*128Kg"):
        mutated = deepcopy(description)
        mutated["alternates"][0]["name"] = name
        reject(lambda: flash.check_flash_descriptor(mutated, layout), "ROM Flash")
    allocation = flash.region(layout, "application")
    for start, size in ((allocation["start_address"] - 1, 1), (allocation["start_address"], 0),
                        (allocation["start_address"], -1), (allocation["end_address_exclusive"], 1),
                        (allocation["end_address_exclusive"] - 1, 2), (0xFFFFFFFF, 0xFFFFFFFF)):
        reject(lambda: flash.checked_interval(start, size, allocation), "outside")
    for data in (b"", image[:-1], image + b"\xff", (production.BUILD / "slate_application.bin").read_bytes()):
        reject(lambda: flash.plan(layout, "application", data), "image" if data else "outside")
    assert {row["name"] for row in layout["regions"]} == {"application", "bootloader"}
    for owner in ("application", "bootloader"):
        data = artifacts.programming_path(owner).read_bytes()
        selected = flash.plan(layout, owner, data)
        backend, dfu = create()
        state = flash.protection(dfu, description)
        assert state["rdp_level"] == 0 and state["writable_sector_mask"] == 0xFFF and backend.alt == 0
        saved = {}
        result = flash.execute(dfu, layout, selected, data, state, lambda name, content: saved.update({name: content}))
        assert saved["programmed-readback.bin"] == data and result["readback_sha256"] == flash.sha256(data)
        assert saved["flash-before.bin"] == b"\x53" * len(backend.memory)
        assert result["flash_before_sha256"] == flash.sha256(saved["flash-before.bin"])
        assert {address for kind, address, _ in backend.mutations if kind == "erase"} == {
            row["start_address"] for row in selected["sectors"]}
        assert set(result["untouched_owner_sha256"]) == {row["name"] for row in layout["regions"]} - {owner}
        for _, address, size in backend.mutations:
            flash.checked_interval(address, size, flash.region(layout, owner))
        checks += 1
    for state in (dict(rdp_level=1, writable_sector_mask=0xFFF), dict(rdp_level=2, writable_sector_mask=0xFFF),
                  dict(rdp_level=0, writable_sector_mask=0)):
        backend, dfu = create()
        reject(lambda: flash.execute(dfu, layout, prepared, image, state, lambda *_: None), "protect")
        assert not backend.calls and not backend.mutations
    backend, dfu = create()
    wrong_plan = deepcopy(prepared)
    wrong_plan["start_address"] -= 1
    reject(lambda: flash.execute(dfu, layout, wrong_plan, image, dict(rdp_level=0), lambda *_: None), "plan changed")
    assert not backend.calls
    for mode, expected in (("short_read", "short DFU read"), ("corrupt_read", "readback differs"),
                           ("fail_write", "disconnected")):
        backend, dfu = create()
        setattr(backend, mode, True)
        state = dict(rdp_level=0, writable_sector_mask=0xFFF)
        reject(lambda: flash.execute(dfu, layout, prepared, image, state, lambda *_: None), expected)
        if mode == "short_read":
            assert not backend.mutations
    backend, dfu = create()
    backend.state = 9
    dfu.idle()
    assert backend.state == 2
    backend.state = 10
    dfu.idle()
    assert backend.state == 2
    checks += 2
    backend, dfu = create()
    backend.pointer = flash.region(layout, "application")["start_address"]
    assert dfu.leave(flash.region(layout, "bootloader")["start_address"]) == 7
    assert backend.leave_address == flash.region(layout, "bootloader")["start_address"]
    assert backend.calls[-2][1:] == (protocol.DNLOAD, protocol.DATA_BLOCK, b"", 0)
    checks += 1
    backend.short_status = True
    reject(dfu.status, "short DFU status")
    backend.short_status = False
    for status, expected in ((bytes.fromhex("010000000a00"), "operation failed"),
                             (bytes.fromhex("00ffffff0400"), "deadline"),
                             (bytes.fromhex("000000000200"), "unexpected DFU")):
        backend.status_override = status
        reject(dfu.complete, expected)
    backend.status_override = bytes.fromhex("000000000400")
    reject(dfu.complete, "poll count")
    # A refusal to preserve the baseline must happen before the first erase.
    backend, dfu = create()
    def unavailable_disk(*_):
        raise OSError("evidence disk full")
    reject(lambda: flash.execute(dfu, layout, prepared, image,
                                dict(rdp_level=0, writable_sector_mask=0xFFF), unavailable_disk), "disk full")
    assert not backend.mutations
    # Preview does not enumerate or open a device and requires a current inspected image.
    commands.prepare("preview-application")
    commands.prepare("preview-bootloader")
    checks += 2
    backend, dfu = create()
    observed = dfu.describe()
    assert observed["serial"] == "317735563434" and observed["transfer_bytes"] == 2048
    flash.check_flash_descriptor(observed, layout)
    checks += 1
    for payload in (b"", bytes.fromhex("09022400010100803200"),
                    bytes.fromhex("090209000101008032")):
        backend.configuration_override = payload
        reject(dfu.describe, "descriptor")
    for paths in ([], ["first", "second"]):
        with patch.object(windows_usb, "device_paths", return_value=paths), patch.object(windows_usb, "ControlDevice") as open_device:
            reject(windows_usb.open_device, "expected exactly one present ROM device")
            open_device.assert_not_called()
    backend, _ = create()
    with patch.object(windows_usb, "device_paths", return_value=["only"]), \
            patch.object(windows_usb, "ControlDevice", return_value=backend):
        assert windows_usb.open_device() is backend
        assert not backend.closed and not backend.mutations
    with tempfile.TemporaryDirectory(prefix="slate-device-") as temporary:
        directory = Path(temporary)
        session_name = "20260101T000000Z-0123456789abcdef0123456789abcdef"
        session_directory = directory / session_name
        session_directory.mkdir()
        owner_hashes = {}
        owner_data = {}
        for row in layout["regions"]:
            if row["name"] == "application":
                continue
            data = b"\x53" * row["size_bytes"]
            if row["name"] == "bootloader":
                bootloader_image = artifacts.programming_path("bootloader").read_bytes()
                data = bootloader_image + b"\xff" * (row["size_bytes"] - len(bootloader_image))
            (session_directory / f"{row['name']}-readback.bin").write_bytes(data)
            owner_hashes[row["name"]] = flash.sha256(data)
            owner_data[row["name"]] = data
        flash_size = layout["flash"]["end_address_exclusive"] - layout["flash"]["base_address"]
        flash_before = bytearray(b"\x53" * flash_size)
        for row in layout["regions"]:
            if row["name"] == "application":
                continue
            offset = row["start_address"] - layout["flash"]["base_address"]
            flash_before[offset:offset + row["size_bytes"]] = owner_data[row["name"]]
        (session_directory / "flash-before.bin").write_bytes(flash_before)
        (session_directory / "programmed-image.bin").write_bytes(image)
        (session_directory / "programmed-readback.bin").write_bytes(image)
        write_json(session_directory / "execution.json", dict(
            task="flash-application", plan=prepared,
            success=True, exit_code=0, layout_identity_sha256=layout["layout_identity_sha256"],
            result=dict(flash_before_sha256=flash.sha256(flash_before), readback_sha256=flash.sha256(image),
                        untouched_owner_sha256=owner_hashes)))
        evidence = rom_exit.flash_session(directory, session_name, layout)
        backend, dfu = create()
        offset = prepared["start_address"] - backend.base
        backend.memory[offset:offset + len(image)] = image
        for row in layout["regions"]:
            if row["name"] != "application":
                owner_offset = row["start_address"] - backend.base
                backend.memory[owner_offset:owner_offset + row["size_bytes"]] = owner_data[row["name"]]
        saved = {}
        result = rom_exit.execute(dfu, layout, evidence, lambda name, data: saved.update({name: data}))
        assert result["application_sha256"] == prepared["sha256"]
        assert result["bootloader_start_address"] == flash.region(layout, "bootloader")["start_address"]
        assert result["dfu_manifest_state"] == 7 and backend.leave_address == result["bootloader_start_address"]
        assert set(result["owner_sha256"]) == set(owner_hashes)
        checks += 1
        backend, dfu = create()
        backend.memory[offset:offset + len(image)] = image
        for row in layout["regions"]:
            if row["name"] != "application":
                owner_offset = row["start_address"] - backend.base
                backend.memory[owner_offset:owner_offset + row["size_bytes"]] = owner_data[row["name"]]
        backend.leave_state = protocol.STATE_DOWNLOAD_IDLE
        reject(lambda: rom_exit.execute(dfu, layout, evidence, lambda *_: None), "DFU leave failed")
        (session_directory / "programmed-readback.bin").write_bytes(image[:-1])
        reject(lambda: rom_exit.flash_session(directory, session_name, layout), "evidence differs")
        version_file = directory / "versions.json"
        version_file.write_text(json.dumps(dict(bootloader="0.02", application="0.01")), encoding="utf-8")
        with patch.object(artifacts, "VERSION_DEFINITION", version_file):
            assert artifacts.programming_path("bootloader").name == "slate_bootloader_v0.02.bin"
            assert artifacts.programming_path("application").name == "slate_firmware_v0.01.bin"
            checks += 1
            version_file.write_text(json.dumps(dict(bootloader="../bad", application="0.01")), encoding="utf-8")
            reject(lambda: artifacts.version("bootloader"), "numeric major.minor")
        flash_directory = directory / session_name
        exit_arguments = SimpleNamespace(task="exit-rom-dfu", hardware_boot=False, worker_directory=None,
                                         session=session_name)
        def port_missing():
            raise RuntimeError("MIDI port 'Slate' did not enumerate")

        # (worker exit code, port wait, task exit code): success requires the application's MIDI ports.
        for worker_code, wait, exit_code in ((1, lambda: 0.0, 1), (0, port_missing, 1), (0, lambda: 0.0, 0)):
            completed = SimpleNamespace(stdout="", stderr="", returncode=worker_code)
            (flash_directory / "programmed-image.bin").write_bytes(image)
            with patch.object(commands, "EVIDENCE_DIRECTORY", directory), \
                    patch.object(commands, "prepare", return_value=(layout, None, None)), \
                    patch.object(rom_exit, "flash_session"), \
                    patch.object(midi_transport, "wait_for_port", wait), \
                    patch.object(commands.subprocess, "run", return_value=completed):
                assert commands.run(exit_arguments) == exit_code
            assert bool(list(flash_directory.glob("*.bin"))) == bool(worker_code)
        assert (flash_directory / "execution.json").is_file()
        checks += 3
        bootloader_key = artifacts.programming_path("bootloader").relative_to(ROOT).as_posix()
        receipt_value = {"profile": "normal", "artifacts": {bootloader_key: {
            "sha256": flash.sha256(bootloader_image), "size_bytes": len(bootloader_image)}}}
        with patch.object(verification, "RECEIPT_DIRECTORY", directory), \
                patch.object(verification, "verification_receipt", return_value=receipt_value):
            receipt = verification.receipt_path("normal")
            receipt.write_text(json.dumps(receipt_value), encoding="utf-8")
            verification.receipt_path("bootloader").write_text(json.dumps(receipt_value), encoding="utf-8")
            commands.require_verification()
            backend = RecordingRom(layout)
            backend.memory[:len(bootloader_image)] = bootloader_image
            backend.memory[len(bootloader_image) - 1] ^= 1
            application_args = SimpleNamespace(task="flash-application", hardware_boot=False)
            service_args = SimpleNamespace(task="service-bootloader", hardware_boot=True)
            with patch.object(usb_transport, "open_device", return_value=backend), \
                    patch.object(usb_transport, "driver_identity", return_value={}):
                reject(lambda: commands.session(application_args, directory / "mismatched-bootloader"),
                       "installed bootloader differs")
                assert not backend.mutations
                assert sum(length for _, request, _, _, length in backend.calls if request == 2) == (
                    flash.OPTION_SIZE_BYTES + len(backend.memory))
                assert commands.session(service_args, directory / "bootloader-service") == 0
                assert commands.session(application_args, directory / "matched-bootloader") == 0
                checks += 2
            receipt.write_text("{}", encoding="utf-8")
            reject(commands.require_verification, "changed since verification")
            checks += 1
        arguments = SimpleNamespace(task="device-info", hardware_boot=False, worker_directory=None)
        with patch.object(commands, "EVIDENCE_DIRECTORY", directory), patch.object(commands.subprocess, "run", side_effect=subprocess.TimeoutExpired("USB worker", 1)) as worker:
            assert commands.run(arguments) != 0
            worker_command = worker.call_args.args[0]
            assert worker_command[worker_command.index("--task") + 1] == arguments.task
            assert "--serial" not in worker_command
            assert "--hardware-boot" not in worker_command
            assert any(path.name == "process.json" for path in directory.rglob("process.json"))
            checks += 1
    for contaminated in (b"C:/Users/operator/Slate", b"C:\\Users\\operator\\Slate", b"PreenFM2 firmware", b"/home/operator/Slate"):
        reject(lambda: sanitization.require_clean_binary(contaminated), "artifact contains")
    with tempfile.TemporaryDirectory(prefix="slate-bundle-") as directory:
        bundle = Path(directory)
        (bundle / "module.bin").write_bytes(b"\0Slate Capture.pdb\0https://slate.example/")
        sanitization.require_clean_bundle(bundle)
        for spelling in (str(ROOT), ROOT.as_posix(), str(ROOT).upper()):
            for encoding in ("utf-8", "utf-16-le"):
                (bundle / "module.bin").write_bytes(b"\0" + spelling.encode(encoding))
                reject(lambda: sanitization.require_clean_bundle(bundle), "host path")
    clean = sanitization.root_relative_map("LOAD " + (ROOT / "firmware/application/entry.cpp").as_posix())
    assert clean == "LOAD ./firmware/application/entry.cpp"
    checks += 1
    with tempfile.TemporaryDirectory(prefix="slate short path ") as temporary:
        path = Path(temporary) / "checkout"
        path.mkdir()

        class DisabledShortNamesFunction:
            def __call__(self, *_arguments):
                return 0

        class DisabledShortNamesKernel:
            GetShortPathNameW = DisabledShortNamesFunction()

        if os.name == "nt":
            with patch.object(sanitization.ctypes, "WinDLL", return_value=DisabledShortNamesKernel()):
                spellings = sanitization._path_spellings(path)
                if str(path) not in spellings or path.as_posix() not in spellings:
                    raise RuntimeError("path sanitization requires optional Windows short-name aliases")
                checks += 1
        compiler = ROOT / "toolchains/arm/bin/arm-none-eabi-g++.exe"
        with patch.object(sanitization, "ROOT", Path(temporary) / "checkout"), \
                patch.dict(os.environ, {"SLATE_ARM_GXX": str(compiler)}, clear=False), \
                patch.object(sanitization, "_path_spellings",
                             side_effect=lambda value: {str(value), value.as_posix()}):
            reject(lambda: sanitization.root_relative_map("LOAD " + str(Path(temporary) / "checkout-other" / "file.o")),
                   "absolute host path")
            checks += 1
    for owner in artifacts.IMAGE_LABELS:
        sanitization.require_clean_binary(artifacts.programming_path(owner).read_bytes())
        sanitization.require_clean_text((artifacts.IMAGE_DIRECTORIES[owner] / (artifacts.image_stem(owner) + ".map")).read_text(encoding="utf-8"))
        checks += 1
    print(f"PASS device tooling: {checks} ownership, protection, protocol, preview and readback checks; hardware NOT RUN")


def run_timing_preview():
    """Check the timing application preview against the timing-owned artifact."""
    commands.prepare("preview-application", profile="timing")
    try:
        commands.prepare("service-bootloader", profile="timing")
    except ValueError as error:
        if "requires an application" not in str(error):
            raise
    else:
        raise RuntimeError("timing profile accepted a bootloader operation")
    print("PASS timing device preview: current timing application and application-only profile")
