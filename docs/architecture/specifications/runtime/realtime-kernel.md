# F405 realtime kernel

[Signal path](signal-path.md) · [F405 resource envelope](../platform/f405-resource-envelope.md)

## Contract

- Target: STM32F405 R5, 168 MHz (`SLATE_CORE_CLOCK_HZ`, `firmware/common/audio_cadence.h`).
- Native rate: 168,000,000 / 3,997 ≈ 42,031.52 Hz (`audio_native_rate_hz`). Producer block: 32 frames (`SLATE_AUDIO_BLOCK_FRAMES`).
- Two mono timbres (`voice_allocation_timbre_count`, `firmware/common/instrument_limits.h`).
- Fixed storage, binary32 and bounded integer arithmetic. Build gates: [tooling boundary](../tooling/development-tooling-boundary.md).
- Startup FPU state (`slate_fpscr_apply_contract`, `firmware/platform/fpu.h`): round-to-nearest, flush-to-zero, default NaN, alternative half precision disabled.
- CPU-only data uses CCM (`SLATE_CPU_DATA`, `firmware/common/memory_placement.h`). DMA-visible buffers stay in SRAM1 or SRAM2.
- Audio and engine ownership: [signal path](signal-path.md).

## Audio output service

Functional acceptance: [physical MIDI/resource contract](../control/physical-midi-service-and-resource-contract.md#diagnostic-peripheral-acceptance).

### Wire encoding

- SPI1 (`firmware/platform/audio_hardware.h`): SCK PB3, MOSI PB5. `SLATE_AUDIO_SPI_CONTROL` = `0xCB54`: one-line transmit, 16-bit, software NSS, master, mode 0, `/8` prescaler (APB2 84 MHz gives 10.5 MHz).
- Chip selects: PB4 right device, PB9 left device. PC12 is the shared active-low LDAC (`firmware/platform/board_pins.h`).
- Four phases per stereo frame (`slate_audio_encode`, `firmware/platform/audio_output.h`):

| Phase | Device | Word |
| --- | --- | --- |
| 0 | Right (PB4) | `0x3000 \| (right >> 6)` |
| 1 | Left (PB9) | `0x3000 \| (left >> 6)` |
| 2 | Right (PB4) | `0xB000 \| (right & 0x3F)` |
| 3 | Left (PB9) | `0xB000 \| (left & 0x3F)` |

- `0x3000` writes DAC A (upper 12 code bits), `0xB000` writes DAC B (low 6 code bits).
- Phase intervals: 999, 999, 999 and 1000 timer cycles (`SLATE_AUDIO_SHORT_PHASE_CYCLES`, `SLATE_AUDIO_LONG_PHASE_CYCLES`).

### DMA transport

TIM8 compare events start each phase's DMA requests (`firmware/platform/audio_hardware.h`, `firmware/platform/audio.c`):

| Request | Timer cycles | DMA2 channel 7 stream | Write |
| --- | --- | --- | --- |
| UP | Phase end | 1 | Next phase period (`slate_audio_periods`) |
| CH1 | 8 | 2 | Device select GPIOB BSRR (`slate_audio_selects`) |
| CH3 | 40 | 4 | LDAC low, phase 0 only (`slate_audio_latch_low`) |
| CH4 | 80 | 7 | LDAC high, phase 0 only (`slate_audio_latch_high`) |
| CH2 | 120 | 3 | SPI1 data word (completion interrupt source) |

- Timing margins cite [DS21897A](https://ww1.microchip.com/downloads/en/DeviceDoc/21897A.pdf) in `audio_hardware.h`.
- Startup priming (`slate_platform_audio_init`) writes silence with CPU transfers in the same phase order, then latches LDAC.

### Faults and stop

- Fault (`audio.c:fault`): DMA or direct-mode error, SPI error flag at block completion. Closes the ring, stops TIM8 and the streams, releases both chip selects, leaves LDAC inactive, increments `output_faults`, state `SLATE_AUDIO_FAULT_HELD`.
- Fault-held output keeps the last latched DAC words. Fault-held is not confirmed silence.
- No retry or restart from the interrupt.
- Stop (`slate_platform_audio_request_stop`): closes publication, sets `SLATE_AUDIO_STOPPING`, sets `discard_pending`. The ISR queues the remaining blocks, then one silent block; the transport stops after a whole silent block has played.
- Stop deadline (`SLATE_AUDIO_STOP_DEADLINE_US`): three blocks, one frame and `SLATE_SERVICE_SLICE_LIMIT_US`. Expiry calls the fault path (`slate_platform_audio_service_stop`). A stop request in fault-held state reports fault-held.
- Recovery (`start_audio_session`, `firmware/application/audio_producer.cpp`): with audio stopped, reinitialize SPI and transport, reset the ring, refill, then start. Failed initialization stays fault-held.
- `slate_platform_audio_start` requires `SLATE_AUDIO_PREFILL_FRAMES` published frames and no pending discard.

### Output ring

- `struct slate_audio_ring_state` (`firmware/platform/audio_ring.c`, .bss in SRAM1): 128 stereo frames (`SLATE_AUDIO_RING_FRAMES`) as 16-bit DAC words, 1,024 payload bytes; one silent block, 256 bytes.
- Frames: interleaved left/right codes in `0..262143` (`SLATE_AUDIO_CODE_MAX`). Publication clamps each code. Zero-signal code `131071` (`SLATE_AUDIO_SILENCE`) encodes to words `0x37FF` and `0xB03F`.
- Cursors: `slate_spsc_cursor` read and write, monotonic 32-bit frame counts from the reset origin. Slot index is `(cursor − origin) mod 128`; occupancy is `write − read` in `0..128`.
- Producer (`publish_block`): requires an open ring (`accepting`) and 32 free frames. Publishes the write cursor with release ordering after all words are written. Acquires the read cursor before reusing slots.
- Consumer: `DMA2_Stream3_IRQHandler` acquires the write cursor (`slate_audio_take_block`) and releases the read cursor after completion (`slate_audio_release_block`).
- Silent reuse: 128 consecutive silent frames fill the ring with silence (`silent_frames`). Further silent blocks only advance the write cursor. Frame publication resets `silent_frames`.
- Reset (`slate_audio_ring_reset`) and close (`slate_audio_ring_close`) run only with the consumer stopped and no active producer.
- Thresholds: prefill 64 frames (`SLATE_AUDIO_PREFILL_FRAMES`), low watermark 64 (`SLATE_AUDIO_LOW_WATERMARK_FRAMES`), refill target 96 (`SLATE_AUDIO_REFILL_FRAMES`, `refill_audio`). These schedule refills; they are not occupancy extrema.
- Underrun (`queue_next`): silence is queued without advancing the read cursor; `underrun_frames` += 32 per block; `underrun_episodes` increments on each entry into starvation.
- Recovery after starvation resumes at the oldest published block (`taken` cursor). No reset or cursor skip.
- USB Audio receives each block after successful publication (`slate_usb_audio_publish`).

### Instrumentation

- `struct slate_audio_counters` (`slate_platform_audio_counters`): `underrun_frames`, `underrun_episodes`, `output_faults`. All saturating (`slate_saturating_add`, `slate_saturating_increment`).
- `AudioProducer` deadline misses: counted after publication when elapsed time reaches the block duration rounded up to whole microseconds (`audio_block_duration_us`).
- Foreground overruns: `service_slice` (`firmware/application/foreground.h`) counts slices longer than `SLATE_SERVICE_SLICE_LIMIT_US`.
- Ingress loss: saturating `lost` counters in `firmware/platform/midi_capture.c`.
- Aggregation runs in foreground. Elapsed time uses `slate_platform_time_us`.

## Cadence and timer ownership

- TIM8 (`SLATE_AUDIO_TIMER_BASE`) runs from the 168 MHz timer clock (APB2 84 MHz, timer multiplier 2) with prescaler 0.
- Frame: 999 + 999 + 999 + 1000 = 3,997 cycles (`SLATE_AUDIO_FRAME_CYCLES`). Block: 127,904 cycles (`SLATE_AUDIO_BLOCK_CYCLES`), about 761.333 µs.
- ARR preload is off. The first phase (index 0) starts at ARR = 998.
- Update requests write `slate_audio_periods[4]`: entry `i` is the period minus one of the phase that begins at update `i`.
- The timer sets SPI transport timing only; DSP rate is `audio_native_rate_hz`.

## Cycle diagnostics

### Ownership

- `slate_platform_cycles_init` / `slate_platform_cycles_now` (`firmware/platform/cycles.c`) own DWT CYCCNT.
- Init enables trace and the counter, then checks that the counter advances. Returns 0 when the counter is absent or does not advance.
- Application startup (`firmware/application/application_runtime.cpp`) stores the result as `timing_available`. The bootloader has no cycle meter.

### Cycle measurements

- DAC ISR (`firmware/platform/audio.c`, `SLATE_TIMING_DAC_ISR`).
- Producer block from start through publication (`AudioProducer` in `firmware/application/audio_producer.cpp`). Only published blocks update `AudioLoad`: `current_cycles`, `worst_cycles`, `sampled`.
- Foreground slices (`service_slice`, `foreground.h`).
- OTG_FS device ISR (`firmware/platform/usb_device.c`) and OTG_HS host ISR (`firmware/platform/usb_host_port.c`). Counts and peaks include preemption.
- Deltas use unsigned subtraction. `tests/host/audio.cpp` starts the counter near `UINT32_MAX`.
- `reset_audio_load_peak` clears the producer peak. Lifetime timing counters are not affected.
- The audio ring records the lowest remaining frame count after each consume since reset, `slate_audio_ring_minimum`; zero on starvation.

### Scope catalog

Source: [timing scope definitions](../../../../definitions/diagnostics/runtime.json) (`profile.groups`, `profile.scopes`).

| Group | Bit | Scope contents |
| --- | --- | --- |
| `baseline` | 0 | `dac_isr`, `producer`, `foreground`, `block_prepare`, `event_collection`, `event_render`, `output_conversion`, `collector_commit` |
| `engine` | 1 | Per-timbre prepare and render callbacks, `note_action`, `pitch_conversion`, `preset_adoption` |
| `dsp` | 2 | Per-timbre DSP callbacks (pitch span, source, utility, lowpass, envelope/VCA, control destinations) |
| `foreground` | 4 | `usb`, `midi`, `diagnostics`, `panel`, `display`, `status`, `host` and host sub-scopes |
| `dsp_detail` | 8 | Timing build only: `scratch_dsp_a`/`b` |
| `runtime_detail` | 16 | Timing build only: MIDI slices, status slices, `midi_edit_stage` children, `scratch_runtime_a`/`b` |

- Host sub-scopes: `host_controller`, `sector_wait`, `fat_traversal`, `record_io`, `record_codec`, `preset_snapshot`.
- MIDI runtime slices: `midi_input`, `midi_public`, `midi_transmit`, `midi_edit_resolve`, `midi_edit_apply`, `midi_edit_stage`. Under `midi_edit_stage`: `edit_compile`, `edit_prepare`.
- Probes: `ProfileProbe` uses `scratch_dsp_*` and `scratch_runtime_*`; `ForegroundProbe` uses `scratch_foreground_*`. Procedure: [profiling probes](../../../../tools/README.md#profiling-probes).
- Disabled groups take no DWT timestamps (`ProfileProbe` in `timing.cpp`).
- Scope membership and parents come from the generated catalog only; investigations use scratch scopes.

### Snapshots and witnesses

- USB snapshot: `usb_service_maximum_gap_us` (USB-B) and `host_service_maximum_gap_us` (USB-A) over the latest foreground window (`usb_timing_fields`).
- Fixed SRAM payload bytes: `sector_workspace_bytes`, `preset_candidate_bytes`, `control_snapshot_bytes`, `linear_phrase_bytes`, `engine_timbre_bank_bytes`.
- MSC status: attachment, request, result and elapsed time for storage waits (`msc` fields).
- Stack: `stack_high_water_bytes` from the on-target scan (`slate_platform_stack_usage_step`). Linked totals are reported separately.
- Profile peak and admission witnesses retain the render offset of each admitted block input event (`block_input_capacity`, `firmware/application/block_input_events.h`).

## Interrupt hierarchy and foreground service

NVIC: four-bit priority, written through `slate_nvic_set_priority` (`firmware/platform/nvic.h`). `AIRCR.PRIGROUP` is not written.

| Urgency | Owner | Work |
| --- | --- | --- |
| 0 | DMA2 stream 3, audio output (`SLATE_AUDIO_IRQ_URGENCY`) | Release and queue one 32-frame block |
| 1 | USART3, DIN capture (`SLATE_DIN_IRQ_PRIORITY`) | Read, timestamp and enqueue bytes; bounded counters |
| 2 | OTG_FS, USB device (`SLATE_USB_NVIC_URGENCY`) | Endpoint and FIFO service; bounded capture |
| 3 | OTG_HS, USB-A host (`host_urgency`) | Peripheral work |

- TIM2 is the free-running 1 µs timebase (`clock.c`); no interrupt is enabled.
- Handlers and peripheral setup complete before interrupts are unmasked. Startup power-on waits run before audio.
- Foreground order: audio first. `service_slice` calls `refill_audio` before each bounded slice and counts slices longer than 100 µs (16,800 cycles at 168 MHz).
- Slices: bounded MIDI, panel, display, diagnostics and storage work. No whole-display writes, drain loops or blocking device waits in one slice.
- Stack observation during playback runs in bounded increments (`slate_platform_stack_usage_step`).
- USB-A host work advances enumeration, MSC waits, FAT traversal and synchronization incrementally with finite deadlines.
- Due [external MIDI](../control/physical-midi-service-and-resource-contract.md#input-delivery-and-recovery) and sequencer events apply at unrendered positions. Input and renderer share one timeline.

## Required verification

- Host: `tools/slate.py test`. `tests/host/audio.cpp` covers ring wrap, DAC encoding, load and cycle statistics; `tests/host/peripherals.cpp` covers stop interleaving, restart, underrun and fault hold.
- Timing and normal builds: `tools/slate.py build-timing`, `tools/slate.py verify-timing`, `tools/slate.py build`.
- R5 runtime counters: `tools/slate.py measure-runtime`. Production workload limits: [resource envelope](../platform/f405-resource-envelope.md#audio-and-foreground-budgets). Peripheral recovery: [physical MIDI contract](../control/physical-midi-service-and-resource-contract.md#diagnostic-peripheral-acceptance).
