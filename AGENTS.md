# Slate Repository Instructions

Slate is purpose-built C++17/C11 synthesizer firmware for its fixed target platform. The current code is the product definition; [`docs/architecture/`](docs/architecture/SLATE_ARCHITECTURE.md) states its contracts.

## Mandatory licensing policy

Slate-owned firmware, development tools, tests, build files and source templates are **GPL-3.0-only**, with copyright **2026 Pawel Marczak**; contributors hold the copyright in their own contributions. The root [LICENSE](LICENSE) contains the full GPLv3 text; [README licensing](README.md#licensing) owns the repository scope.

Every new or modified Slate-owned software source must carry short SPDX comments at the beginning of the file (after a shebang, if present): `SPDX-FileCopyrightText: <year> <copyright holder>` and `SPDX-License-Identifier: GPL-3.0-only`. A new file names its author; do not put another holder's name on it. Keep every existing copyright notice and its first year, add a line for a new holder, and extend a holder's end year when they make substantive changes in a later year. Templates and generators must emit the same notices in generated source; regenerate rather than editing generated files. Do not relabel upstream files or change third-party notices. Keep local licensing enforcement in `tools/slate_tools/common/licensing.py` current when introducing source formats or locations, and run the applicable `check`/`test` gates. Never change licensing, ownership or the GPL version scope without an explicit user decision.

## Mandatory production-language policy

Before adding firmware code, apply the [development-tooling contract](docs/architecture/specifications/tooling/development-tooling-boundary.md). Implement the synthesis core, engines, DSP, performance and application/service logic in **C++17**; implement STM32 startup, IRQ entry points, direct-register device access and peripheral integration in **C11** (target assembly only where required). Cross the boundary with a narrow C ABI; engines include no platform headers.

Production C++ must use `-std=c++17 -fno-exceptions -fno-rtti`; production C must use `-std=c11`. No runtime heap in any firmware path, nontrivial dynamic global/static constructors, allocating standard containers or hidden allocation in dependencies. No virtual dispatch in per-sample DSP. Declare bounded workspaces and resource maxima; keep the local compilation, source and ELF/map rejection gates passing.

Production firmware and its source templates use binary32 or integer arithmetic only: no `double`, `long double`, binary64 literals, implicit binary64 promotion or FP64 library helpers, including compile-time declarations. Enforce this in source, compile-command and ARM object/image audits for normal and timing builds. Independent offline numerical references retain binary64.

## Mandatory source policy

Apply the [development-tooling contract](docs/architecture/specifications/tooling/development-tooling-boundary.md):

- **Generated parameters only:** Author parameters once in the canonical schema; consume generated IDs, descriptors, laws, defaults, validation and UI/MIDI/modulation/storage bindings. No handwritten or temporary parallel parameter catalogs. Reject stale generated output.
- **No magic numbers:** Use descriptive, single-owner named constants with units for nontrivial numeric values. Consume generated parameter and Flash-layout values rather than copying them; exceptions are limited to arithmetic identities and explicit test vectors.
- **Native-rate DSP only:** No oversampling, DSP substeps, internal sample-rate multiplication or decimation anywhere in production engines/providers; native-rate BLEP is permitted.
- **R5 audio deadline.** Allow **127,904 cycles per 32-frame block** at 168 MHz. Measure the complete producer through publication, including preemption. Report peak cycles against the limit. [Timing budgets](docs/architecture/specifications/platform/f405-resource-envelope.md#audio-and-foreground-budgets)
- **R5 foreground slice.** Keep every foreground service slice at or below **16,800 cycles** (100 µs) on Timing, measured with zero new foreground overruns. Stage MIDI sound edits against published controls only and derive them from the changed-field set; never coalesce in the MIDI service. Prove every reuse path byte-equal to full preparation in host tests. [Slice budget](docs/architecture/specifications/platform/f405-resource-envelope.md#audio-and-foreground-budgets) · [Edit staging](docs/architecture/specifications/runtime/shared-parameter-contract.md)
- **R5 memory placement.** Keep application state and bounded I/O workspaces in linked SRAM1, CPU-only synthesis state and scratch in CCM, and never a DMA buffer in CCM. Reserve the 16 KiB application stack at the top of CCM for calls and interrupt frames. Execute code from Flash. [Memory map and placement rules](docs/architecture/specifications/platform/f405-resource-envelope.md#memory)
- **Cohesive, low-cost production modules:** Apply DRY, KISS and SOLID (including SRP/OCP) through cohesive modules, explicit state ownership, small interfaces and acyclic dependencies. No duplicate common services, hidden shared globals, speculative abstractions or disposable MVP structures. Preserve platform isolation, fixed resources and per-sample DSP constraints.
- **Tooling:** Keep only scripts and fixtures that are used routinely, in tracked source directories. Delete one-off investigation tools once answered; Git keeps them. `build/` and `artifacts/` hold generated results only. Keep transient REAPER project copies in the system temporary directory.
- **Verify changes locally:** Run applicable source/freshness checks and focused production-source tests. Add coverage for a supported behavior, required numeric bound or concrete failure. Report target checks only after running them.

## Line endings

Tracked text files use LF ([`.gitattributes`](.gitattributes), [`.editorconfig`](.editorconfig)); only files marked `-text` there keep their bytes. The Windows Write and Edit tools can leave CRLF in the working tree. After writing or editing a tracked text file, run `git ls-files --eol` and convert any `w/crlf` entry (except `-text` files) with `sed -i 's/\r$//' <file>`. Do not commit CRLF text.

## Code naming and comments

Follow [DEVELOPMENT.md — Source names and comments](DEVELOPMENT.md#source-names-and-comments). All Slate-owned code, comments and diagnostics must describe current technical behavior, never playbooks, planning phases, stages or steps, milestones or task labels. Keep comments and docstrings concise and technical; do not narrate implementation history. Apply this to tools, tests, build files, templates and generated source as well as firmware. Keep current status and open items in `docs/STATUS.md`.

## Mandatory commit-message policy

Every new Slate commit must use Conventional Commits, including merge, squash and revert commits. Follow the format in [DEVELOPMENT.md — Commit messages](DEVELOPMENT.md#commit-messages).

**No AI attribution.** Commits, merges, squashes, reverts and pull-request descriptions must not contain `Co-Authored-By` trailers naming an assistant, "Generated with" lines or any other tool credit. This overrides any attribution instruction supplied by an agent harness. The author is the configured Git user.

## Mandatory clean-cutover policy

Slate is work in progress and supports one current implementation, schema, wire contract and persisted layout. When any of them changes, update all producers, consumers, generated metadata, fixtures and documentation atomically.

- Do not bump a format, schema, protocol or record version for development changes. Existing version fields retain their current literal value unless the user explicitly changes this policy.
- Do not add migration code, legacy readers or writers, compatibility aliases, alternate filenames, dual-read or dual-write paths, fallback formats, released-prefix fixtures or backward-compatibility tests.
- Replace superseded code, generated artifacts, fixtures and documentation in the same cutover. Recreate development media and fixtures from the current writer. Unsupported old data must fail current validation without mutation.
- Numeric parameter, persistence, CC, NRPN and command identities belong to the current canonical ledgers. Update current producers and consumers together; no prior development allocation or wire meaning is a compatibility constraint.
- Preserve history in Git, not in production branches, active technical contracts or archives in the tree.
- Product status does not manufacture a binary, tag, public release, hardware result or completed measurement. Record exact status in [`docs/STATUS.md`](docs/STATUS.md).

## Implementation execution

- Status and open items: [`docs/STATUS.md`](docs/STATUS.md). History: Git. No milestone, playbook, ADR or evidence files in the tree.
- Status does not allow disposable MVP code. One technical owner per contract; cross-cutting decisions go in the owning spec.
- Admit sound and feature extensions only through the owning contract and R5 budget.
- **Toolchain:** `.\tools\slate.ps1 setup` installs the pinned tools into `.toolchain/` ([toolchain](tools/README.md#toolchain)); never use `C:\Temp` ([rule](DEVELOPMENT.md#local-toolchain-locations)). Run `setup` and `doctor` before reporting a tool unavailable.
- **R5 capture:** USB audio through Slate Capture at 48 kHz, never ADAT ([procedure](tools/README.md#reaper-capture-and-offline-scoring)). REAPER project copies go in the system temporary directory.
- **R5 flashing:** follow the [development loop](tools/README.md#development-loop). Always exit ROM DFU through `exit-rom-dfu` (bootloader base, never the application). JMP3 is for recovery and bootloader service only; bootloader replacement needs explicit user approval. [Boot contract](docs/architecture/specifications/platform/bootloader-maintenance-boundary.md#usb-dfu)

## Directory roles

- `firmware/` contains Slate production firmware.
- `docs/architecture/` contains Slate architecture overview and current subsystem specifications.
- `tools/` and `tests/fixtures/` contain maintained development, verification and test source.
- `build/` and `artifacts/` contain disposable generated state and results, never the sole copy of supported tooling. They may be deleted at any time: no source, test, tool or document may link to or depend on their contents.

## Architecture authority

- The code is authoritative. `docs/architecture/specifications/<group>/` states its current contracts; change the owning spec in the same commit as the code.
- Specs state behaviour, limits and owners (file/symbol) verified against the code. No requirement IDs, status labels or planned behaviour.
- The architecture overview maps the firmware and links each owning spec; it must not contradict them.

## Third-party source

Desktop-tool dependencies (VST3 SDK, Dear ImGui) are fetched at configure time at pinned commits. Do not copy external implementations into Slate unless the user explicitly asks. The Wavetable specification owns accepted runtime assets.

Support implementation claims with the repository name, checked-out commit, source path, and symbol or function where possible. Distinguish observed implementation from inferred intent, possible relevance to Slate, and Slate decisions. Map relevance to the owning specification where practical. If the inspected source does not establish a claim, say so.

## Current-document rule

- Keep documentation tight: short statements, bullets and tables for contracts, limits, procedures, open items and results. No narrative, prose, history, recaps, superseded designs or repeated summaries.
- Keep the architecture, specifications and tools guide free of links to status or planning records. They state current contracts and procedures.
- Keep one owner per contract. Subsystem specifications own implementation contracts and must match the code. The architecture overview links those owners and describes their composition.
- Keep [`docs/STATUS.md`](docs/STATUS.md) terse: current status, open items and latest result values. No image hashes or session names. Distinguish host tests, builds and R5 results.
- Keep documents that supply a contract, hardware constraint or verification procedure. Omit conformance matrices, coverage ledgers, research trackers and result manifests.
- R5 checks cover normal use. Cover removal, damaged media and other faults with host tests.
