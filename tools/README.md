# Local tools

CLI: `.\tools\slate.ps1 <task> [options]` (Windows x64) or `./tools/slate.sh <task> [options]` (Linux x86_64/aarch64), which runs `tools/slate.py` under the pinned Python. Tasks: [tooling contract](../docs/architecture/specifications/tooling/development-tooling-boundary.md). Run the scripts below with the pinned Python `-I -S` from the repository root.

## Toolchain

`.\tools\slate.ps1 setup` (Windows) or `./tools/slate.sh setup` (Linux) installs the pinned packages from [toolchain.lock.json](environment/toolchain.lock.json) into `.toolchain/`: Python, CMake, Ninja, Arm GNU Toolchain, plus UCRT64 GCC on Windows. On Linux, `hostCc`/`hostCxx` resolve system `gcc`/`g++` (>= 10) for host tests.

- Each download must match its locked SHA-256. A package installed from the same hash is skipped, so rerunning only repairs or updates.
- Pinned tools resolve under `.toolchain/` only, never on `PATH`. A missing or wrong-version pinned tool fails with the `setup` command to run.
- `slate.ps1` starts every task under `.toolchain/python/python.exe`; `slate.sh` starts every task under `.toolchain/python/bin/python3`. `python tools/slate.py <task>` with another interpreter re-runs under the pinned one.
- `SLATE_TOOLCHAIN_DIR` relocates the directory, for example to share one install between worktrees. It must be absolute and persistent, never under `C:\Temp` on Windows ([rule](../DEVELOPMENT.md#local-toolchain-locations)).
- Inherited `CFLAGS`, `CPATH`, `CMAKE_PROJECT_INCLUDE` and the other variables in the lock's `rejectedEnvironment` are removed from the task process; a note names them.
- `doctor` probes every pinned tool and both compilers. Direct `cmake` use outside `slate.ps1`/`slate.sh` is not supported.

The PowerShell examples below use `$python = .\.toolchain\python\python.exe` (on Linux: `.toolchain/python/bin/python3`).

## Development loop

| Task | Scope |
| --- | --- |
| `check` | Generated inputs and source policy |
| `test` | Host suites; `test --target <name>` runs one |
| `build`, `build-timing` | Normal application and bootloader, or Timing application |
| `verify`, `verify-timing` | Gates and receipts required for flashing |
| `verify-assets`, `verify-capture`, `verify-editor` | Factory assets, Slate Capture, Slate Editor |
| `verify-all` | Everything above |
| `package-manager`, `build-quickstart`, `build-docs`, `pack-release` | Freeze Slate Manager, render PDF docs, pack release archives |

Keep a Timing image on the R5 during development. Once the Slate bootloader is installed, hardware-in-the-loop development runs over **USB-B** (with a FAT32 key in **USB-A**) without ST-Link or **JMP3**:

- **Automated reset, flash and boot:** `tools/enter_rom_dfu.py` sends a replay-protected SysEx reset on the `Slate` MIDI port into STM32 ROM DFU (`0483:DF11`); `flash-application` snapshots Flash, writes application sectors with exact readback (preserving the bootloader), and `exit-rom-dfu` boots through the bootloader base (`0x08000000`).
- **Control, profiling and audio capture:** `Timing` builds (`verify-timing`) enable cycle counters, stack/foreground metrics and diagnostic SysEx queries. Runners drive MIDI/SysEx, panel buttons, LCD readback and `tools/usb_audio.py`, and capture 48 kHz USB Audio over the same **USB-B** cable through REAPER + Slate Capture (see [R5 checks](#r5-checks) and [REAPER setup](#reaper-setup-for-r5)). Pass the resulting `build/hardware/<exit-session>` directory to `--dfu-exit` to reuse the flashed image across runners.

Flash (`verify` or `verify-timing` must pass first):

```powershell
& $python -I -S tools/enter_rom_dfu.py
.\tools\slate.ps1 flash-application --profile timing
.\tools\slate.ps1 exit-rom-dfu --session <flash-session>
```

- `tools/flash_guarded.py --profile normal|timing [--enter-dfu]` does the same in one step and prints both session names.
- A different Flash layout or bootloader needs [guarded ROM service](../docs/architecture/specifications/platform/bootloader-maintenance-boundary.md#usb-dfu) first.
- A `sequence` error from a SysEx runner means the device needs a reset.
- A successful exit deletes the session's raw images. `build/` can be deleted at any time.

## User guide

`build-quickstart` renders `distr/docs/Slate-Quickstart.pdf` and `build-docs` renders all 10 PDFs (`Slate-Quickstart.pdf`, `Slate-Manual.pdf`, `Slate-Signal-Chain.pdf`, `Slate-Sequencer-and-Modulation.pdf`, `Slate-Desktop-Tools.pdf`, and `Slate-Engine-*.pdf`) from `docs/user/` through headless Edge or Chrome (`SLATE_BROWSER` overrides discovery). Parameter, MIDI, SysEx and limit tables are generated from the canonical definitions. Release version and download locations are set in `docs/user/guide.json`; the plug-in builds read the version from it.

## Release packaging

`pack-release` creates release archives in `distr/release/` from verified local outputs:

```powershell
.\tools\slate.ps1 verify-all
.\tools\slate.ps1 package-manager
.\tools\slate.ps1 build-docs
.\tools\slate.ps1 pack-release
```

- Prerequisites: current verification receipts for `normal`, `bootloader`, `wavetable`, `preset-bank`, `capture` and `editor`; a matching `distr/manager/SlateManager[.exe]` and `inspection.json`; all 10 rendered PDFs in `distr/docs/`; and no unset fields in `docs/user/guide.json`.
- Outputs in `distr/release/`: `Slate-v<version>-windows-x86_64.zip` (Windows) or `Slate-v<version>-<platform>.tar.gz` (Linux), `Slate-v<version>-factory-content.zip`, and `SHA256SUMS-<platform>.txt`.
- Excludes `.elf`, `.map`, `inspection.json` and `firmware/timing/`.

## Slate Manager

`package-manager` publishes `distr/manager/SlateManager[.exe]`; `python -I -S tools/slate_manager.py` runs it from source. [Contract](../docs/architecture/specifications/tooling/slate-manager.md)

- Browse to the key or its `SLATE` folder once. Double-click a Project to open its Library. Firmware works independently.
- Select a bank and file type. Use the arrow keys to inspect slots. Clear **Used only** to show empty destinations. **More** and right-click provide move, swap, transfer, export and import actions.
- Use **New bank** to select a bank number. **New file** lists missing Program and Pattern types. The first save creates the folders and file.
- **Save** writes the open file. **Revert** discards pending edits after confirmation. **Show log** expands the status bar.

| Tab | Function |
| --- | --- |
| Projects | Create, duplicate, swap, renumber, delete `PROJ/P000`–`P127` |
| Library | Inspect Programs and Patterns and manage slots. **Copy to project** keeps shared references on this key. **Copy to key** transfers a saved Program with its active wavetable banks. |
| [Wavetables](../docs/architecture/specifications/tooling/slate-manager.md#shared-wavetable-banks) | Edit `SLATE/WAVES/W000.BIN`–`W255.BIN`. Review affected sounds before adding, replacing, renumbering or deleting banks. |
| Firmware | Application update over maintenance `ROM DFU` or the MIDI port. The bootloader stays untouched. |
| Bootloader | Bootloader replacement through hardware ROM entry (JMP3 shorted). The application stays untouched. |

Back up the destination key before a multi-file edit. Renumbering leaves stored references at the old number. Adding a missing bank can change existing sounds. W000 supplies both default WT oscillators.

Once per machine:
- Windows: bind WinUSB to `STM32 BOOTLOADER` (`0483:DF11`) with Zadig.
- Linux: add a udev rule granting user access to `0483:DF11`, e.g. `SUBSYSTEM=="usb", ATTR{idVendor}=="0483", ATTR{idProduct}=="df11", MODE="0660", GROUP="plugdev"`.

## Banks and libraries

For MIDI recall, send CC0 (0 Program, 1 ACID, 2 LINEAR, 3 Euclidean), CC32 (bank 0–127), then PC (0–127 for slots 1–128) on the same port and channel. CC0 clears CC32. Use a single eligible timbre to recall FM or WT. See [Program Change](../docs/architecture/specifications/control/midi-control-and-sysex-protocol.md#program-change).

- `generate-banks` writes the factory project and shared banks into `banks/SLATE/`; `verify-assets` compares them. Only `generate-banks` updates official files.
- Authored wavetables: `tools/prepare_wavetables.py --manifest <manifest.json> --output <dir>`. `sources` names mono PCM16 WAVs or sample arrays with SHA-256, `frames` and `cycle_samples`; `banks` entries set `number`, `name`, `kind`, `source`. SINGLE takes up to 32 cycles (`cycles`: one-based ranges).
- Custom Program bank: `tools/slate.py prepare-bank --source <bank.json> [--project n] [--bank n] [--output dir] [--replace] [--waves dir] [--compare-against other.json] [--min-distance 0]`.
- Each Program requires a `category` code from [categories.json](../definitions/presets/categories.json). Use `----` for uncategorized sounds.
- New factory Program bank: add an authored source and an entry in the [official catalog](../definitions/presets/official_banks.json), then `generate-banks` and `verify-assets`. The entry's `title` becomes the bank name.
- Factory levels: `tools/calibrate_factory_levels.py --engine acid --reference-type CLEAN12 [--apply | --target-peak-dbfs -6]`.

### Factory project P000

Generated from the [Program and Pattern manifests](../docs/architecture/specifications/control/preset-state-and-recovery.md#factory-project) and the [shared wavetable library](../docs/architecture/specifications/engines/wavetable-engine.md#factory-library). Check with `verify-assets`.

Banks, names and shared-bank dependencies: [factory Programs](../docs/architecture/specifications/control/factory-programs.md#banks).

## R5 checks

| Check | Command | Image |
| --- | --- | --- |
| Timing load | `tools/measure_linear.py` (Kick `--body-hp OFF / FIXED / TRACK`, default TRACK), `tools/measure_sub.py` | Timing |
| Runtime counters | `tools/slate.py measure-runtime --midi-port Slate --din-port <port>` | Timing |
| Panel | `tools/qualify_panel.py --dfu-exit <exit> --output <take> [--navigation\|--edits\|--random\|--morph\|--output-controls\|--audio-load]` | Timing |
| Engine controls over DIN/USB | `tools/qualify_engine_midi.py --output <take>.json` (every generated CC and NRPN route, all engine mixes, both timbres, DIN and USB; fails on any unexercised route) | Timing |
| Program Change and Pattern recall | `tools/qualify_recall.py [--usb-port Slate] [--din-port <port>]` | Normal or Timing |
| Audio | `tools/qualify_sequencer_reaper.py --output <take>` | Timing |
| Playback | `tools/qualify_sub_playback.py --dfu-exit <exit> --output <take> [--mode routing\|articulation\|nrpn]` | Normal |

`<exit>` is a successful `exit-rom-dfu` session directory under `build/hardware/`. Outputs go to a new directory each run. The default panel check and `--navigation` reboot first. The default check writes to the first empty Project in P124–P127 and leaves it on the key. `--navigation` reads the PUSH GRAPH lines of FILT ENV and Kick BODY EG, SWEEP and PUNCH EG from the LCD.

### Timing load

- `--engines` A/B pairing; `--cases` direct DIN/USB or LINEAR layouts; `--rates` 120 BPM 1/16 or 300 BPM 1/96; `--seconds` per window (20 by default, at most 60); `--detail`.
- `--velocity` alternates note velocities, sets both SUB velocity depths and Velocity Curve +100% on A, −100% on B.
- `--midi-out` sets MIDI OUT CHANNEL A=1, B=2 so sequenced timbres send generated notes, Clock and transport on DIN and USB; the report adds `midi_out` counters.
- `--automation baseline din usb both mixed` adds sound writes; `--automation-burst` stresses edit queues.
- `--drive 0…1` sets filter Drive on both timbres; without it each engine fixture decides. `--drive-type` selects the Drive type.
- `--modulation` loads every route row; `--fm-fixture`, `--fm-algorithm`, `--fm-waveforms`, `--fm-row-fade`, and `--fm-silent-ops` configure FM fixtures and confirm WT operators resolve banks before measurement.
- `--fm-sustain` holds direct notes and records one note plus seven ties.
- `--fm-sustain --automation usb --modulation` sweeps selected depths by NRPN and modulates the last route (A34 `FM_R31`, fixture depth +12).
- `--preflight-sequencer-campaign`, then `--sequencer-cases` with `--sequencer-engine-mixes`, `--sequencer-clocks`, `--sequencer-seconds`.
- `measure_sub.py --cases full_open alternate maximum --seconds 3` for dual-SUB windows.
- Compare runs only with identical image, controls, traffic and USB Audio state. Limits: [resource envelope](../docs/architecture/specifications/platform/f405-resource-envelope.md#audio-and-foreground-budgets).

### Profiling probes

| Code | Probe | Scopes | `--hot-path` |
| --- | --- | --- | --- |
| Producer DSP | `ProfileProbe` | `scratch_dsp_a`/`b` | `dsp` |
| Producer runtime | `ProfileProbe` | `scratch_runtime_a`/`b` | `runtime` |
| Foreground service | `ForegroundProbe` | `scratch_foreground_a`/`b` | `runtime` |

Wrap the span under `#if defined(SLATE_TIMING)`, run `verify-timing`, flash, measure with `--hot-path`, read with `tools/profile_scopes.py [dir] [--scopes <name>...]`. Remove scratch probes before committing.

## USB Audio on R5

MENU → TOOLS → Setup → USB Audio → ON. Setup General E4 MODE `SPLIT` puts timbre A left, B right; `MIX` sends A+B to both. The setting is stored in System Config (Save Config) and boots OFF without a saved config. `tools/usb_audio.py on|off|status` sets the live mode from the host; it does not save.

## USB Audio resource comparison

Run identical workloads with `--usb-audio idle` (setting OFF, then ON with the recorder closed) and `--usb-audio streaming` (recording).

## REAPER setup for R5

1. Host DIN OUT → Slate DIN IN; name that host MIDI port with `--din-port` or `SLATE_DIN_PORT`; Slate USB MIDI connected.
2. `--audio` selects the REAPER audio device at 48 kHz: `dummy` (default, no hardware), `profile` (the device selected in REAPER) or `asio` (that device, rejected unless it is ASIO). `SLATE_REAPER_AUDIO` changes the default. Record over USB through Slate Capture only.
3. MIDI outputs of the DIN port and `Slate` enabled; receive channels A = 1, B = 2.
4. Finish the plug-in scan once in a normal session and close REAPER before running a runner.

Manual projects (copy to the system temporary directory before editing):

| Project | Route | Check |
| --- | --- | --- |
| [01 LCD-DIN](../tests/fixtures/reaper/01%20LCD-DIN.rpp) | DIN ch 1, A SUB MIX | `SAW` 100% → 25%, B unchanged |
| [02 LCD-USB](../tests/fixtures/reaper/02%20LCD-USB.rpp) | USB ch 2, B SUB MIX | `SAW` 100% → 75%, A unchanged |
| [03 PERF-LEVEL](../tests/fixtures/reaper/03%20PERF-LEVEL.rpp) | DIN ch 1, A PERF OUTPUT | `LEVL` 0.0 → −24.0 → −12.0 |
| [04 UTILITY-PAIR](../tests/fixtures/reaper/04%20UTILITY-PAIR.rpp) | DIN ch 1, A SUB UTILITY | `WDTH` ≈ 615 and `BYPASS` clears on the LSB |
| [05 CONTROLLER CAPTURE](../tests/fixtures/reaper/05%20CONTROLLER%20CAPTURE.rpp) | Controller → DIN IN | Records an NRPN sweep |
| [06 LINEAR E2E](../tests/fixtures/reaper/06%20LINEAR%20E2E.rpp) | DIN A, USB B | Indexed LINEAR edits around STOP, CONTINUE, START |
| [07 ACID DIRECT E2E](../tests/fixtures/reaper/07%20ACID%20DIRECT%20E2E.rpp) | DIN A, USB B, Capture | NRPN edits, Slide, Accent, filter sweeps |
| [08 ACID LINEAR E2E](../tests/fixtures/reaper/08%20ACID%20LINEAR%20E2E.rpp) | DIN A, USB B | NOTE/TIE/REST edits under LINEAR |

Parameter numbers: [generated MIDI map](../firmware/generated/parameters/midi_map.json). Send RPN Null around NRPN writes.

### REAPER capture and offline scoring

Build the [Slate Capture bundle](slate_capture/README.md) with `verify-capture`. Runners start an isolated REAPER from `--reaper-config` (default `%APPDATA%\REAPER\reaper.ini`). Rescore saved takes with `--score-existing <report>.json --output <dir>`.

`qualify_sequencer_reaper.py` modes (`--preflight` checks the setup; `--dfu-exit` reuses the running image, otherwise it flashes):

| Mode | Scope |
| --- | --- |
| default, `--case <name>` | Sequencer articulation, tempo and clock takes |
| `--integration` | Scenario × engine-pair matrix |
| `--capture-latency` | 4 fresh REAPER sessions × 2 takes: Slate Capture age, jitter and buffer errors from the plugin, plus Slate MIDI out → captured audio; passes on age spread ≤ 1 ms, jitter ≤ 1 ms, 0 errors; under 3 min |
| `--capture-release` | Running image, no flash: Slate Capture connects, 5 s without buffer errors, input free within 3 s of REAPER closing its audio device, reconnect, input free after exit; under 1 min |
| `--midi-out` | LINEAR 120, ACID slide 120 and ACID 300 BPM takes × internal, USB and DIN clock: audio score, plus generated notes, Clock, Start and Stop received on USB `Slate` and the `--din-port` input (Slate DIN OUT → host MIDI IN); keys, release, clock count and note-timing spread, USB and DIN streams identical; 8 loops per take and a 10 s cable-0 SysEx stress window at 300 BPM; per-take latency on the QPC clock (WinMM driver timestamps, REAPER `clock` samples): MIDI loop, Slate MIDI out → captured audio, host send → captured audio; under 4 min |
| `--output-controls` | MIX, SPLIT and mute |
| `--modulation`, `--filters`, `--fm`, `--direct`, `--waveform-baseline`, `--wavetable` | Load windows, at most 300 s each |
| `--wavetable-normal` | Wavetable recall and playback on Normal |
| `--filter-gain --filter-window <json>` | Filter matrix takes; written and run by `tools/qualify_filter_matrix.py [--load]`: every type, Bass Comp, Resonance, Cutoff, Drive and Drive type per engine, Direct SUB, Timbre Level, foldback and DC in 4-step cells, two runs under 300 s |
| `--key-edits`, `--launch-timing`, `--direct-pitch-shape` | Pitch shape and launch behaviour |
| `--morph-modulation [--only <engine>]` | LFO1 → MORPH at 100% depth, knob 0.5, 1 and 8 Hz per engine (Kick 1 Hz): each frame located on the static A→B path; reaches A and B, rate, steps, clipping, clicks |
| `--phase-lock [--only <pair>]` | Kick lane pairs on split output: Euclid edits and restores keep every onset on the transport grid, with loop conditions per bar; steps the LOOP, COND and E-STEP panel pages and checks E-STEP condition, velocity and random readback |

## Layout

| Path | Contents |
| --- | --- |
| `slate.py`, `slate.ps1`, `slate.sh`, `run.py` | CLI entry points |
| `environment/` | Toolchain lock |
| `slate_tools/build/` | Builds, audits, packaging |
| `slate_tools/generation/` | Schemas and generators |
| `slate_tools/images/` | Application images, banks, libraries |
| `slate_tools/waveform/` | Oscillator references and scorers |
| `slate_tools/device/` | WinUSB/`usbfs` flashing, WinMM/ALSA MIDI transport, measurement |
| `slate_tools/checks/` | Host checks |
| `slate_tools/manager/` | Slate Manager |
