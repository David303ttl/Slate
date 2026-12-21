# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Isolated REAPER configuration for Slate Capture VST3 USB audio recording."""
from array import array
import configparser
import os
from pathlib import Path
import re
import subprocess
import tempfile
import time
import wave

from slate_tools.common.files import sha256_file
from slate_tools.common.paths import ROOT
from slate_tools.device.sequencer_audio import CHANNEL_COUNT, SAMPLE_RATE_HZ
from slate_tools.device.midi_transport import POLL_SECONDS

REAPER_START_SECONDS = 120
REAPER_VST_CACHES = ("reaper-vstplugins64.ini", "reaper-vstshells64.ini")
CAPTURE_BUNDLE = ROOT / "distr/Slate Capture.vst3"
CAPTURE_MODULE = Path("Contents/x86_64-win/Slate Capture.vst3")
MODULE_QUERY_SECONDS = 10
REAPER_SCRIPT = ROOT / "tools/sequencer_reaper.lua"
REAPER_PROJECT = ROOT / "tests/fixtures/reaper/10 USB WAVETABLE TIMING.rpp"
REAPER_COMMAND_SECONDS = 10
CAPTURE_LABEL_LIMIT = 80
SESSION_PREFIX = "slate-sequencer-reaper-"


def vst_path(profile, bundle):
    """Return the profile VST3 search path extended with the verified capture bundle directory."""
    return ";".join(filter(None, (profile.get("reaper", "vstpath64", fallback=""), str(bundle.parent))))


def copy_vst_caches(source, configuration):
    """Copy the profile plug-in caches without any cached Slate Capture entry."""
    for name in REAPER_VST_CACHES:
        cache = source.with_name(name)
        if cache.is_file():
            cached = cache.read_bytes().splitlines(keepends=True)
            (configuration / name).write_bytes(b"".join(
                line for line in cached if not line.lower().startswith(b"slate_capture.vst3=")))


def powershell_output(command):
    powershell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    result = subprocess.run((str(powershell), "-NoProfile", "-NonInteractive", "-Command", command),
                            capture_output=True, check=True, timeout=MODULE_QUERY_SECONDS)
    return result.stdout.decode("utf-8").splitlines()


def stop_orphaned_captures():
    """Stop isolated capture instances an interrupted run left running; a second one records silence."""
    pids = powershell_output(
        "[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)\n"
        "Get-CimInstance Win32_Process -Filter \"Name='reaper.exe'\" | "
        f"Where-Object CommandLine -like '*{SESSION_PREFIX}*' | "
        "ForEach-Object { Stop-Process -Id $_.ProcessId -Force; $_.ProcessId }")
    if pids:
        print("stopped capture REAPER left by an interrupted run:", ", ".join(pids), flush=True)


def loaded_capture_module(pid):
    command = ("[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)\n"
               f"(Get-Process -Id {pid} -ErrorAction Stop).Modules | "
               "Where-Object ModuleName -eq 'Slate Capture.vst3' | ForEach-Object FileName")
    paths = powershell_output(command)
    if len(paths) != 1:
        raise RuntimeError("REAPER must load exactly one Slate Capture module")
    return Path(paths[0])


