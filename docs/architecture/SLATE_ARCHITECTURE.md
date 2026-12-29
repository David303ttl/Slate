# Slate architecture

Map of the firmware as built. Owning contracts are linked per row.

## Module map

| Directory | Responsibility | Key files and types | Language | Owning spec |
| --- | --- | --- | --- | --- |
| `firmware/common` | Bounded primitives, instrument and cadence constants, panel decode, USB mass-storage protocol, SHA-256, wavetable bank decoding, modulation route availability | `instrument_limits.h`, `audio_cadence.h`, `service_limits.h`, `memory_placement.h`, `spsc_cursor.h`, `bounded_queue.h` (`BoundedQueue`), `usb_msc.h` (`UsbMsc`), `sha256.h` (`Sha256`), `wavetable_assets.h` (`WavetableBank`, `WavetableBankDecoder`), `wavetable_set.h` (`WavetableSet`), `modulation_routes.h` | C++17; C-compatible headers shared with `platform` | [Realtime kernel](specifications/runtime/realtime-kernel.md), [Preset state](specifications/control/preset-state-and-recovery.md#usb-a-block-transport), [Wavetable banks](specifications/engines/wavetable-flash-profile.md#bank-file-format), [Bootloader startup](specifications/platform/bootloader-maintenance-boundary.md#startup-implementation-contract), [Modulation](specifications/runtime/modulation-contract.md) |
| `firmware/core` | Synthesis kernel, control publication, engine registry, prepared control views, modulation program and sources, envelopes, filters, oscillator rows, pitch, master gain | `synthesis_kernel.h` (`BasicSynthesisKernel`, `ControlPublication`, `ControlSnapshot`, `EngineDeclaration`, `EngineSet`, `EngineRegistryEntry`), `synthesis_kernel_render_impl.h` (`render_block`, `prepare_block`), `modulation_program.h` (`ModulationProgram`, `ModulationRuntime`), `envelope.h` (`EnvelopeState`, `AmplifierGain`), `synthesis_filter.h` (`SynthesisFilter`), `utility_filter.h` (`UtilityFilter`), `operator_envelope.h` (`OperatorEnvelope`), `shared_pitch.h` (`SharedPitchService`), `output_gain.h` (`MasterOutputGain`) | C++17 | [Engine lifecycle](specifications/engines/engine-voice-lifecycle.md), [Signal path](specifications/runtime/signal-path.md), [Filter profiles](specifications/engines/synthesis-filter-providers.md), [Modulation](specifications/runtime/modulation-contract.md), [Shared parameters](specifications/runtime/shared-parameter-contract.md) |
| `firmware/engines` | Five production engines, the shared articulation base, per-engine sources and control values | `acid_engine.h` (`AcidEngine`), `sub_engine.h` (`SubEngine`), `wavetable_engine.h` (`WavetableEngine`), `fm_engine.h` (`FmEngine`), `kick_engine.h` (`KickEngine`), `articulated_engine.h` (`ArticulatedEngine`), `*_source.h`/`*_source.cpp`, `*_control_values.h`, `engine_modulation.h`, `velocity_response.h` | C++17 | [Engine lifecycle](specifications/engines/engine-voice-lifecycle.md) and the engine specs in [Engines](#engines) |
| `firmware/application` | Foreground runtime: audio producer, block handoff, service loop, MIDI, SysEx, panel, display, status, presets, FAT32 storage, wavetable residency, sequencers, Acid pattern interpretation, application image entry | `application_runtime.h` (`ApplicationRuntime`), `audio_producer.h` (`AudioProducer`), `block_handoff.h` (`BlockHandoff`), `synthesis_runtime.h` (`SynthesisRuntime`), `foreground.h` (`service_slice`), `midi_service.h` (`MidiService`), `panel_service.h` (`PanelService`), `public_sysex_service.h` (`PublicSysExService`), `preset_lifecycle.h` (`PresetLifecycle`), `preset_codec.h` (`preset::Codec`, `preset::Candidate`), `preset_layout.h` (`preset::Kind`), `storage_arbiter.h` (`StorageArbiter`), `fat32.h` (`Fat32`), `wavetable_residency.h` (`WavetableResidency`), `sequencer_runtime.h` (`SequencerRuntime`), `direct_midi_owner.h` (`DirectMidiInputOwner`), `usb_audio_stream.cpp` (`slate_usb_audio_publish`), `entry.cpp` (`slate_image_main`) | C++17 | [Performance runtime](specifications/runtime/performance-runtime-and-publication.md), [Preset state](specifications/control/preset-state-and-recovery.md), [MIDI and SysEx](specifications/control/midi-control-and-sysex-protocol.md), [Operator panel](specifications/control/operator-ui-and-scale-contract.md), [Physical MIDI](specifications/control/physical-midi-service-and-resource-contract.md) |
| `firmware/platform` | Board, clocks, startup, interrupts, audio output (TIM8, DMA2, SPI1, LDAC), MIDI capture, USB device and host ports, panel and display, Flash programming, reset capture | `startup.c` (`Reset_Handler`), `audio.c` (`DMA2_Stream3_IRQHandler`), `audio_ring.c` (`slate_audio_publish`, `slate_audio_take_block`), `audio_output.h` (`slate_audio_frame`, `slate_audio_encode`), `audio_hardware.h` (`slate_audio_hw_queue_block`), `cycles.c`, `midi_capture.c`, `usb_device.c`, `usb_host_port.c`, `usb_audio_endpoint.c`, `flash_program.c`, `application_flash.h`, `reset_capture.c`, `transfer.c` | C11 | [Realtime kernel](specifications/runtime/realtime-kernel.md), [Bootloader boundary](specifications/platform/bootloader-maintenance-boundary.md), [Physical MIDI](specifications/control/physical-midi-service-and-resource-contract.md), [F405 resource envelope](specifications/platform/f405-resource-envelope.md) |
| `firmware/boot` | Boot decision: reset action, panel entry sampling, image admission, reset record, maintenance menu state | `control.h` (`select_boot`, `BootAction`, `BootDecision`), `image_admission.h` (`admit_image`, `ImageAdmission`), `panel_input.h` (`sample_entry`, `EntryInput`), `reset_contract.h` (`slate_reset_record`, `slate_reset_writer`), `maintenance_display.cpp` | C++17 | [Entry and reset requests](specifications/platform/bootloader-maintenance-boundary.md#entry-and-reset-requests), [Application validation and handoff](specifications/platform/bootloader-maintenance-boundary.md#application-validation-and-handoff) |
| `firmware/bootloader` | Bootloader image: maintenance runtime, USB Drive exposure, file picker, firmware installation into application sectors | `entry.cpp` (`slate_image_main`), `maintenance_runtime.h` (`run_maintenance`), `usb_drive.h` (`UsbDrive`), `maintenance_files.h` (`MaintenanceFiles`, `MaintenanceMedia`), `maintenance_install.h`, `maintenance_picker.h`, `platform_adapters.h` | C++17 | [Maintenance boundary](specifications/platform/bootloader-maintenance-boundary.md#maintenance-boundary), [USB Drive](specifications/platform/bootloader-maintenance-boundary.md#usb-drive), [Firmware from USB](specifications/platform/bootloader-maintenance-boundary.md#firmware-from-usb), [USB DFU](specifications/platform/bootloader-maintenance-boundary.md#usb-dfu) |
| `firmware/runtime` | C library and math-error shims: `memset`, `memcpy`, `__errno` | `memory.cpp` (`memset`, `memcpy`), `math_error.cpp` (`__errno`) | C++17 | [Memory placement](specifications/platform/f405-resource-envelope.md#memory) |
| `firmware/generated` | Generated authority for target layout and linker scripts, parameters and bindings, MIDI and SysEx wire, editor catalog, diagnostics, DSP catalogs, wavetable format, boot reasons | `parameters/parameters.h`, `parameters/engine_metadata.h` (`EngineId`), `parameters/preset_bindings.h`, `target/memory_layout.h`, `target/*_memory.ld`, `common/public_sysex_format.h`, `midi/editor_catalog.h`, `diagnostics/diagnostic_format.h`, `diagnostics/timing_scopes.h`, `dsp/*.h`, `wavetables/wavetable_format.h`, `boot/maintenance.h` | C++17; `target/` headers compile as C11 and C++17 | [Shared parameters](specifications/runtime/shared-parameter-contract.md), [Target allocation](specifications/platform/bootloader-maintenance-boundary.md#generated-target-allocation), [Public SysEx](specifications/control/midi-control-and-sysex-protocol.md#public-sysex), [Cycle diagnostics](specifications/runtime/realtime-kernel.md#cycle-diagnostics), [Bank file format](specifications/engines/wavetable-flash-profile.md#bank-file-format) |

## Composition

### Audio block path

| Order | Function | Location | Action |
| --- | --- | --- | --- |
| 1 | `DMA2_Stream3_IRQHandler` | `firmware/platform/audio.c` | Releases the finished block and queues the next one (`queue_next`). Transport is TIM8 compare events, DMA2 requests, SPI1 words, and one LDAC latch per frame. |
| 2 | `slate_audio_take_block`, `slate_audio_release_block` | `firmware/platform/audio_ring.c` | Consumer side of the 128-frame output ring (`slate_audio_ring_state`). |
| 3 | `ApplicationRuntime::refill_audio`, `refill_audio`, `produce_audio_block` | `firmware/application/application_runtime.cpp`, `audio_producer.cpp` | Runs before each service slice. Produces blocks when ring occupancy is at or below `SLATE_AUDIO_LOW_WATERMARK_FRAMES`, up to `SLATE_AUDIO_REFILL_FRAMES`. |
| 4 | `ApplicationRuntime::render_audio_block` | `firmware/application/application_runtime.cpp` | Producer callback (`AudioProducer::render_block_`). Calls `PresetLifecycle::before_audio_render` when adoption is pending. |
| 5 | `SynthesisRuntime::render_audio` → `BlockHandoff::render` | `firmware/application/synthesis_runtime.h`, `block_handoff.cpp` | Entry to block rendering. |
| 6 | `BlockHandoff::prepare_render` → `BasicSynthesisKernel::prepare_block` | `firmware/application/block_handoff.cpp`, `firmware/core/synthesis_kernel_render_impl.h` | Advances engine bindings and lifecycle, then calls `prepare_block`, which adopts control snapshots (row 7). |
| 7 | `ControlPublication::block_candidate`, `ControlPublication::publish_successor` | `firmware/core/synthesis_kernel.cpp` | Adopts a validated pending snapshot as the active one. A rejected candidate clears its pending slot. |
| 8 | `BlockHandoff::collect_events` → `render_until` → `BasicSynthesisKernel::render_block` | `firmware/application/block_handoff.cpp`, `firmware/core/synthesis_kernel_render_impl.h` | Collects MIDI, sequencer and direct input events, then renders per-timbre spans. Per-timbre Level and Mute apply in the kernel. |
| 9 | `BlockHandoff::convert_output` → `convert_output_samples` | `firmware/application/block_handoff.cpp` | MIX (`mix_output_blend`) or SPLIT (`split_output_blend`) routing, `MasterOutputGain` gain, then `OutputSafety::convert` or `convert_mono`. |
| 10 | `slate_audio_publish`, `slate_audio_publish_silence`, `slate_audio_encode` | `firmware/platform/audio_ring.c`, `audio_output.h` | Writes the DAC words of the block into the output ring. |
| 11 | `slate_usb_audio_publish` | `firmware/application/usb_audio_stream.cpp` | USB audio copy of the same block. |

### Foreground service loop

`ApplicationRuntime::run` calls `foreground_iteration` in an endless loop. Each service runs in `service_slice` (`firmware/application/foreground.h`), which calls `refill_audio` first and counts an overrun when the slice exceeds `SLATE_SERVICE_SLICE_LIMIT_US`.

| Order | Service | Owner | Work |
| --- | --- | --- | --- |
| 1 | `service_usb` | `slate_platform_usb_service` | USB device service. |
| 2 | `msc_.step` | `UsbMsc` | USB mass-storage transport. |
| 3 | `storage_.step`, `presets_.cancel_panel`, `sync_panel_feedback` | `Fat32`, `PresetLifecycle` | FAT32 volume service and panel feedback. |
| 4 | `storage_job_.step` | `PresetStorageWorkspace` | Bounded preset save and load job, admitted by `StorageArbiter::admits`. |
| 5 | `wavetable_residency_.step` | `WavetableResidency` | Resident wavetable bank loading. |
| 6 | `service_bank_edit`, `service_bank_browse` | `WaveBankWork` | Bank edit and browse. |
| 7 | `service_morph_banks`, `morph_.step_foreground` | `PresetMorph` | Morph bank residency and foreground blend. |
| 8 | `randomizer_.step_foreground`, while a roll runs | `ProgramRandomizer` | Program randomizer generation and staging. |
| 9 | `service_presets` | `PresetLifecycle` | Preset browser and recall. |
| 10 | `service_midi` | `MidiService` with `accept_sysex` and `observe_midi_short` callbacks | Physical MIDI input. |
| 11 | `presets_.service_midi_recalls`, `service_public_midi` | `PresetLifecycle`, `PublicSysExService` | MIDI recall and public MIDI and SysEx. |
| 12 | `midi_tx_.service` | `MidiTransmit` | MIDI output. |
| 13 | `service_midi_edit` | `MidiEditDispatcher` | Staged MIDI sound edits against published controls. |
| 14 | `sample_panel`, `service_panel_event` | `PanelService` | Panel scan and events. |
| 15 | `sound_panel_.apply_pending_edit` | `SoundPanel` | Pending sound edit. |
| 16 | `service_display`, `submit_display_frame` | `DisplayService` | Display frame. |
| 17 | `service_status`, `submit_status_frame` | `SoundPanel` into `ApplicationStatus` | Status frame. |
| 18 | `service_diagnostics` | `DiagnosticSnapshot` | Diagnostics, `SLATE_TIMING` builds only. |

### Control publication

| Order | Context | Function | Action |
| --- | --- | --- | --- |
| 1 | Foreground staging | `SynthesisRuntime::set_parameter` → `ControlPublication::stage_parameter` | Parameter edit staged onto the pending slot. |
| 2 | Foreground staging | `SynthesisRuntime::stage_engine` → `BasicSynthesisKernel::stage_binding_successor` | Engine change staged as a binding successor. |
| 3 | Foreground staging | `SynthesisRuntime::stage_morph` → `ControlPublication::stage_morph` | Morph blend staged from `PresetMorph`. |
| 4 | Audio, block start | `BlockHandoff::prepare_render` → `BasicSynthesisKernel::prepare_block` | Pending candidate prepared against the active `ControlSnapshot`. |
| 5 | Audio, block start | `ControlPublication::publish_successor` | Prepared successor becomes the active snapshot. |

## Engines

| Engine | `EngineId` | Declaration | Source files | Spec |
| --- | --- | --- | --- | --- |
| Acid | `EngineId::acid` (2) | `AcidEngine` (`firmware/engines/acid_engine.h`) | `acid_engine.cpp`, `acid_controls.cpp`, `acid_pitch.cpp`, `acid_control_values.h`; `firmware/application/acid_interpreter.cpp`, `acid_pattern.h` | [Acid](specifications/engines/acid-engine.md) |
| SUB | `EngineId::subtractive` (0) | `SubEngine` (`firmware/engines/sub_engine.h`) | `sub_engine.cpp`, `sub_source.cpp`, `sub_controls.cpp`, `sub_control_values.h` | [SUB](specifications/engines/sub-engine.md) |
| Wavetable | `EngineId::wavetable` (1) | `WavetableEngine` (`firmware/engines/wavetable_engine.h`) | `wavetable_engine.cpp`, `wavetable_source.cpp`, `wavetable_control_values.h`; `firmware/application/wavetable_residency.h`, `wavetable_storage.h` | [Wavetable](specifications/engines/wavetable-engine.md), [USB banks](specifications/engines/wavetable-flash-profile.md) |
| FM | `EngineId::fm` (3) | `FmEngine` (`firmware/engines/fm_engine.h`) | `fm_engine.cpp`, `fm_source.cpp`, `fm_control_values.h`; `firmware/core/operator_envelope.cpp` | [FM](specifications/engines/fm-engine.md) |
| Kick | `EngineId::kick` (4) | `KickEngine` (`firmware/engines/kick_engine.h`) | `kick_engine.cpp`, `kick_source.h`, `kick_click.h`, `kick_contour.h`, `kick_highpass.h` | [Kick](specifications/engines/kick-engine.md) |

- Lifecycle: [Engine and articulation lifecycle](specifications/engines/engine-voice-lifecycle.md). `EngineDeclaration`, `EngineSet` and `BasicSynthesisKernel` are in `firmware/core/synthesis_kernel.h`. `ProductionEngineSet` and `SynthesisKernel` are in `firmware/application/production_engines.h`.
- SUB, Wavetable, FM and Kick derive from `ArticulatedEngine` (`firmware/engines/articulated_engine.h`). Acid does not.
- Engine IDs are generated in `firmware/generated/parameters/engine_metadata.h`.
- Shared DSP: [Oscillator waveforms](specifications/engines/oscillator-waveforms.md), [Shared pitch](specifications/engines/shared-pitch.md), [Filter profiles](specifications/engines/synthesis-filter-providers.md).

## Memory and timing placement

| Budget | Value | Source |
| --- | --- | --- |
| Core clock | 168 MHz | `SLATE_CORE_CLOCK_HZ` (`firmware/common/audio_cadence.h`) |
| Audio block | 32 frames × 3,997 cycles = 127,904 cycles | `SLATE_AUDIO_BLOCK_FRAMES`, `SLATE_AUDIO_FRAME_CYCLES`, `SLATE_AUDIO_BLOCK_CYCLES` |
| Native rate | 168 MHz ÷ 3,997 ≈ 42.03 kHz | `audio_native_rate_hz` |
| Foreground service slice | 16,800 cycles = 100 µs | `SLATE_SERVICE_SLICE_LIMIT_US` (`firmware/common/service_limits.h`) |
| Application stack | 16 KiB at the top of CCM, `0x1000C000`–`0x1000FFFF` | `firmware/generated/target/application_memory.ld` |
| Bootloader stack | 16 KiB at the top of SRAM1, `0x20018000`–`0x2001BFFF` | `firmware/generated/target/bootloader_memory.ld` |

| Region | Range | Contents |
| --- | --- | --- |
| SRAM1 | `0x20000000`–`0x2001BFFF` (112 KiB) | `.bss`: `ApplicationRuntime` (`firmware/application/entry.cpp`), its `AudioProducer` block, `EuclideanStaging`, `PresetStorageWorkspace` buffers, `WavetableResidency` PCM, output ring `slate_audio_ring` (`firmware/platform/audio_ring.c`). `.flash_busy`: Flash-programming routine run from SRAM1. DMA buffers. |
| SRAM2 | `0x2001C000`–`0x2001FFFF` (16 KiB) | `.sram2_bss`: `MorphStore` (`firmware/application/preset_morph.h`) and `preset::Candidate` (`firmware/application/preset_codec.h`). Reset request, 16 bytes at `0x2001FFF0`. |
| CCM | `0x10000000`–`0x1000FFFF` (64 KiB; the top 16 KiB is the application stack) | `.ccm_bss`: `SynthesisRuntime` (`entry.cpp`), engine state and scratch (`StateRegion` with `SLATE_CPU_DATA`, `synthesis_kernel.h`). `.ccm`: `builtin_saw_packed` (`SLATE_CPU_TABLE`, `firmware/generated/dsp/builtin_saw_rows.h`), copied at startup by `Reset_Handler`. Never a DMA source. |
| Flash | `0x08000000`–`0x080FFFFF` (1 MiB) | Bootloader, sectors 0–3 (`0x08000000`–`0x0800FFFF`). Application, sectors 4–11 (`0x08010000`–`0x080FFFFF`): vector table at `0x08010000`, image metadata at `+512`, code and read-only data. |

Full budgets and placement rules: [F405 resource envelope](specifications/platform/f405-resource-envelope.md#audio-and-foreground-budgets), [memory](specifications/platform/f405-resource-envelope.md#memory).

## Generated sources

Generators live in `tools/slate_tools/generation/`. The `generate` task in `tools/slate_tools/contract.py` writes every output below. The `check` task runs the same generators with `check=True` and fails on stale bytes.

| Output (`firmware/generated/`) | Generator | Definition inputs (`definitions/`) |
| --- | --- | --- |
| `target/memory_layout.h`, `memory_layout.json`, `application_format.h`, `application_memory.ld`, `bootloader_memory.ld` | `memory_layout.py`, `memory_layout_rendering.py` | `target/stm32f405.json` |
| `parameters/parameters.h`, `parameters.cpp`, `engine_metadata.h`, `preset_bindings.h`, `preset_limits.json`, `midi_map.json` | `parameters.py`, `parameter_rendering.py`, `preset_bindings.py`, `templates/*.in` | `parameters/parameters.json`, `parameters/identities.json`, `parameters/nrpn_layout.json`, `presets/categories.json` |
| `midi/editor_catalog.h`, `midi/editor_catalog.json` | `editor_catalog.py` (called from `parameters.generate`) | Parameter definition and the MIDI wire contract (`midi/wire.json`) |
| `common/display_geometry.h`, `common/midi_wire.h`, `common/public_sysex_format.h`, `common/usb_names.h` | `shared_contracts.py` (called from the diagnostics and maintenance generators) | `platform/display.json`, `platform/usb.json`, `midi/wire.json`, `parameters/parameters.json`, and the generated `firmware/generated/parameters/preset_limits.json` |
| `dsp/builtin_saw_rows.h` | `oscillator_waveforms.py` | `dsp/oscillator_waveforms.json` |
| `dsp/envelope_shapes.h` | `envelope_shapes.py` | `dsp/envelope_shapes.json` |
| `dsp/fm_algorithms.h` | `fm_algorithms.py` | `dsp/fm_algorithms.json` |
| `dsp/fm_ratios.h` | `fm_ratios.py` | `dsp/fm_ratios.json` |
| `dsp/scales.h` | `scales.py` | `dsp/scales.json` |
| `diagnostics/diagnostic_format.h`, `diagnostic_format.json`, `diagnostic_metadata.h`, `audio_load_display.h` | `diagnostics.py` | `diagnostics/runtime.json` |
| `diagnostics/timing_scopes.h` | `diagnostic_profile.py` | `diagnostics/runtime.json` |
| `boot/maintenance.h`, `boot/image_reasons.h` | `maintenance.py` | `boot/maintenance.json` |
| `wavetables/wavetable_format.h` | `wavetable_format.py` | `wavetables/format.json` |

The parameter generator also writes the reference tables in `docs/generated/parameters`.

## Spec index

| Spec | Scope |
| --- | --- |
| [engines/acid-engine.md](specifications/engines/acid-engine.md) | Acid engine: oscillator, pitch transition and Slide, Accent, envelopes, semantic controls |
| [engines/engine-voice-lifecycle.md](specifications/engines/engine-voice-lifecycle.md) | Engine and articulation lifecycle: mono member admission, engine boundary, articulation actions, physical voice handles, binding changes |
| [engines/fm-engine.md](specifications/engines/fm-engine.md) | FM engine: operators, algorithms, modulation law, operator envelopes, controls, lifecycle, factory programs |
| [engines/kick-engine.md](specifications/engines/kick-engine.md) | Kick engine: pitch, layers, body high-pass, click synthesis, envelopes, panel and MIDI, factory programs |
| [engines/oscillator-waveforms.md](specifications/engines/oscillator-waveforms.md) | Shared oscillator waveforms: ownership, noise generator, pitch and level selection, built-in rows |
| [engines/shared-pitch.md](specifications/engines/shared-pitch.md) | Shared pitch: identity and domains, pitch shape, processing order, common-key modulation |
| [engines/sub-engine.md](specifications/engines/sub-engine.md) | Mono subtractive (SUB) engine: signal path and source, pitch and articulation, semantic controls, direct SUB route |
| [engines/synthesis-filter-providers.md](specifications/engines/synthesis-filter-providers.md) | Synthesis filter profiles: standard resonant low-pass and character low-pass types |
| [engines/wavetable-engine.md](specifications/engines/wavetable-engine.md) | Wavetable engine: oscillators, lookup and phase, controls, SUB and direct route, asset identity, banks and FM |
| [engines/wavetable-flash-profile.md](specifications/engines/wavetable-flash-profile.md) | USB wavetable banks and RAM playback: bank file format, runtime lookup, selection and residency |
| [control/midi-control-and-sysex-protocol.md](specifications/control/midi-control-and-sysex-protocol.md) | MIDI sound control and diagnostic transport: generated-parameter edits, CC and NRPN, Program Change, public SysEx |
| [control/operator-ui-and-scale-contract.md](specifications/control/operator-ui-and-scale-contract.md) | Operator panel and workflows: page layout, play and edit, screensaver, program selection, MIDI settings |
| [control/physical-midi-service-and-resource-contract.md](specifications/control/physical-midi-service-and-resource-contract.md) | Physical MIDI service: DIN and USB capture, parser, queue admission, filters and MIDI Thru |
| [control/preset-state-and-recovery.md](specifications/control/preset-state-and-recovery.md) | Preset state and storage: volume and slots, USB-A block transport, persistence record, shared USB banks, morph |
| [control/factory-programs.md](specifications/control/factory-programs.md) | Factory Programs: banks B000–B027, names, sources, categories, shared banks |
| [platform/bootloader-maintenance-boundary.md](specifications/platform/bootloader-maintenance-boundary.md) | Bootloader: Flash allocation, entry and reset requests, USB Drive, firmware from USB, USB DFU, image encoding |
| [platform/f405-resource-envelope.md](specifications/platform/f405-resource-envelope.md) | F405 resource envelope: target use, memory placement, audio and foreground budgets, R5 musical qualification |
| [runtime/signal-path.md](specifications/runtime/signal-path.md) | Signal path: whole-synth and per-engine flow, Utility filter, low-pass and Drive placement, AMP/VCA, Direct lanes, kernel stage, output safety |
| [runtime/loop-length-and-conditions.md](specifications/runtime/loop-length-and-conditions.md) | Loop length and step conditions: clock arithmetic, sequencer counters, step durations, COND catalog |
| [runtime/modulation-contract.md](specifications/runtime/modulation-contract.md) | Envelope and modulation: ownership, LFOs, composition and depth, sources, envelope contract |
| [runtime/performance-routing-and-note-ownership.md](specifications/runtime/performance-routing-and-note-ownership.md) | Performance routing: musical authority, input precedence, roots, sustain and capture, note lifecycle |
| [runtime/performance-runtime-and-publication.md](specifications/runtime/performance-runtime-and-publication.md) | Performance runtime: modes and triggers, shared transport, pattern and Euclidean sequencing, publication identity |
| [runtime/realtime-kernel.md](specifications/runtime/realtime-kernel.md) | F405 realtime kernel: audio output service (SPI, DMA, TIM8), output ring, cadence, cycle diagnostics, interrupt hierarchy |
| [runtime/shared-parameter-contract.md](specifications/runtime/shared-parameter-contract.md) | Parameter descriptor and value contract: authored schema, identities, DSP translation, generated interface, persistence and MIDI projection |
| [tooling/development-tooling-boundary.md](specifications/tooling/development-tooling-boundary.md) | Local development and standalone F405 build: environment and commands, builds, timing-build isolation, licensing gate |
| [tooling/slate-manager.md](specifications/tooling/slate-manager.md) | Slate Manager: navigation, application update, projects and preset slot files, library previews, shared wavetable banks, packaging |
| [tooling/slate-vst3-editor.md](specifications/tooling/slate-vst3-editor.md) | Slate VST3 Editor: host integration, threading, window layout, automation catalog, operator coverage |
