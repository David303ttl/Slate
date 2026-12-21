# Signal path

Single owner of the audio signal path: stage order, lane topology, routing, gain staging, output safety and per-engine flow. Other documents link here and do not restate flow.

| Owned here | Owned elsewhere |
| --- | --- |
| Stage order, lanes, Direct routing, gain and bounds from source output to the DAC | Source synthesis inside each engine: oscillators, waveforms, mix gains, controls, articulation ([SUB](../engines/sub-engine.md), [Wavetable](../engines/wavetable-engine.md), [FM](../engines/fm-engine.md), [Acid](../engines/acid-engine.md), [Kick](../engines/kick-engine.md)) |
| Utility Filter | Low-pass recurrences, character types, Drive transfer curves, level matching ([filter profiles](../engines/synthesis-filter-providers.md)) |
| VCA soft knee, Timbre Level, Mute, MIX/SPLIT, Master, Output Safety, code conversion | Envelope and modulation sources, routes, rates ([modulation contract](modulation-contract.md)) |
| Per-engine block diagrams | Pitch resolution ([shared pitch](../engines/shared-pitch.md)); oscillator rows ([oscillator waveforms](../engines/oscillator-waveforms.md)); lifecycle ([engine lifecycle](../engines/engine-voice-lifecycle.md)) |
| Block cadence of the audio path | Call chain per block ([architecture overview](../../SLATE_ARCHITECTURE.md#audio-block-path)); DAC wire and DMA ([realtime kernel](realtime-kernel.md)) |

## Whole-synth flow

```text
Control plane (per pitch-bearing action and per block)
  DIN / USB MIDI · LINEAR · EUCLIDEAN DIRECT · native ACID
    → admission and note ownership → pitch shape (transpose, scale) → resolved key and reference Hz
    → engine pitch (register, bend, portamento, Slide) → phase increment trajectory
  Panel · MIDI/NRPN · SysEx · Program/Project → published controls → prepared controls → modulation matrix
    → effective values at block start, interpolated per sample

Audio plane (two independent mono timbres, 32-frame blocks, native rate); per timbre:
  1 SOURCE ──→ 2 UTILITY ──→ 3 LOW-PASS ──→ 4 DRIVE ──→ 5 AMP/VCA ──┐
      │                                                              ├──→ 6 KERNEL
      └── Direct lane (SUB, Wavetable, Kick) ── VCA gain ────────────┘   continuity / binding fade
                                                                         → Timbre Level → Mute
  6 KERNEL: timbre A → bus A, timbre B → bus B

Output (both buses)
  7 OUTPUT: MIX (A+B to both channels) or SPLIT (A left, B right)
    → Master Output Gain → Output Safety → 18-bit codes → DAC and USB Audio
```

| # | Stage | Owner | Rate | State |
| --- | --- | --- | --- | --- |
| 1 | Source | engine `render_source` (`firmware/engines/*_source.*`, `acid_engine.cpp`, `kick_source.h`) | native, per sample | oscillator phase, noise, source envelopes |
| 2 | [Utility Filter](#utility-filter) | `UtilityFilter` | native, per sample | two filter histories |
| 3 | Low-pass | `SynthesisFilter::render` (`firmware/core/synthesis_filter.cpp`) | native, per sample | one history per character type |
| 4 | Drive | `render_drive_saturator` (`drive_saturator.h`) | native, per sample | Drive ramp, optional DC blocker |
| 5 | [AMP/VCA](#ampvca-and-direct-lanes) | `apply_amplifier_block` (`firmware/core/envelope.cpp`) | native, per sample | AMP and FILTER envelopes, gain ramp |
| 6 | [Kernel stage](#kernel-stage) | `BasicSynthesisKernel::render_block` (`firmware/core/synthesis_kernel_render_impl.h`) | native, per sample | level and mute ramps, continuity, binding fade |
| 7 | [Output](#gain-domain-and-output-safety) | `BlockHandoff::convert_output_samples` (`firmware/application/block_handoff.cpp`) | native, per sample | routing ramp, master ramp, safety counters |

- Stages 1–5 run in `ArticulatedEngine::render_voice_block` (`firmware/engines/articulated_engine.h`) for SUB, Wavetable, FM and Kick. Acid runs the same order without stage 2 (`render_voice_block`, `firmware/engines/acid_engine.cpp`).
- Stages 2–5 process one mono scratch block (`scratch.mono`) in place.
- Each timbre has independent state in every stage. Timbre 0 feeds bus A and timbre 1 feeds bus B.
- Engine selection, filter coefficients and parameter reads occur outside sample recurrences. Compatible edits, connected notes and ordinary releases keep histories. Rebind and reset follow the [engine lifecycle](../engines/engine-voice-lifecycle.md).

### Engine matrix

| Engine | Source | Utility | AMP envelope | Direct lane | Velocity depths |
| --- | --- | --- | --- | --- | --- |
| SUB | saw, pulse, divided sub, noise | yes | ADSR | sub lane, linear | VCA% and VCF% |
| Wavetable | OSC1, OSC2, SUB oscillator | yes | ADSR | SUB oscillator, linear | VCA% and VCF% |
| FM | four operators | yes | fixed open role; operator envelopes | none | VCF% only; operator `VEL` replaces VCA% |
| Acid | saw/square shaper | none | ADSR | none | none |
| Kick | Body, Punch, Click layers | yes | fixed open role; layer envelopes | Body, saturated | VCA% and VCF% |

- Defaults of the low-pass type, Bass Compensation and Drive: [filter controls](../engines/synthesis-filter-providers.md#controls-1).
- Accent applies to every engine ([Accent](modulation-contract.md#accent)).

### Control inputs by stage

| Stage | Control inputs | Composition |
| --- | --- | --- |
| 1 Source | engine controls, pitch trajectory, Pitch Offset, bend | per engine |
| 2 Utility | `filter.utility.base`, `filter.utility.width`, matrix destinations | [Utility Filter](#utility-filter) |
| 3 Low-pass | cutoff, resonance, type, key tracking, FILTER envelope amount, cutoff routes, VCF velocity, Accent filter | `SynthesisFilter::begin_block` clamps the composed cutoff. Detail: [controls](../engines/synthesis-filter-providers.md#controls) |
| 4 Drive | amount, Drive Type | [Drive types](../engines/synthesis-filter-providers.md#drive-types) |
| 5 AMP/VCA | AMP envelope, velocity gain (VCA%), Accent Level, VCA gain destination | [AMP/VCA](#ampvca-and-direct-lanes) |
| 6 Kernel | `output.timbre_level`, `output.timbre_mute` | [Kernel stage](#kernel-stage) |
| 7 Output | `output.mode`, `output.master_gain` | [Gain domain](#gain-domain-and-output-safety) |

- Cutoff composition fed to stage 3 (`ArticulatedEngine::render_voice_block`): `Source::filter_key` (resolved key position), the FILTER envelope value, `cutoff_modulation + accent_cutoff`, and the velocity VCF offset (`VelocityResponse::prepare_lowpass`).
- Accent adds `accent.filter × FILTER envelope` to the cutoff while latched (`accent_cutoff`, `acid_engine.cpp`, `engine_modulation.h`).
- Each path receives the FILTER envelope once in its prepared controls (`prepare_lowpass`, `articulated_engine.h`).
- Modulation refresh, control adoption and note actions: [rate and audio-rate boundary](modulation-contract.md#5-rate-interpolation-and-audio-rate-boundary).

## Engine flow

Diagrams show the topology only. Source maths, controls and ranges stay in the engine specs.

### SUB

```text
saw ───────────────┐
pulse (width) ─────┤
divided sub ───────┼→ four-lane sum → Utility → low-pass → Drive → AMP/VCA ─┬→ kernel
noise ─────────────┘        │                                              │
                            └─ sub lane, when Direct ON ───────────────────┘ (linear, after the knee)
```

- Source bound ±1 at the boundary into stage 2. Source: [SUB source](../engines/sub-engine.md#source).
- Direct sub: [SUB Direct](#direct-lanes).

### Wavetable

```text
OSC1 (bank, position, warp) ←── through-zero FM index ── OSC2 (bank, position, warp, ratio)
        │                                                        │
        └────────────── dry sum / ring mix ──────────────────────┘
                                │
SUB oscillator ─────────────────┼→ source sum → Utility → low-pass → Drive → AMP/VCA ─┬→ kernel
        │                                                                             │
        └─ Direct ON: sub lane ───────────────────────────────────────────────────────┘ (linear)
```

- OSC2 feeds OSC1 phase modulation and the mixer from one evaluation per sample. The SUB oscillator is independent of OSC tuning, ratio, warp, FM and ring.
- Source bound ±0.75 at the boundary into stage 2. Source: [oscillators](../engines/wavetable-engine.md#oscillators-lookup-and-phase), [SUB oscillator](../engines/wavetable-engine.md#sub-oscillator), [FM and ring](../engines/wavetable-engine.md#independent-banks-and-through-zero-fm).

### FM

```text
per operator n:  root lane × ratio (or fixed Hz) × fine → increment
                 increment + route and feedback drive → phase → waveform → × envelope = tap
                 output_n = level × tap          drive_n = tap × nominal increment
algorithm (34): immediate routes, delayed routes (ring), feedback operator
                 → Σ output_n → Utility → low-pass → Drive → AMP/VCA (open role) → kernel
```

- No normalization at the operator sum. No Direct lane. AMP is a fixed open role held by `FmArticulation::sustains_amplifier`.
- Operators, algorithms and modulation law: [FM operators](../engines/fm-engine.md#operators), [algorithms](../engines/fm-engine.md#algorithms), [modulation law](../engines/fm-engine.md#modulation-law).

### Acid

```text
saw / square shaper (one phase, band-limited) × source calibration → low-pass (DIODE18, Bass Comp ON) → Drive → AMP/VCA (Accent gain) → kernel
```

- No Utility and no Direct lane. Accent adds gain at stage 5 and cutoff at stage 3.
- Source: [Acid oscillator](../engines/acid-engine.md#oscillator).

### Kick

```text
Click: beater + noise → source trims → band-pass → decay → clip ±1 → Click HP ──┐
Punch: osc with two-segment pitch fall → Shape → Punch envelope ────────────────┼→ main lane
Body : osc → Harmonics → Body envelope → BODY HP ── Direct OFF ─────────────────┘      │
                                                                                       ▼
                         optional Utility → low-pass → Drive → VCA gain → knee ─────┬→ kernel
Body : … BODY HP ── Direct ON ── VCA gain → knee ──────────────────────────────────┘
```

- Layer envelopes act before the VCA. The AMP role is a fixed open role. Velocity and Accent gain apply once per lane.
- With Direct ON, Body bypasses Utility, low-pass and Drive. Sum bound before Timbre Level: ±1.80.
- Layers and fields: [Kick layers](../engines/kick-engine.md#layers), [Body HP](../engines/kick-engine.md#body-high-pass), [Click](../engines/kick-engine.md#click-synthesis).

## Utility Filter

- Engines: SUB, Wavetable, FM and Kick (`filter.utility.base`, `filter.utility.width`). Acid has no Utility.
- Window: high-pass at Base and low-pass at Base + Width, both in Hz on the shared `filter_frequency_law` (20–18,900 Hz).
- Both edges use the shared two-pole integrator at Butterworth damping `√2` (`filter_butterworth_damping`). The high-pass readout is `d − (g + k) × v1` (`FilterHistory::advance<true>`, `state_variable_filter.h`).
- Bypass sentinel: Base at its minimum (normalized 0) with Width at its maximum (normalized 1), tested by `is_bypass` (`utility_filter_controls.cpp`). The panel shows `BYPASS` (`sound_panel.cpp`). Every other tuple is active.
- Resolution before publication (`UtilityFilterPrepared::constrain`):
  - Base is limited to ceiling − minimum Width (`base_ceiling_hz`).
  - Width is limited to ceiling − resolved Base (`width_ceiling_hz`).
  - Inverse projections round downward (`encode_not_above`, at most 16 steps). `prepare_window` rejects `Base + Width` above the ceiling.
  - Writes from the runtime, preset morph and editor call `constrain` (`application_runtime.cpp`, `preset_morph.cpp`, `public_editor.cpp`).
- `prepare_modulated` clamps effective Hz values without changing the published record.
- Lowering Base keeps Width. Width is reduced only when Base + Width would exceed the ceiling.
- Edge coefficients: `prepare_filter(filter_bilinear_g(base), √2)` and `prepare_filter(filter_bilinear_g(base + width), √2)`.
- Transitions (`UtilityFilter::render`): the wet count steps by one per frame over 32 frames. A reversal continues from the current count. A fade to bypass uses the engaged coefficients through its final sample. At zero wet, both histories clear and the source passes unchanged.
- Source bound: `|x| ≤ 2` (`filter_source_input_limit`). A dry sample outside the bound outputs zero during a transition.
- Fault: any high-pass or low-pass state or output outside its limit clears both histories, outputs zero for that sample and increments `faults_`. Limits: [retained-state bound](../engines/synthesis-filter-providers.md#retained-state-bound).

## Low-pass and Drive placement

- Every engine path uses one resonant low-pass with a per-sound [character type](../engines/synthesis-filter-providers.md#character-low-pass-types) and independent history. Control laws and bounds: [filter profiles](../engines/synthesis-filter-providers.md).
- Order in `articulated_engine.h`: source → Utility (when not bypassed) → `SynthesisFilter::render` (type crossfade, then Drive) → AMP/VCA.
- Drive: 0–100 %, exact bypass at 0 %, applied after the filter and before the VCA, independent of the VCA knee. A saved [Drive Type](../engines/synthesis-filter-providers.md#drive-types) selects its curve.
- Direct lanes bypass Utility, the low-pass and Drive ([Direct lanes](#direct-lanes)).

## AMP/VCA and Direct lanes

### Gain and knee

- `firmware/core/envelope.cpp` (`apply_amplifier_block`): per sample `main = knee((sample × AMP envelope) × gain)`.
- `gain = velocity gain × accent multiplier × VCA gain modulation` (`VelocityResponse::update_gain`). Velocity gain is 1 when VCA% is 0. Changes ramp over one block (`AmplifierGain::retarget`).
- Velocity gain and VCA%: [Note velocity](modulation-contract.md#note-velocity). Accent: `accent.level` 0–12 dB, default 1.9 dB ([Accent](modulation-contract.md#accent)).
- VCA soft knee (`firmware/core/envelope.h`, `saturate_amplifier` in `envelope.cpp`): `knee = 0.60`, `ceiling = 0.90`, `input range = 0.60`.
  - Linear for `|x| ≤ 0.60`.
  - For `|x| > 0.60`: with `t = min(|x| − 0.60, 0.60)`, output `0.60 + t − t²/1.2`. The output reaches 0.90 at `|x| ≥ 1.20`.
  - Sign is preserved. Non-finite samples propagate to Output Safety.
  - No continuous VCA Drive control exists.
- Engines without an AMP envelope hold a fixed open role at level 1, released over `open_role_release_blocks` = 2 blocks (`envelope.cpp`). FM and Kick use it ([FM gate](../engines/fm-engine.md#amplitude-gate), [Kick articulation](../engines/kick-engine.md#mono-articulation)).

### Direct lanes

A Direct lane bypasses Utility, the low-pass and Drive and takes the same AMP envelope and gain.

| Engine | Lane | Law | Join |
| --- | --- | --- | --- |
| SUB | divided sub (`engine.sub.osc.sub_direct`, default OFF) | linear (`DirectLaneLaw::linear`) | added after the main knee |
| Wavetable | SUB oscillator (default OFF) | linear | added after the main knee |
| Kick | Body (`engine.kick.body.direct`, default ON) | saturated (`DirectLaneLaw::saturated`, `kick_engine.h`) | own knee, then summed |

- `direct_law` is declared per engine (`ArticulationDefaults`, `KickArticulation`). `amplify_direct` applies the law.
- Route share moves 1/32 per rendered frame toward the selected route (`direct_weight_step`, `direct_weight_next`, `firmware/core/direct_route.h`). A toggle crossfades within one 32-frame block, and split renders are identical.
- A Direct lane is not rendered while its share is zero and Direct is OFF (`direct_routed`). A new SUB voice starts at the saved route (`SubSource::initialize`).
- Wavetable: a silent SUB snaps to the saved route.
- Kick: Body OFF joins the main lane before Utility. Each lane saturates on its own knee, so the sum before Timbre Level is within ±1.80. The Kick crossfade is in `firmware/engines/kick_source.h`.
- The panel marks bypassed controls: Kick shows `BODY DIR` ([Kick panel](../engines/kick-engine.md#layer-solo)).
- Timbre Level and Master follow the nonlinear stage. MIX sums A+B without normalization. SPLIT keeps the independent buses through conversion.

## Kernel stage

- `BasicSynthesisKernel::render_block` consumes one engine scratch span per timbre, applies continuity and binding transitions, Timbre Level and Mute, then accumulates the A and B buses.
- Order: engine output → continuity (`slot.continuity`) → binding fade (`binding_fade`) → Timbre Level → Mute → bus.
- Timbre Level ramps across the block (`timbre.level`). Mute is a 32-frame `BlockRamp` to exact zero at frame 31 and leaves Timbre Level unchanged.
- A muted timbre keeps rendering and advancing note, gate, articulation and envelope state. Unmute ramps from zero to the current signal with no new attack.
- Timbre Level modulation destination ramps from the current value (`modulation_level`).

## Output

- MIX sums A+B and sends one sample to both channels without normalization. SPLIT routes A to left and B to right.
- A routing change ramps `output_mode_ramp_` over one 32-frame block and reaches the selected routing on frame 31 (`BlockHandoff::convert_output_samples`, `firmware/application/block_handoff.cpp`). Engines render once in either mode.
- `output.mode`: default MIX; persisted in system config (`definitions/parameters/parameters.json`).
- The converted stereo frames feed the R5 DAC path and USB Audio. DAC wire encoding and DMA: [realtime kernel](realtime-kernel.md#audio-output-service).

## Prepared controls and continuity

- Oscillator phase increments are limited to 45 % of the phase period (`oscillator_maximum_signed_increment`, `firmware/core/oscillator_phase.h`), so `0 < f ≤ 0.45 Fs < Fs/2`. Finite out-of-range requests saturate before phase conversion (`oscillator_limited_increment`).
- Non-finite preparation keeps the last valid configuration or rejects a fresh binding (`BasicSynthesisKernel::prepare_block`).
- Engine source output stays finite and within `[−2, 2]` (`filter_source_input_limit`). Filter stages declare their own input and retained-state bounds.
- Linked controls use the [modulation cadence](modulation-contract.md#5-rate-interpolation-and-audio-rate-boundary) and the same nominal block, even when a note splits the render.
- Filter coefficient slews run over the ramp frames given to `SynthesisFilter::begin_block`. Type crossfades and Utility transitions run over one 32-frame block.

## Gain domain and output safety

| Stage | Placement | Role | Range |
| --- | --- | --- | --- |
| Timbre/Patch Level (`output.timbre_level`) | after continuity/binding transitions, before Mute | timbre loudness | −60 dB … +12 dB |
| Mute (`output.timbre_mute`) | after Timbre Level, before output routing | suppress the timbre contribution without stopping its state | OFF/ON |
| Master Output Gain (`output.master_gain`) | after MIX/SPLIT routing, before output safety | final attenuation | −60 dB … 0 dB |
| Output Safety | after Master Output Gain, before DAC conversion | non-musical protection and bounded conversion | hard clamp to `[−1, +1]`; no limiter |

- Linear gain is `10^(dB/20)` from the displayed dB value (`prepare_output_gain`, `firmware/core/output_gain.cpp`; physical law of the generated parameter).
- `output.timbre_level`: default 0 dB, Kick neutral 5.5 dB (`parameters.json`). Editor detents: 0.5 dB coarse, 0.1 dB fine (`firmware/generated/midi/editor_catalog.json`).
- `output.timbre_mute` is performance-owned. `output.master_gain` is volatile (persistence disabled), startup 0 dB.
- Programs are balanced with saved Timbre Level after source, filter and VCA processing. Engines own their fixed source gains ([SUB](../engines/sub-engine.md), [Acid](../engines/acid-engine.md), [Wavetable](../engines/wavetable-engine.md), [Kick](../engines/kick-engine.md#layers)).
- Factory calibration (`tools/slate_tools/images/program_bank.py`): nominal pre-safety peak target −6 dBFS (`TARGET_PEAK`), accepted band −12 to −3 dBFS (`FACTORY_PEAK_MINIMUM`, `FACTORY_PEAK_MAXIMUM`), audition peak ≤ 0.85 (`AUDITION_PEAK_LIMIT`), and register stress limits. [`calibrate_factory_levels.py`](../../../../tools/calibrate_factory_levels.py) evaluates factory levels.
- Internal accumulation may exceed unity while finite. Calibration does not rely on DAC clipping or integer saturation. Two loud coherent parts in MIX can reach Output Safety; trim Timbre Level or Master for that case.
- Output Safety (`OutputSafety`, `firmware/application/output_safety.h`) is memoryless and runs per channel:
  - NaN or infinity emits `SLATE_AUDIO_SILENCE` and increments `non_finite_samples`.
  - Finite `|x| > 1` clips to ±1 and increments `clipped_samples`.
  - Counters count affected channel samples and saturate.
- Conversion (`firmware/platform/audio_output.h`: `SLATE_AUDIO_CODE_MAX` = 262143, `SLATE_AUDIO_SILENCE` = 131071):
  - `x ≥ 0`: `code = 131071 + floor(x × 131072 + 0.5)`
  - `x < 0`: `code = 131071 − floor(|x| × 131071 + 0.5)`
  - Both endpoints are reachable. A defensive integer clamp increments `conversion_saturations`.
- SPLIT channels convert independently. A fault in one channel does not change the other.
- Counters are read through `OutputSafety::counters()` (`convert_output_samples`, `block_handoff.cpp`).
- `prepare_output_gain` keeps independent timbre and master dB/amplitude pairs. An unchanged dB value reuses its amplitude (`PreparedGain::matches`).
- Master: the digital target is prepared when its dB value changes and adopted at a block boundary (`MasterOutputGain::begin_block`). Linear gain ramps over 32 frames from the realized value and reaches the target on frame 31 (`BlockRamp`). Startup is unity (`MasterOutputGain::initialize`). The physical potentiometer is not sampled.
- Timing USB diagnostic tone: replaces either timbre bus before routing and Master for up to 4 s, at most 18,000 Hz, and reports per-channel peaks before Output Safety (`block_handoff.cpp`).
- Arithmetic: `firmware/platform/fpu.h` sets flush-to-zero and default-NaN, leaves alternative half precision disabled and selects round-to-nearest. Sample recurrences use binary32 operations and integer phase and counter work. [Tooling contract](../tooling/development-tooling-boundary.md): no FP64 in firmware.

## Resource envelope obligations

- Measure the complete path: full sources, active Utility, low-pass at demanding controls, both envelopes, MIDI and control updates, output accumulation and conversion.
- Producer limits: peak ≤ 121,508 cycles per 32-frame block within the 127,904-cycle deadline. Foreground slice ≤ 16,800 cycles. [F405 resource envelope](../platform/f405-resource-envelope.md#audio-and-foreground-budgets) owns supported combinations.