class ReaperCapture:
    """Own one isolated REAPER capture process and its recorded takes."""

    def __init__(self, arguments):
        capture_module = CAPTURE_BUNDLE / CAPTURE_MODULE
        if not capture_module.is_file():
            raise FileNotFoundError(f"Build Slate Capture with verify-capture first: {CAPTURE_BUNDLE}")
        stop_orphaned_captures()
        self._session = tempfile.TemporaryDirectory(prefix=SESSION_PREFIX)
        self.directory = Path(self._session.name)
        audio_directory = arguments.output / "audio"
        audio_directory.mkdir()
        executable = arguments.reaper.resolve()
        source = arguments.reaper_config.resolve()
        profile = configparser.ConfigParser(interpolation=None, strict=False)
        profile.read(source, encoding="utf-8-sig")
        settings = configparser.ConfigParser(interpolation=None)
        reaper_settings = {
            "midiouts": "0",
            "midiouts_noreset": "0",
            "midiins": "0",
            "midiins_all": "0",
            "projecttabs": "0",
            "vst_scan": "0",
            "vstpath64": vst_path(profile, CAPTURE_BUNDLE),
        }
        audio = dict(profile["audioconfig"], asio_srate=str(SAMPLE_RATE_HZ), asio_srate_use="1")
        settings.read_dict({"reaper": reaper_settings, "audioconfig": audio})
        if "nag" in profile:
            settings["nag"] = dict(profile["nag"])
        configuration = self.directory / "configuration"
        configuration.mkdir()
        preferences = configuration / "reaper.ini"
        with preferences.open("w", encoding="utf-8") as stream:
            settings.write(stream, space_around_delimiters=False)
        copy_vst_caches(source, configuration)
        working = self.directory / arguments.project.name
        working.write_bytes(arguments.project.read_bytes())
        environment = os.environ.copy()
        environment["SLATE_REAPER_OUTPUT"] = str(self.directory.resolve())
        environment["SLATE_REAPER_AUDIO"] = str(audio_directory.resolve())
        self.identity = {
            "executable": {"path": str(executable), "sha256": sha256_file(executable), "version": None},
            "configuration": {"path": str(source), "sha256": sha256_file(source)},
            "capture_plugin": {"path": str(capture_module), "sha256": sha256_file(capture_module)},
            "project_sha256": sha256_file(arguments.project),
            "script_sha256": sha256_file(REAPER_SCRIPT),
        }
        try:
            self.process = subprocess.Popen(
                (str(executable), "-newinst", "-ignoreerrors", "-nosplash", "-splashlog",
                 str(arguments.output / "reaper-startup.log"), "-cfgfile", str(preferences),
                 str(working), str(REAPER_SCRIPT)),
                cwd=self.directory,
                env=environment,
            )
        except BaseException:
            self._session.cleanup()
            raise
        self.recording = False

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, *_):
        self.close()

    def send(self, command):
        path = self.directory / "command"
        temporary = path.with_suffix(".tmp")
        temporary.write_text(command + "\n", encoding="ascii")
        temporary.replace(path)

    def wait(self, seconds=REAPER_COMMAND_SECONDS):
        deadline = time.monotonic() + seconds
        path = self.directory / "reply"
        while time.monotonic() < deadline:
            try:
                reply = path.read_text(encoding="utf-8").strip()
                path.unlink()
            except (FileNotFoundError, PermissionError):
                pass
            else:
                if reply.startswith("error "):
                    raise RuntimeError(reply.removeprefix("error "))
                return reply
            if self.process.poll() is not None:
                break
            time.sleep(POLL_SECONDS)
        raise TimeoutError("REAPER command did not finish")

    def start(self):
        reply = self.wait(REAPER_START_SECONDS)
        if not reply.startswith("ready "):
            raise RuntimeError("REAPER startup did not report its version")
        self.identity["executable"]["version"] = reply.removeprefix("ready ")
        loaded = loaded_capture_module(self.process.pid)
        expected = self.identity["capture_plugin"]
        if sha256_file(loaded) != expected["sha256"]:
            raise RuntimeError(f"REAPER loaded a different Slate Capture binary: {loaded}")
        expected["loaded_path"] = str(loaded)
        return self.identity

    def record(self, label):
        if not re.fullmatch(r"[A-Za-z0-9_-]+", label) or len(label) > CAPTURE_LABEL_LIMIT:
            raise ValueError("capture label is invalid")
        self.send("record " + label)
        if self.wait() != "recording " + label:
            raise RuntimeError("REAPER did not start recording")
        self.recording = True

    def clock(self):
        self.send("clock")
        kind, qpc, processing, heard = self.wait().split()
        if kind != "clock":
            raise RuntimeError("REAPER did not report its clock")
        return {"qpc_seconds": float(qpc), "processing_seconds": float(processing), "heard_seconds": float(heard)}

    def capture_status(self):
        self.send("capture")
        kind, errors, queue_ms, input_ms, burst, age_ms, jitter_ms = self.wait().split()
        if kind != "capture":
            raise RuntimeError("REAPER did not report Slate Capture status")
        return {"errors": int(float(errors)), "queue_ms": float(queue_ms), "input_ms": float(input_ms),
                "largest_burst_frames": int(float(burst)), "age_ms": float(age_ms), "age_jitter_ms": float(jitter_ms)}

    def stop(self):
        self.send("stop")
        reply = self.wait(REAPER_COMMAND_SECONDS)
        kind, origin, path = reply.split(" ", 2)
        capture = Path(path)
        if kind != "audio" or not capture.is_file():
            raise RuntimeError("REAPER did not save a capture")
        self.recording = False
        return {"origin_seconds": float(origin), "path": capture}

    def close(self):
        try:
            if self.process.poll() is None:
                try:
                    if self.recording:
                        self.send("stop")
                        self.wait(REAPER_COMMAND_SECONDS)
                        self.recording = False
                    self.send("quit")
                    self.process.wait(timeout=REAPER_COMMAND_SECONDS)
                except (OSError, subprocess.TimeoutExpired):
                    self.process.terminate()
                    self.process.wait(timeout=REAPER_COMMAND_SECONDS)
        finally:
            self._session.cleanup()


def stereo_pcm(path):
    with wave.open(str(path), "rb") as capture:
        width = capture.getsampwidth()
        rate = capture.getframerate()
        channels = capture.getnchannels()
        frames = capture.getnframes()
        raw = capture.readframes(frames)
    if rate != SAMPLE_RATE_HZ or channels != CHANNEL_COUNT or width not in (2, 3, 4):
        raise ValueError("REAPER capture format differs from 48 kHz stereo PCM")
    scale = 1 << (width * 8 - 1)
    if width == 3:
        values = array("i", (int.from_bytes(raw[index:index + width], "little", signed=True)
                             for index in range(0, len(raw), width)))
    else:
        values = array("h" if width == 2 else "i")
        values.frombytes(raw)
    return values, scale, rate, frames, channels


def add_reaper_arguments(parser):
    parser.add_argument("--project", type=Path, default=REAPER_PROJECT)
    parser.add_argument("--reaper", type=Path, default=Path(os.environ["ProgramFiles"]) / "REAPER (x64)/reaper.exe")
    parser.add_argument("--reaper-config", type=Path, default=Path(os.environ["APPDATA"]) / "REAPER/reaper.ini")


class Clock:
    """Monotonic event clock shared by a take origin and its performed events."""

    @property
    def time(self):
        return time.monotonic()


def record_take(reaper, label, perform):
    """Record one USB take around perform(clock); return its origin, events and WAV path."""
    reaper.record(label)
    origin = time.monotonic()
    events = perform(Clock())
    return origin, events, reaper.stop()["path"]
