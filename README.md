# Slate

Bi-timbral monophonic synthesizer firmware for the PreenFM2 R5 (STM32F405RG).

| Item | Current |
|---|---|
| Engines per timbre | SUB, Acid, Wavetable, FM, Kick |
| Note sources | DIN/USB MIDI, LINEAR, EUCLIDEAN DIRECT, ACID |
| Firmware languages | C++17 synthesis and application; C11 startup, IRQ and peripherals |
| Contracts | [Architecture overview](docs/architecture/SLATE_ARCHITECTURE.md), [tooling contract](docs/architecture/specifications/tooling/development-tooling-boundary.md) |
| Status | [docs/STATUS.md](docs/STATUS.md) |

## Repository map

| Path | Contents |
|---|---|
| `firmware/` | Production firmware |
| `docs/architecture/` | Architecture overview and subsystem specifications |
| `docs/user/` | [User guide](tools/README.md#user-guide) sources |
| `docs/STATUS.md` | Current status and open items |
| `tools/` | Python command-line entry point, [development tools](tools/README.md), Slate Capture and Slate Editor VST3 sources |
| `tests/fixtures/` | Test fixtures |
| `definitions/` | Canonical parameter, MIDI, platform, boot, build, preset and wavetable definitions |
| `banks/SLATE/` | Factory project and shared wavetable banks in USB-key layout |
| `distr/` | Git-ignored firmware, bootloader, desktop-tool, quickstart and release outputs |

## Releases

Pre-built firmware, bootloader, Slate Manager, Slate Capture, Slate Editor, factory USB content and `Slate-Quickstart.pdf` are published on [Releases](https://github.com/David303ttl/Slate/releases). For building and packing from source, see [Local tooling](#local-tooling) and [tools/README.md](tools/README.md#release-packaging).

## Factory content on the USB key

| Step | Action |
|---|---|
| 1 | Back up the key. |
| 2 | On R5 open **TOOLS → Recovery → USB Drive**. |
| 3 | Copy [P000](banks/SLATE/PROJ/P000) to `SLATE/PROJ/`. Replaces the whole project folder. |
| 4 | Copy [wavetable banks](banks/SLATE/WAVES) to `SLATE/WAVES/`. A replaced bank affects every project using its number. |

- **TOOLS → Program**: browse, audition, name and save Programs ([controls](docs/architecture/specifications/control/operator-ui-and-scale-contract.md#program-selection)).
- **TOOLS → Projects**: load or save a project.
- Catalogs: [factory Program banks](tools/README.md#factory-project-p000), [wavetable library](docs/architecture/specifications/engines/wavetable-engine.md#factory-library).

## Local tooling

- Host: Windows 10/11 x64 (PowerShell + Git) or Linux x86_64/aarch64 (`sh`, `curl`/`wget`, `tar`, `sha256sum`, Git, and system `gcc`/`g++` >= 10 for host tests). Rules: [DEVELOPMENT.md](DEVELOPMENT.md), [AGENTS.md](AGENTS.md).
- On Windows, if PowerShell refuses to run the script, run `Set-ExecutionPolicy -Scope CurrentUser RemoteSigned` once.
- `setup` downloads the pinned toolchain into the git-ignored `.toolchain/`, checking every package's SHA-256 against the [lock](tools/environment/toolchain.lock.json). It is safe to rerun.
- Slate Capture and Slate Editor (optional) need Visual Studio Build Tools (C++ x64 + Windows SDK) on Windows, or `libasound2-dev` (plus `libx11-dev` and `libgl-dev` for Slate Editor) on Debian/Ubuntu, or `alsa-lib` (plus `libx11` and `libglvnd`) on Arch Linux.
- Flashing and recovery need WinUSB bound once on Windows or a udev rule for `0483:DF11` on Linux ([steps](tools/README.md#slate-manager)).
- Commands: [tools/README.md](tools/README.md); device tasks: [recovery backend](docs/architecture/specifications/tooling/development-tooling-boundary.md#developer-recovery-backend).
- Desktop tools: [Slate Capture](tools/slate_capture/README.md), [Slate Editor](docs/architecture/specifications/tooling/slate-vst3-editor.md).

```powershell
git clone <repository> ; cd Slate
.\tools\slate.ps1 setup
.\tools\slate.ps1 verify
```

```sh
git clone <repository> && cd Slate
./tools/slate.sh setup
./tools/slate.sh verify
```

## Licensing

- Copyright (C) 2026 Pawel Marczak. Licence: **GPL-3.0-only**, full text in [LICENSE](LICENSE).
- Scope: firmware, Slate Capture, Slate Editor, tools, tests, build definitions, source templates, generated source and Slate-authored machine-readable definitions.
- Software files carry SPDX copyright and licence notices; comment-free JSON carries none. `check`, `test`, `build` and `verify` reject missing or invalid notices.
- Contributors: name yourself in the `SPDX-FileCopyrightText` line of new files, add your own line to files you change substantively, and keep existing notices. The licence identifier stays `GPL-3.0-only`.
- Third-party components keep their own licences: the toolchain and the desktop-tool dependencies fetched at configure time (VST3 SDK, Dear ImGui).
- Documentation has no separate licence grant.

## Acknowledgments

- Slate runs on the open-hardware PreenFM2 R5 designed by Xavier Hosxe ([Ixox/preenfm2](https://github.com/Ixox/preenfm2), [`hardware/`](https://github.com/Ixox/preenfm2/tree/master/hardware)). The PreenFM2 firmware, also by Xavier Hosxe (GPL-3.0-or-later per its source headers), served as an early reference for bringing up the board.
- Slate firmware is an independent implementation and includes no PreenFM2 source. Board pin assignments (`firmware/platform/board_pins.h`) are facts of the R5 design and match its published R5d netlist and PreenF405 schematic.
- The upstream repository states no licence for its `hardware/` files. Slate redistributes none of them.
- PreenFM2 is a project of its author; Slate is not affiliated with or endorsed by it.
