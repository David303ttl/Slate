# Synthesis filter profiles

- One resonant low-pass per engine; the [character type](#character-low-pass-types) is selected per sound.
- Signal placement and Utility: [signal path](../runtime/signal-path.md).
- Coefficients are prepared outside the sample loop. Each timbre owns its histories.
- Owners: `SynthesisFilterPrepared`, `SynthesisFilter` (`firmware/core/synthesis_filter.h`, `synthesis_filter.cpp`); `FilterHistory`, `prepare_filter` (`state_variable_filter.h`); `filter_bilinear_g` (`filter_frequency.h`).

## Standard resonant low-pass

Clean 12 type.

### Controls

| Control | Native range | Mapping | Owner |
| --- | --- | --- | --- |
| `filter.synthesis.lowpass.cutoff` | 0–1 | `f = 20 Hz × 945^c`, log law 20–18,900 Hz | `filter_frequency_law` in `definitions/parameters/parameters.json` |
| `filter.synthesis.lowpass.resonance` | 0–1 | damping `k = √2 + r × (0.125 − √2)` | `prepare_cutoff_hz` (`synthesis_filter_controls.cpp`) |
| `filter.synthesis.lowpass.track` | −1…+1 | adds `track × key_norm` to the cutoff value | `SynthesisFilter::begin_block` |
| `env.filter.amount` | −1…+1 | adds `amount × FILTER envelope` (envelope 0–1) | `SynthesisFilter::begin_block` |

- Composed cutoff = cutoff + track × key + amount × envelope + cutoff routes. It is clamped to the cutoff descriptor range before preparation (`SynthesisFilter::begin_block`). Acid adds Accent through `accent_cutoff` (`acid_engine.cpp`).
- Qualified ceiling: `SLATE_PARAMETER_FILTER_CEILING_HZ` = 18,900 Hz, below 0.45 Fs. Native rate: `audio_native_rate_hz` = 168 MHz / 3,997 ≈ 42,031.52 Hz (`audio_cadence.h`).
- Resonance 0 / 50 / 75 / 90 / 100 % gives Q ≈ 0.707 / 1.299 / 2.236 / 3.938 / 8. Q = 8 is about +18.1 dB. The law adds no nonlinearity, poles or self-oscillation.

### Native-rate recurrence

- `g = filter_bilinear_g(f)`: binary32 Padé [5/4] of tan, with `a = π f / Fs`: `g = a(945 − 105a² + a⁴) / (945 − 420a² + 15a⁴)`.
- Host `bilinear_frequency_bound`: 0 to 0.45 Fs, finite and nondecreasing, relative error ≤ 3 × 10⁻⁵ against binary64 tan, `g(0) = 0`.
- `prepare_filter(g, k)`: `a1 = 1 / (1 + g(g + k))`, `a2 = g·a1`, `a3 = g·a2`.
- State `(s1, s2)`, input `x`:
  - `d = x − s2`, `v1 = a1·s1 + a2·d`
  - held tuple: `v2 = s2 + g·v1`
  - slew: `v2 = (s2 + a2·s1) + a3·d`, with `a1`, `a2`, `a3` interpolated
  - `s1 ← v1 + (v1 − s1)`, `s2 ← v2 + (v2 − s2)`
  - output `v2`
- Utility high-pass uses the same update and emits `d − (g + k)·v1` (`FilterHistory::advance<true>`).
- Slew: `SynthesisFilter::begin_block` interpolates `a1`, `a2`, `a3` linearly over `ramp_frames` (`render_span<true>`). An unchanged settled tuple does not slew.

### Checked path and faults

- `SynthesisFilter::render_span` checks retained state at span entry against `synthesis_filter_state_limit`. Out-of-limit or non-finite state is reset, the first sample is zero, and `faults_` increments (saturating).
- Bounded prefix (`render_bounded_filter_prefix`): used when cutoff is in range, damping is in `[0.125, √2]` and entry state is within ¼ of the limit. Inputs with `|x| ≤ utility_lowpass_state_limit` run without per-sample checks. The first input outside that limit and all other spans use prospective-state checks.
- Per-sample check: binary32 magnitude (`filter_within_limit`). NaN and infinity fail. A fault emits zero for the sample, clears the history and increments `faults_`.

### Retained-state bound

Limits at 18,900 Hz (binary32 constants):

| Limit | Constant | Value |
| --- | --- | --- |
| Utility high-pass state | `utility_highpass_state_limit` | ≈ 82.3 |
| Utility high-pass output | `utility_highpass_output_limit` | ≈ 63.7 |
| Utility low-pass state and output | `utility_lowpass_state_limit` | ≈ 2,620 |
| Synthesis state and output | `synthesis_filter_state_limit` | ≈ 3.16 × 10⁶ |

Formulas (`state_variable_filter.h`, `synthesis_filter.h`):

- Roundoff margin `filter_roundoff_margin` = 2. Source bound `filter_source_input_limit` = 2.
- Utility storage `P_u = [[1, k/2], [k/2, 1]]`, `k = √2`. Radius per input `Ru = 4(g_max + 1)/k` ≈ 20.56.
- Utility high-pass state `= 2 × Ru × 2`. High-pass output `= 2 + (3/2) × Ru × 2`. Low-pass state and output `= 2 × Ru × (high-pass output limit)`.
- Synthesis storage `P = [[1, 1/16], [1/16, 1]]`, `p_max = 17/16`, `p_min = 15/16`, dissipation `d = 7/64`. Limit `= 2 × 8 × p_max × U × (g_max + 1) / (d × p_min)`, with `U = utility_lowpass_state_limit`.
- Entry test at ¼ of the limit keeps the state norm below half the limit.
- Host `common_storage_bound`: synthesis limit exceeds twice the exact bound; `32 ε` (≈ 3.81 × 10⁻⁶) is below one sixteenth of the minimum contraction gap (≈ 7.68 × 10⁻⁵).
- Host `state_boundaries`: limit comparison for `±limit`, `±∞`, NaN and denormals.
- Example: a sinusoid of amplitude 2 at 18,900 Hz with Q = 8 settles to a state peak of `Q × amplitude / cos(π f / Fs)` ≈ 101.6, against an output peak of ≈ 16. Computed with a binary64 simulation of the recurrence.
- Fault recovery restarts from zero. No history restore path exists.
- Host trajectories (`retained_history_reference`, `sustained_resonance`, `stress_and_recovery`) run changing controls at the propagated input bound.

## Character low-pass types

`CharacterFilterType` = `clean12`, `ladder24`, `ms20`, `diode18` (`character_filter.h`). Choices CLEAN12, LADDER24, MS20, DIODE18 (`filter.synthesis.lowpass.type`).

| Type | Structure | Resonance feedback `k` | Self-oscillation onset | Nonlinearity |
| --- | --- | --- | --- | --- |
| Clean 12 | 2-pole TPT state-variable | `√2` → `0.125` | none; Q = 8 maximum | none |
| Ladder 24 | 4 TPT one-poles, feedback to input | `4.4 × resonance` | `k = 4` (≈ 91 %) | one saturator in the loop |
| MS-20 12 | 2-pole Sallen-Key, high-passed feedback | `2.2 × resonance` | `k = 2` (≈ 91 %) | one saturator at the solved node |
| Diode 18 | 3 TPT one-poles, feedback high-pass | `10.88 × resonance` | `k = 9.89` (≈ 91 %) | one saturator in the loop |

- The type binds a templated renderer per block: `render_ladder<bass_loss>`, `render_diode<bass_compensation>`, `render_ms20`. No virtual dispatch.
- Each type's loop input and output are scaled by the [level matching](#level-matching) constants.
- Ladder 24 and MS-20 12 hold coefficients for each block (`SynthesisFilter::begin_block`).

### Controls

- `filter.synthesis.lowpass.type` (CC 76): default CLEAN12 for SUB, Wavetable, FM and Kick; DIODE18 for Acid.
- A type change clears the new type's history and crossfades from the retiring output over one 32-frame block (`SynthesisFilter::begin_block`, `render`).
- `filter.synthesis.lowpass.drive` (CC 77): 0–100 %, default 0 %. See [post-filter Drive](#post-filter-drive-and-level-matching).
- `filter.synthesis.lowpass.bass_comp` (CC 78): OFF/ON. Default ON for Acid, OFF for SUB, Wavetable, FM and Kick. Inactive unless type is LADDER24 or DIODE18 (`inactive_when`). It is applied only for those types (`read_character`).
- `filter.synthesis.lowpass.drive_type` (CC 79): default SOFT on every engine. See [drive types](#drive-types).
- A Drive edit prepares only the saturator (`prepare_drive_saturator`) and ramps over one 32-frame block (`SynthesisFilter::set_drive`).
- Filter Drive precedes and is independent of the [VCA saturation](../runtime/signal-path.md#gain-and-knee).

### Post-filter Drive and level matching

Owner: `drive_saturator.h`.

- At settled 0 %, the wet path is zero. The filter sample passes unchanged (`render_drive_saturator`).
- Soft type. For amount `a` in `[0, 1]`: `m = 0.60·a`, `s = 1 + 0.70·a`, `c = 0.18`. Output `y = (1 − m)·x + m·c·(15/8)·q((8/15)·(s/c)·x)`, with `q(t) = t(1 − (2/3)t² + (1/5)t⁴)`, clamped to `±8/15` for `|t| ≥ 1`.
- `q` is C2-continuous at the clamp (`q' = (1 − t²)²`). It is polarity-preserving, maps silence to silence and propagates non-finite inputs because `1 − m ≥ 0.40`.
- Bounds for every nonzero input, amount and block-ramp state: `drive_minimum_magnitude_ratio` = 0.40 ≤ `y/x` ≤ `drive_maximum_magnitude_ratio` = 1.42 (about −7.96 to +3.05 dB).
- Settled loop uses the expanded cubic directly in `x` (`render_drive_saturator`).

### Drive types

`filter.synthesis.lowpass.drive_type`: SOFT, WARM, HARD, FUZZ, FOLD, SQUARE. One type runs per timbre.

Transfer for every non-Soft type (`render_drive_curve`):

- `y = (1 − m)·x + m·M·c(g·x)`, `c(0) = 0`; silence maps to silence.
- `m = min(1, 2·a)`: wet-only from 50 %. `g` is linear in `a` from the minimum to the maximum gain.
- Makeup `M` matches output RMS to input RMS for a 0.25-peak sine at 100 % (`drive_shaped_calibration_peak`).
- Non-finite input gives non-finite output (NaN when `m = 1`).

| Type | Curve `c(t)` | Gain (min–max) | `M` | Character |
| --- | --- | ---: | ---: | --- |
| Warm | `t − t³/3` for `0 ≤ t < 1`, 2/3 above; `max(t, −0.25)` below 0 | 1.5–4 | 0.45239 | Asymmetric, H2-dominant |
| Hard | `clamp(t, ±1)` | 3–10 | 0.19435 | Hard clip |
| Fuzz | `min(1, e(t) + 0.25·t)`, `e = t²` for `|t| < 1`, else `2|t| − 1` | 2–6 | 0.45516 | Octave-up rectifier, H2/H4 |
| Fold | `sin(π/2·t)` (triangle fold, odd polynomial, `|t| ≤ 64`) | 2–8 | 0.28312 | Multi-fold, metallic |
| Square | `clamp(t, ±1)` | 6–32 | 0.18168 | Near-square |

- Type change at nonzero amount: ramps to bypass over one block, then into the new type over the next (`SynthesisFilter::set_drive`). Two types never run in one sample.
- DC blocker after Drive for asymmetric types (`drive_adds_dc`: Warm, Fuzz): one-pole high-pass at 10 Hz (`DriveDcBlocker`, `drive_dc_block_hz`). It keeps running after a switch to a symmetric type until its removed component is below 1e-5, then stops. Host `drive_dc_is_blocked`: |DC| ≤ 1 % of RMS on a 110 Hz sine at 100 %; type switches stay continuous.
- Host `drive_types_are_distinct_and_bounded`, 200 Hz sine at 0.25 peak: level within ±3 dB of input at 25–100 % (±0.1 dB at 100 % for non-Soft); `|DC| ≤ 0.03` for symmetric types; alias at 3 kHz ≤ −25 dB (Fuzz −20, Square −15); at 100 % every pair of 12-harmonic profiles differs by ≥ 4 dB RMS.
- Kick: with Body Direct ON (default) the Body bypasses Drive; only Punch and Click are driven.

### Level matching

Owner: `character_filter.h`.

- Output scale equalises free-oscillation RMS to `character_oscillation_rms` = 0.12589 (−18 dBFS). Free-oscillation RMS at unit scale: Ladder 0.07244, MS-20 0.2371, Diode 0.02851.
- Input gain restores passband level:
  - Ladder 24: `1 + k`
  - MS-20 12: `1.115 × α0`
  - Diode 18 compensated: `1.06`
  - Diode 18 uncompensated: `1 + 0.4 × resonance / max(g, 0.05)`
- Above resonance 0.9 the input gain is scaled by `1 − 0.25 × o²`, with `o = clamp((resonance − 0.9)/0.1, 0, 1)` (`oscillation_level_trim`).
- Host `nominal_level_over_drive` (`filter_loudness.cpp`): nominal program level within ±1.5 dB of Clean 12 at the same Drive, over resonance 0.5 to 1.0. Oscillation spread across types ≤ 1 dB at 4 kHz and above −26 dBFS at 95 % resonance and higher.
- Input above nominal level saturates inside the loop, before Drive.

### Ladder 24 recurrence

- Stage: `G = g/(1 + g)`, `β = 1 − G`, `y = G·x + β·s`, `s ← 2y − s`.
- Solve: `u = sat((K·x_eff − k·Σ) / (1 + k·G⁴))`, with `Σ = β(G³·s1 + G²·s2 + G·s3 + s4)`.
- `K = (1 + k) × trim / output_scale`. `k = 4.4 × resonance`.
- Bass Compensation ON: `x_eff = x`.
- Bass Compensation OFF: `x_eff = (x + d·HP(x)) / (1 + d·(1 − p))`, with `d = 1.6·k`.
- High-pass for OFF: `t = min(g / g(4 kHz), 1)`; corner `g_h = min(0.29·g, (2 − t)·g(230 Hz))`; TPT coefficient `g_h/(1 + g_h)`. Gain share `p = 0.10 + 0.37·t`.
- Output `y4 × output_scale`.
- Host `ladder_bass_balance` (`filter_loudness.cpp`): ON and OFF are identical at zero resonance. ON minus OFF fundamental-to-eighth-harmonic contrast on a 110 Hz saw at 0.25 peak, 75 % resonance, zero Drive: 8–10 dB at 1 and 2 kHz cutoff, 6–10 dB at 4 and 9 kHz.

### MS-20 12 recurrence

- Korg35-style Sallen-Key: TPT low-pass 1 feeds TPT low-pass 2. The second-stage output returns through `k × HP(y2)` to the second-stage input.
- `α0 = 1 / (1 − k·G + k·G²)`. `k = 2.2 × resonance`.
- Loop input `α0 × 1.115 × trim / output_scale`. Saturation applies to the solved node.
- Output `y2 × output_scale`.

### Diode 18 recurrence

- Three TPT one-poles at `G = g/(1 + g)`. Feedback high-pass corner `g_h = g × √3/8` (`diode_feedback_highpass_ratio`), coefficient `G_h = g_h/(1 + g_h)`, `H = 1 − G_h`.
- `k = 10.88 × resonance` (`diode_maximum_feedback` = 9.89 × 1.1). Loop `u = sat(in·x − k·H·(y3 − s_h))`, solved affinely.
- Bass Compensation ON adds `k × input` through a matching TPT high-pass into the loop sum (one extra one-pole per sample).
- Input gain: compensated `1.06 × solve × trim / output_scale`; uncompensated `(1 + 0.4 × resonance / max(g, 0.05)) × solve × trim / output_scale`.
- Between the high-pass corner and cutoff the loop factor is `1 / (1 + k)`, about −20.7 dB at 90 % resonance (`k` = 9.79).
- Acid passes key tracking, the FILTER envelope and Accent into the shared cutoff composition before preparation (`acid_engine.cpp`).

### Feedback solve and saturator

- Zero-delay feedback at native rate. One affine solve per sample; one saturator per loop. No iteration, no oversampling.
- Sample loops contain no division, `tan`, `exp` or `tanh`. Coefficients are prepared at the control boundary.
- `sat(u) = u − (4 / (27 L²)) u³` for `|u| < 1.5 L`; `±L` beyond. `L = 0.5` (`character_saturate`). NaN takes the positive clamp.

### Character bounds and faults

- Stage growth `character_stage_growth = max(1, g_ceiling)`.
- Limits (`character_filter.h`, with `filter_roundoff_margin` = 2):
  - `ladder_state_limit = 2 × growth⁴ × L`; `diode_state_limit = ladder_state_limit`
  - `ms20_loop_state_limit = 2 × growth² × ms20_maximum_feedback × L`
  - `ms20_input_state_limit = 2 × growth × utility_lowpass_state_limit`
- History is checked at block entry only (`SynthesisFilter::render_character`). Out-of-limit or non-finite history clears the type's history and increments `faults_`.

## Preparation and recurrence

- Prepare finite coefficient targets at the [nominal boundary](../runtime/modulation-contract.md#5-rate-interpolation-and-audio-rate-boundary) when effective controls change. A failed preparation keeps the active configuration (`prepare_controls` returns false).
- Binary32 or bounded integer arithmetic only. The [tooling contract](../tooling/development-tooling-boundary.md) excludes FP64 from firmware.
- Keep input, output and retained state finite over supported ranges. Protect the next sample and the neighbour timbre on an actual invalid state.
- Apply the [output guard](../runtime/signal-path.md#gain-domain-and-output-safety) at the DAC boundary.

## Verification

- Host: `tests/host/synthesis_filter.cpp`: `frequency_response` (error ≤ 0.1 % + 0.001 absolute against the analytic magnitude, ratios 0.2 to 2 × cutoff); `common_storage_bound`; `state_boundaries`; `ringing_and_continuity`; `sustained_resonance`; `coefficient_slew_preserves_render_spans`; `stress_and_recovery`; `character_reference_trajectories`; `character_passband_levels`; `self_oscillation_onset`; `drive_transfer_and_bounds`; `drive_shapes_match_reference`; `drive_type_change_is_continuous`; `drive_edit_is_continuous`; `character_recovery_and_crossfade`; `retained_history_references`.
- Host: `tests/host/filter_loudness.cpp` (Drive and character level matching, oscillation, Bass Compensation contrast).
- Run commands are defined in the [tools guide](../../../../tools/README.md#development-loop).

## R5 USB Audio + REAPER hardware test matrix

Procedure: [USB capture and offline scoring](../../../../tools/README.md#reaper-capture-and-offline-scoring), 48 kHz stereo USB Audio. Rescore saved takes with `--score-existing`. Keep Timbre Level and Master fixed in paired takes unless output gain is the variable.

- Four types through Drive 0, 20, 50, 75 and 100 % at cutoff 0.72 and resonance 0.50, 0.75 and 1.00. Check exact bypass at 0 %, harmonic growth, Drive bounds and oscillation at ≥ 95 % resonance.
- Every Drive type at 50 % and 100 % on one program per engine. Check level, DC and type changes during held notes.
- Ladder 24 and Diode 18 Bass Compensation OFF/ON against Clean 12 at cutoffs 0.40, 0.72 and 0.92, resonances 0.50, 0.75 and 1.00, Drive 0–100 % on SUB, Acid and Wavetable. Measure level, accent RMS and crest.
- Quiet, normal, hard and accented notes at Drive 0 % and 100 %, including Direct SUB OFF/ON and velocity-sensitive FM.
- Timbre Level −12, 0, +6 and +12 dB. Dual-timbre MIX versus SPLIT at Master 0 and −6 dB. Deliberate overload with clip-counter increments.
- Foldback across MIDI 72–96 at Drive 0, 50 and 100 % on each type. DC on a sustained MIDI 36 note.
- Peak, active RMS, register stress and clipping of representative SUB, Acid, Wavetable and FM factory Programs at saved Timbre Level and unity Master.
- Worst-case dual-timbre filter rendering with live Drive edits on Timing. Require zero underruns, deadline misses, new foreground overruns and non-finite samples.
- Acoustic band qualification ends at 18,900 Hz. Captured frequencies above it are aliasing diagnostics, not usable-band evidence (native Nyquist ≈ 21,016 Hz).
- Acid factory calibration: [`calibrate_factory_levels.py --engine acid`](../../../../tools/calibrate_factory_levels.py).
- Producer and foreground ceilings: [resource envelope](../platform/f405-resource-envelope.md#audio-and-foreground-budgets). Admit a type only when the dual-SUB worst case with that type on both timbres meets them.
