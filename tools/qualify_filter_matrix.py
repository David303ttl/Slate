# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Run the R5 filter matrix unattended over USB Audio + REAPER.

Each engine plays one take of 4-step cells, one cell per setting combination; two runs
under the live-run limit record them through qualify_sequencer_reaper.py --filter-gain.
The first run programs the current Timing image; later runs reuse its DFU exit session.
--load adds output controls and dual-timbre filter load."""

import argparse
import csv
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from slate_tools.common.files import read_json, write_json
from slate_tools.common.paths import ROOT
from slate_tools.device.midi_transport import APPLICATION_PORT
from slate_tools.device.reaper_capture import add_reaper_audio_argument
from slate_tools.device import filter_gain

RUNNER = ROOT / "tools/qualify_sequencer_reaper.py"
LIVE_RUN_LIMIT_SECONDS = 300
LIVE_CASE_OVERHEAD_SECONDS = 10
WINDOW_REPORT = "filter-gain-reaper.json"
FOLLOW_UP_MODES = (("output-controls", "output-controls.json"), ("filters", "filters-reaper.json"))
REPORT = "filter-matrix.json"
MATRIX = "filter-matrix.csv"


def windows():
    """The matrix live runs: one take per engine, each run under the live-run limit."""
    return filter_gain.run_plans()


def run_runner(arguments, output, *mode, dfu_exit=None):
    command = [sys.executable, "-I", "-S", str(RUNNER), *mode, "--output", str(output),
               "--usb-port", arguments.usb_port, "--audio", arguments.audio]
    if dfu_exit is not None:
        command += ["--dfu-exit", str(dfu_exit)]
    print(" ".join(command[3:]), flush=True)
    return subprocess.run(command, cwd=ROOT).returncode


def main(arguments):
    arguments.output.mkdir(parents=True)
    plan = windows()
    report = {"passed": False, "windows": [], "follow_up": [], "dfu_exit": arguments.dfu_exit and str(arguments.dfu_exit)}
    rows = []
    dfu_exit = arguments.dfu_exit
    for name, takes in plan:
        window_path = arguments.output / f"{name}.window.json"
        write_json(window_path, {"takes": list(takes)})
        output = arguments.output / name
        code = run_runner(arguments, output, "--filter-gain", "--filter-window", str(window_path), dfu_exit=dfu_exit)
        result = read_json(output / WINDOW_REPORT) if (output / WINDOW_REPORT).is_file() else {}
        dfu_exit = dfu_exit or result.get("dfu_exit")
        report["dfu_exit"] = dfu_exit and str(dfu_exit)
        scored = [case for case in result.get("cases", ()) if "score" in case]
        rows.extend({"window": name, **row} for row in filter_gain.matrix_rows(scored))
        peak = (result.get("summary") or {}).get("direct_pre_level_peak")
        if peak is not None:
            report["direct_pre_level_peak"] = peak
        report["windows"].append({"name": name, "takes": len(takes), "exit_code": code,
                                  "passed": code == 0 and bool(result.get("passed")),
                                  "summary": result.get("summary")})
        write_json(arguments.output / REPORT, report)
        if dfu_exit is None:
            break
    for mode, report_name in FOLLOW_UP_MODES if arguments.load else ():
        output = arguments.output / mode
        code = run_runner(arguments, output, f"--{mode}", dfu_exit=dfu_exit)
        result = read_json(output / report_name) if (output / report_name).is_file() else {}
        report["follow_up"].append({"mode": mode, "exit_code": code, "passed": code == 0 and bool(result.get("passed"))})
        write_json(arguments.output / REPORT, report)
    with (arguments.output / MATRIX).open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=("window", *filter_gain.MATRIX_COLUMNS), extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)
    report["passed"] = (len(report["windows"]) == len(plan) and
                        all(row["passed"] for row in report["windows"] + report["follow_up"]))
    write_json(arguments.output / REPORT, report)
    for row in report["windows"] + report["follow_up"]:
        print(row.get("name", row.get("mode")), "PASS" if row["passed"] else "FAIL", flush=True)
    if "direct_pre_level_peak" in report:
        print(f"Direct SUB pre-Timbre-Level peak {report['direct_pre_level_peak']:.4f}", flush=True)
    print("filter matrix", "PASS" if report["passed"] else "FAIL", flush=True)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, help="new directory for windows, reports and WAVs")
    parser.add_argument("--dfu-exit", type=Path, help="reuse this Timing DFU exit session instead of programming")
    parser.add_argument("--usb-port", default=APPLICATION_PORT)
    add_reaper_audio_argument(parser)
    parser.add_argument("--load", action="store_true",
                        help="also run output controls and dual-timbre filter load (each up to 300 s)")
    parser.add_argument("--list", action="store_true", help="print the windows and planned seconds, then exit")
    arguments = parser.parse_args()
    if arguments.list:
        for name, takes in windows():
            print(name, len(takes), round(filter_gain.planned_seconds(takes, LIVE_CASE_OVERHEAD_SECONDS)))
        raise SystemExit(0)
    if arguments.output is None:
        parser.error("--output is required")
    raise SystemExit(main(arguments))
