# F405 resource envelope

This document owns aggregate limits and the R5 qualification workload. Subsystem owners define local bounds.

## Target platform use

Target: PreenFM2 R5, STM32F405RG at 168 MHz, MCP4922 output. Sample output and service boundaries: [realtime kernel](../runtime/realtime-kernel.md). Flash and image allocation: [bootloader contract](bootloader-maintenance-boundary.md).

| Resource | Use |
| --- | --- |
| Cortex-M4F FPU | Hard-float binary32 only (`-mfpu=fpv4-sp-d16 -mfloat-abi=hard`, [toolchain lock](../../../../tools/environment/toolchain.lock.json)). Production code uses no FP64. |
| SRAM1, SRAM2, CCM | Peripheral and DMA buffers in SRAM1 and SRAM2. CPU-only state in CCM. See [memory](#memory). |
| Flash and ART | Code, constants and immutable tables in Flash. PCM16 wavetable banks load from USB into RAM ([bank format](../engines/wavetable-flash-profile.md#bank-file-format)). |
| Timers and DMA | Timer-driven DMA output through the bounded R5 DAC service. |
| DIN, USB Device, USB Host, OLED, panel | C11 board services. Foreground work and storage waits are bounded so audio runs first. |
| DWT cycle counter | Normal and Timing builds include the producer cycle meter. Timing adds detailed profiling. |

- Select the least expensive algorithm that meets the playable sound and control contract.
- Timing from a different board or an overclock establishes no R5 capacity.

Platform references: [STM32F405RG datasheet](https://www.st.com/resource/en/datasheet/stm32f405rg.pdf), [RM0090](https://www.st.com/resource/en/reference_manual/rm0090-stm32f405-415-stm32f407-417-stm32f427-437-and-stm32f429-439-advanced-armbased-32bit-mcus-stmicroelectronics.pdf).

## Memory

| Pool | Capacity and range | Placement |
| --- | --- | --- |
| Flash | 1 MiB, `0x08000000–0x080FFFFF` | Bootloader: sectors 0–3, 64 KiB (`0x08000000–0x0800FFFF`). Application image: sectors 4–11, 960 KiB (`0x08010000–0x080FFFFF`). Wavetable banks are not stored in Flash. |
| SRAM1 | 112 KiB, `0x20000000–0x2001BFFF` | Application runtime (`ApplicationRuntime`, `.bss`), audio ring, DMA and peripheral buffers, preset job and sector buffers (see [preset job overlap](#preset-job-overlap)). Bootloader stack: top 16 KiB, `0x20018000–0x2001BFFF`. |
| SRAM2 | 16 KiB, `0x2001C000–0x2001FFFF` | `.sram2_bss`: `MorphStore` (at most 9,216 bytes, `morph_store_max_bytes`) and `preset::Candidate` (at most 7,152 bytes, `candidate_budget_bytes`). Top 16 bytes, `0x2001FFF0–0x2001FFFF`, hold the reset request. |
| CCM | 64 KiB, `0x10000000–0x1000FFFF` | CPU-only. Application: `SynthesisRuntime` (`.ccm_bss`), built-in saw table (`.ccm`, 19,712 bytes copied from Flash at startup) and the application stack, top 16 KiB (`0x1000C000–0x1000FFFF`). Never a DMA source or target. |

- Bank addresses, reservations and stack banks: [target definition](../../../../definitions/target/stm32f405.json). Generated constants: `firmware/generated/target/memory_layout.h`.
- At entry, `ApplicationRuntime` is constructed in SRAM1 `.bss`, `SynthesisRuntime` in CCM, and `MorphStore` and the preset candidate in SRAM2 `.sram2_bss` (`firmware/application/entry.cpp`). Each is counted separately from the stack and the preset job.
- `EuclideanStaging` (one pending and one library `EuclideanPrepared` per timbre, 608 bytes) lives in SRAM1 inside `ApplicationRuntime` (`application_runtime.h`). `SynthesisRuntime` owns the working and active Euclidean rhythms.
- `ProgramRandomizer` (one candidate sound and one undo sound per timbre; at most `program_randomizer_max_bytes` = 3,072 bytes) lives in SRAM1 inside `ApplicationRuntime` (`program_randomizer.h`).
- `GeneratedMidi` (64-message generated MIDI queue and per-timbre sent state) lives in SRAM1 inside `ApplicationRuntime`; `BlockHandoff` holds a pointer to it. Each `MidiTransmit` output adds a 64-message generated lane.
- Canonical ACID payload storage: 20 roles per timbre (16 working slots plus active, staged-edit, frozen-launch and preparation roles), 131 bytes each, 5,240 bytes for both timbres (`preset::acid_total_payload_bytes`).
- The layout identity excludes the application stack entry (`memory_layout_rendering._boot_contract`). Moving the application stack does not require bootloader service.
- Execute all code from Flash. No producer code is linked to RAM.
- Peak-overlap accounting counts both member states, live and staged controls, the ACID payloads, the whole-Project candidate, storage and USB bank loading. Transport buffers and CPU or DMA workspaces are counted separately. Storage is shared only across disjoint lifetimes.
- The [production builder](../../../../tools/slate_tools/build/production.py) reports Flash and per-bank RAM slack after stack and reset reservations. Timing diagnostics expose observed stack high-water per image.

### Preset job overlap

Linked SRAM1 ceilings for preset and storage overlap total 11,680 bytes (8,192 + 1,024 + 2,464). They are allocation ceilings for the implementation. Encoded maxima come from the [preset schema and codec](../control/preset-state-and-recovery.md#persistence-record-contract).

| Owner | Ceiling | Contents |
| --- | ---: | --- |
| Application job | 8,192 bytes (`application_job_budget_bytes`) | Request and adoption bookkeeping, the 132-byte Bank Select selector state and the 232-byte eight-entry MIDI recall FIFO (`MidiRecall`). A build-time check enforces this ceiling. |
| Block device and FAT32 | 1,024 bytes | Two 512-byte sector buffers shared by MSC transfers and sector-wise preset I/O. A command pins any sector it can still access. |
| Foreground service state | 2,464 bytes (`service_budget_bytes`) | Bounded USB Host and MSC state, FAT cursor (512-entry library folder scan), browse page, codec state, request and confirmation tokens, packed reply, parameter-read reply and raw chunk scratch, and terminal receipts. |

- The semantic candidate or immutable save and export snapshot (at most 7,152 bytes) lives in SRAM2 and is outside the job. It holds both sounds, retained sequencer state, the Euclidean step cells and all 32 working ACID slots.
- Job, sector and transport buffers use static zero-initializable storage. I/O buffers are aligned for the peripheral.
- Encoded records stream through sector and MIDI buffers. At most one candidate or save snapshot exists across confirmation, timeout and detach. Workspace is reused only after transport access ends.
- The overlap count includes live and successor controls, live and pending LINEAR and ACID data, the LINEAR capture draft, the MIDI parser and hardware buffers that overlap the job.

## Audio and foreground budgets

| Scope | Limit |
| --- | ---: |
| [Audio block deadline](../runtime/realtime-kernel.md#cadence-and-timer-ownership), 32 frames at 168 MHz | **127,904 cycles (761.33 µs)** |
| Sustained full-source dual SUB design target | 50,000 cycles/block |
| Dual-SUB producer qualification, direct and LINEAR | Peak ≤ 96,000 cycles/block (75 % of period) |
| Complete-instrument producer qualification | Peak ≤ 121,508 cycles/block (95 % of period) |
| Foreground service slice | Peak ≤ 16,800 cycles (100 µs) |

- Measure the complete producer through publication, including preemption. Report peak cycles against the applicable ceiling.
- Compare identical sound, events and configuration. Report minimum ring occupancy, USB Host and Device IRQ demand, audio output IRQ cost, timing overhead, MIDI service gaps, worst foreground slice, deadline misses, underruns and storage failures.
- Program and Project recall, engine changes and multi-field same-engine morph updates stage sound controls one step per foreground slice. Each slice stays within the slice budget.
- The panel is scanned and each panel event is handled in separate foreground slices. Public SysEx panel events join the physical event queue.
- Wavetable selection and [shared USB bank](../control/preset-state-and-recovery.md#shared-usb-banks) reads run in bounded foreground slices while audio continues. They never erase or program internal Flash.

## R5 musical qualification

- Use the normal production path and generated controls. Run OFF/direct, LINEAR CLOCK/NOTE, EUCLIDEAN DIRECT, LINEAR and ACID Euclidean driving, and native ACID CLOCK on every supported engine and legal A/B assignment.
- Use sustained and short notes, coincident releases and onsets, TIE, pitch bend and active filters. Use full-source SUB with Utility engaged for the dual-SUB gate, and exercise the supported bypass transition. Include alternating velocities with both SUB velocity depths active.
- Clocked source steps: 120 per second per timbre (`MAXIMUM_SOURCE_STEPS_PER_SECOND`), measured at representative tempo and at 300 BPM (`MAXIMUM_TEMPO_BPM`), 1/96 whole note. NOTE-trigger bursts are qualified separately.
- Test DIN, USB and internal clock, independent inputs and common-channel fanout. Exercise live publication and foreground save and recall while audio is active.
- Use the most expensive supported engine and mode mix, based on R5 measurements, for the whole-instrument ceiling. Include Wavetable bank switching with a companion, native Accent and Slide, and changed control preparation.
- Exercise incoming sound automation with musical traffic using the [supported MIDI control workload](../control/midi-control-and-sysex-protocol.md#qualification). Record patch, phrase, routing, timing configuration and duration.
- Check scheduled note and gate placement, capture-to-action latency for direct notes and releases, correct audible output, and zero unintended underruns, deadline misses, stuck notes, MIDI loss or numeric output faults. Nominal samples stay inside the output ceiling.
- Verify transport saturation separately through parser, queue bounds, scoped cleanup and resumption.

### Sequencer playback qualification

- Use the same musical qualification and dual-SUB ceiling with each selected sequencer mode and trigger.
- Verify authored roots without held MIDI notes, aligned A/B boundaries, and one sequenced timbre alongside direct MIDI on the other timbre. Repeat playback after save and recall.
- Cover START, STOP, CONTINUE, SPP, selected-clock loss and reacquisition, equal-sample NOTE triggers, Euclidean edits, ACID gate, Slide, TIE and REST deadlines, slot launch, and event and wrap publication.
- Exact scheduling is checked with host traces. Audible behavior, service demand and headroom are checked on R5.
