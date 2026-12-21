# FM Engine

## Contract

- One FM timbre. FM is `single_instance`, so FM with FM or with Wavetable on the other timbre is rejected (`compatible_engine_pair`, `firmware/core/synthesis_kernel.h`).
- Pairing: SUB and Acid. Kick is not `single_instance`; FM with Kick is subject to [Kick pairing qualification](kick-engine.md#pairing-qualification).
- One mono member with four FM-only operators (`FmSource`, `firmware/engines/fm_source.h`).
- Output: Σ operator level × tap. The engine applies no normalization. Signal flow: [signal path](../runtime/signal-path.md#fm).

## Amplitude gate

- No AMP ADSR, no `VCA%` and no `AE` modulation source. Operator `VEL` replaces velocity-to-VCA.
- AMP role is a fixed open role at level 1, released over `open_role_release_blocks` = 2 blocks (`firmware/core/envelope.cpp`).
- `FmArticulation::sustains_amplifier` (`fm_engine.cpp`) holds the gate while an audible operator is sounding. Audible means authored `LVL` > 0 or a level route target (`FM{n}_LVL`). Sounding means envelope stage not idle or value ≠ 0.
- Note-off skips the AMP release while `sustains_amplifier` is true (`firmware/engines/articulated_engine.h`). The gate releases once every audible operator is idle at level 0.
- Operator release level `RL` above 0 on an audible operator holds the gate open until the next note.
- Accent applies as for every engine ([modulation contract](../runtime/modulation-contract.md#accent)).

## Operators

Fields per operator, from the generated `fm_operator` family (`definitions/parameters/parameters.json`):

| Field | Range | Default | Owner |
| --- | --- | --- | --- |
| Waveform | SINE, HSIN, ASIN, QSIN, SAW, PULSE, ACID, WT, NOISE | SINE | `FmWaveform` (`fm_control_values.h`) |
| Ratio | 128 catalog entries, 1:8 to 16 | 1:1 | `fm_ratio_values` (`firmware/generated/dsp/fm_ratios.h`) |
| Fine tuning | −100…+100 cents | 0 | `fm_engine::prepare_controls` (`fm_engine.cpp`) |
| Level | 0…1 | 0.25 | `FmOperatorValues::level` |
| Pulse width | 0.05…0.95 | 0.5 | `FmOperatorValues::pulse_width` |
| Fixed / fixed frequency | OFF/ON; 0.01 Hz…10 kHz (`fixed_frequency` editor scale) | OFF; 440 Hz | `FmOperatorResponse::fixed` |
| Velocity `VEL` | −1…+1 | 0 | `velocity_scale` |
| Key level `KLV` | −12…+12 dB per octave | 0 | `FmArticulation::apply_source` |
| Key rate `KRT` | −1…+1 | 0 | `FmArticulation::trigger` |
| Key reference `KRF` | MIDI key 0…127 | 60 | `FmOperatorResponse::key_reference_norm` |
| Pitch sweep `PIT` / `PTM` / `PCV` | ±48 semitones / 0…16 s / shape | 0 / 0.1 s / lin | `sweep_semitones` |
| Phase mode | FREE, RTRG | RTRG | `FmOperatorResponse::retrigger` |
| Envelope | attack, decay, sustain, release: time 0…16 s, level 0…1, shape | A 0 s→1; D 0.15 s→0.75; S 0.05 s→0.2; R 0.01 s→0; all lin | `OperatorEnvelopeControls` |
| Bank | 0…255 (`initial_bank_id`…`last_bank_id`) | 21 (W021) | `fm_bank_fields` |
| Frame | 1…`max_frames` | 1 | `EngineBankFields` |

Global FM fields:

| Field | Range | Default |
| --- | --- | --- |
| `engine.fm.algorithm` | 34 algorithms | additive (A01) |
| `engine.fm.feedback` | −12…+12 | 0 |
| `engine.fm.feedback_operator` | OP1…OP4 | OP1 |
| `engine.fm.route_S_D` | −12…+12 | 0 |

Neutral sound: A01, feedback 0, all route depths 0, four unit-ratio sines at level 0.25 with the default envelope above.

### Waveforms

Shared core: [oscillator waveforms](oscillator-waveforms.md) (`firmware/engines/fm_source.cpp` `waveform`).

- SINE; HSIN and ASIN: sine half and absolute-sine, mean removed and scaled to unit peak.
- QSIN: sine rounded to multiples of 1/4 unit.
- SAW and PULSE: built-in rows, PULSE as delayed-saw difference, positive first, zero mean. Duty is `FM{n}_PW`-modulated.
- ACID: saw-derived square (`acid_square_waveform.h`).
- WT: one selected SINGLE frame from the operator's resident bank, linear PCM16 interpolation ([runtime lookup](wavetable-flash-profile.md#runtime-lookup)).
- NOISE: xorshift32 per operator (`core/noise_generator.h`); the output and the modulation tap use the same sample.
- Row selection uses the operator's nominal pitch. A WT operator with no resident bank is silent and not rendered.

### Frequency

- Root lane: played root, fixed frequency (`fixed_increment` = Hz / `hz_per_phase_increment`), or a pitch-swept lane.
- Operator increment = root × ratio × 2^(fine/1200). A fixed operator ignores the ratio table; its ratio is the fine tune only.
- Self-feedback scales by the operator's root lane before the ratio.

## Algorithms

Generated from [`definitions/dsp/fm_algorithms.json`](../../../../definitions/dsp/fm_algorithms.json) by `tools/slate_tools/generation/fm_algorithms.py` into `firmware/generated/dsp/fm_algorithms.h` (masks, groups, titles, maps) and the `fm_algorithm` choice catalog (labels `A01`–`A34`). `check` rejects stale output.

- Immediate masks: destination > source. Delayed masks: destination < source and the route closes a cycle.
- Stepped group: contiguous operator range, one ring: immediate chain first → … → last and one delayed route last → first. The generator rejects any other cyclic shape.
- Feed-forward algorithms have no group and no added cost.
- Catalog routes: 12 (`fm_route_fields`, `engine.fm.route_S_D`). `fm_algorithm_route_capacity` = 6 routes per algorithm.
- Every four-operator feed-forward topology is covered by zeroing route depths. Cyclic rows and their immediate twins:

| Cyclic row | Immediate twin | Delayed returns |
| --- | --- | --- |
| A27 MUTUAL 2-3 | A06 SERIAL | 3⇢2 |
| A28 INNER LOOP | A06 SERIAL | 4⇢2 |
| A29 FULL LOOP | A06 SERIAL | 4⇢1 |
| A30 DUAL MUTUAL | A02 PAIRS | 2⇢1, 4⇢3 |
| A31 CASCADE | A06 SERIAL | 2⇢1, 4⇢3 |
| A32 LOOP FORK | A08 2ND FORK | 2⇢1 |
| A33 LOOP MERGE | A15 SHORTCUT | 4⇢3 |
| A34 TRIO DRIVE | A20 MULTI BYPAS | 3⇢1 |

Ring render dispatch (`FmSource::render_group`):

| Ring policy | Active members | Dispatch |
| --- | --- | --- |
| All SINE | 1–4 | Fixed-count loop; waveform dispatch per span |
| All WT, steady | 2–4 | Fixed-count loop; row lookup per span |
| All WT, fading | 2–4 | Fixed-count loop; row fade per span |
| Other | 1–4 | Runtime-count loop; waveform switch per sample |

Active members keep operator order. Edges do not cross skipped members. A skipped tail shifts zero into its delayed history. Ring operators render sample-interleaved; every other operator renders a block at a time.

### Map drawing grammar

Validated by `map_edges` in `fm_algorithms.py`. Checked properties:

- Map: 3 rows × 20 columns, space padded. Each operator digit `1`–`4` appears exactly once.
- Wires: `-` (W/E), `|` (N/S), `+` (all sides) for immediate; `=`, `:`, `*` with the same sides for delayed. A net is a connected set of wire cells and may not mix kinds.
- Arrowheads `>` `<` `^` `v` join their three non-pointing sides to either kind and must point at an adjacent digit. Arrowheads must not touch a digit on a non-pointing side.
- Net sources: digits adjacent to a non-arrowhead cell of the net. Net destinations: digits pointed at by its arrowheads. Edges are sources × destinations. The union of edges must equal the masks exactly, with no self or duplicate edge.
- Alphabet excludes `\` and `~`.

## Modulation law

Taps and drive (`FmSource::step_operator`):

- Tap = envelope × waveform sample. Operator output = level × tap.
- Drive = tap × the operator's nominal increment (root × ratio).

Routing (`FmSource::accumulate_route`, `RingCarry`):

- Immediate route: destination increment += depth × drive, same sample.
- Delayed route: destination increment += depth × mean(drive[n−1], drive[n−2]) of the source. Drive history stores the drive before the output level, so a `LEVEL` 0 loop member still modulates.
- Feedback: increment += FB × root lane × 0.5 × (tap[n−1] + tap[n−2]) of the FB operator (`feedback_average`).
- Route and feedback depths are bounded to ±12 (`SLATE_FM_ROUTE_MAXIMUM`).
- Increment clamp: `oscillator_signed_increment` limits the magnitude to `oscillator_maximum_signed_increment` (0.45 of the native rate, `core/oscillator_phase.h`). Phase may run backward.
- Level, route depth and feedback ramp linearly across each span from the previous span's target.
- An operator renders while its envelope is nonzero and it is audible or drives a rendered operator through a route with nonzero depth. Other operators keep their phase.
- Delayed history clears on algorithm change, on phase restart and for unrendered operators. Feedback history clears on FB operator change, FB restart and while the FB operator is unrendered. When both feedback endpoints are zero and the FB operator stays active, feedback history freezes.
- Summation order matches the block kernel. A cyclic row with every delayed depth 0 equals its immediate twin bit for bit.

Level and envelope modulation:

- Velocity: `VEL` +1 gives level × velocity; 0 ignores it; −1 gives level × (1 − velocity).
- Key level: ±12 dB per octave from `KRF`, applied before the 0…1 bound.
- Key rate: envelope times × 2^(−KRT × octaves from KRF), latched at each triggered note.
- Pitch sweep: offset `PIT` at note entry, falls to zero over `PTM` along `PCV`. Restarts on each triggered note only. `PIT` 0 or `PTM` 0 reads the played root directly.
- Destinations `FM{n}_PITCH` add ±24 semitones to the operator ratio. `FM{n}_PW` modulates pulse width. `FM{n}_LVL` modulates level.

Phase, noise and DC:

- Phase mode per operator. RTRG (default) restarts phase at zero on each triggered note. FREE leaves it running. Legato, Tie and connected notes never reset phase (`FmArticulation::trigger` acts only on the trigger action).
- Noise: one xorshift32 stream per operator with its own nonzero seed. RTRG returns it to its seed on each triggered note; FREE leaves it running.
- No DC blocker. Every waveform tap is zero-mean by construction (see `shaped_waveforms_are_zero_mean` and `modulated_carrier_keeps_pitch` in `tests/host/fm_source.cpp`).

## Operator envelopes

`firmware/core/operator_envelope.h` and `operator_envelope.cpp`:

- Four segments: attack, decay, sustain, release. Each segment moves from its entry level to its own level over its own time. Sustain holds its level until release. Release moves from the current level to the release level.
- Times 0…16 s (`operator_envelope_maximum_seconds`). Levels 0…1.
- Retrigger from a nonzero level: linear quick release of 1.5 ms (`operator_envelope_quick_release_seconds`) to zero, then attack.
- Legato, Tie and connected notes leave operator envelopes running.
- Shapes: 12 catalog shapes (`lin`, `exp1`–`exp3`, `log1`–`log2`, `s_curve`, `ease_in`, `ease_out`, `step_hold`, `bounce`, `pluck`) from [`definitions/dsp/envelope_shapes.json`](../../../../definitions/dsp/envelope_shapes.json). `firmware/generated/dsp/envelope_shapes.h` holds 65 binary32 progress points per shape (64 segments, linear interpolation).

## Controls

- Algorithm: CC24. Feedback: CC25. Operator ratios: CC20–23.
- Portamento time: CC5. Portamento mode: CC65 (OFF/ON) and CC102 (OFF/ON/AUTO). Transition: CC68. Bend range: CC27.
- All other FM fields: NRPN only (`midi.nrpn: true`).
- Operator pitch offsets `FM{n}_PITCH`: modulation destinations only, with no NRPN, CC or page binding.
- Destinations: `FM_FB`, `FM_R12`…`FM_R43` (route depths), `FM{n}_LVL`, `FM{n}_PW`, `FM{n}_PITCH`, `FM_PORTA` (label FGLD). Route destinations are bipolar ±1 additive.
- Bank and frame limits resolve per operator from the resident SINGLE bank. FM bank numbers use the full 0–255 range ([Wavetable selection](../control/midi-control-and-sysex-protocol.md#wavetable-selection)).

Panel (`firmware/application/sound_panel.cpp`):

- ALGO page shows the algorithm title and map; `PUSH MAP` toggles the [map view](../control/operator-ui-and-scale-contract.md).
- ROUTES lists the selected algorithm's `route_count` routes (at most `fm_algorithm_route_capacity`) in parts of `SLATE_PANEL_ENCODERS` encoders. Delayed labels show destination < source (`1<3`).
- Operator role letters: `C` level nonzero, `M` a route of the algorithm leaves the operator with nonzero depth, `B` both, `-` neither. Configured values, not real-time audibility.
- Pages and slots: `sound.fm.*` and `env.fm.op.*` in `parameters.json`.

## Shared USB bank references

- An operator depends on a bank only while its waveform is WT.
- A WT operator selects one SINGLE frame. FM accepts SINGLE banks only (`request_.fm` check in `firmware/application/wavetable_residency.cpp`).
- An absent optional bank silences only that operator and leaves it unrendered. A present incompatible, corrupt or unreadable bank rejects the candidate.
- Bank change publishes at the next block without a fade: `FmSource::select_rows` adopts the new row level when the bank tag changes.
- Resident samples remain valid after USB removal. Resolve all candidate dependencies before publishing a sound.
- Format and residency: [bank file format](wavetable-flash-profile.md#bank-file-format), [preset contract](../control/preset-state-and-recovery.md#shared-usb-banks).

## Lifecycle and articulation

- Uses the shared `ArticulatedEngine` lifecycle (`FmLifecycle`) with SUB and Wavetable.
- Shares the articulated pitch trajectory at the Wavetable pitch scale (`root_increment_scale` = 1 / `wavetable_pitch_scale`) and the common modulation runtime.
- A voice ends when the gate has closed and no utility transition runs.
- Direct, LINEAR, EUCLIDEAN DIRECT and native ACID use the common note actions ([voice lifecycle](engine-voice-lifecycle.md)).

## Resources

- `FmTimbre`: per-operator phase, level and route-depth ramp state; `history_[2]`, `drive_history_[4][2]`, `rows_[4]`, `row_tag_[4]`, `rows_table_`, `rows_held_`, `noise_[4]`, last algorithm and FB operator, started flag, four operator envelopes.
- `FmSourceScratch`: 640 B (four 32-sample operator input lanes and one 32-sample drive lane).
- `FmScratch`: 1,408 B (source scratch, played root lane, four operator root lanes, mono mix lane). Engine state and scratch live in CCM (`StateRegion`, `SLATE_CPU_DATA`, `firmware/core/synthesis_kernel.h`).
- Producer ceiling: ≤ 121,508 cycles per block with FM at full modulation for each pairing under test. [Resource envelope](../platform/f405-resource-envelope.md#audio-and-foreground-budgets).

## Verification

Host:

- `fm_source` (`tests/host/fm_source.cpp`): sine reference, envelope breakpoints, quick release, shape endpoints, through-zero reversal, increment clamp, silent modulator still modulating, feedback bounds, silent-envelope skipping, invalid values, shaped waveforms zero-mean, operator root lanes, WT frame reads and row fades, bounded waveforms, route independence, block-split invariance, twin bit-exactness, conditional splits and moving-pitch `acid` partitions, sampler transitions and single-survivor bank removal, ring pruning and dirty scratch, delayed-return and feedback-history reopening, one-sample latency, noise stream rules.
- `application_runtime` (`tests/host/application_runtime/engines.cpp`): `fm_algorithm_map_view`, `fm_routes_follow_algorithm`, `fm_modulation_destinations_follow_algorithm`, `fm_selection_pairing_and_render`, `fm_operator_response_controls`, `fm_operator_gate`.
- `python -I -S tools/slate.py test --target wavetable-fm`: production renders of the factory banks at FM indices 0, 1, 3, 6, 8 and −6 against binary64 references. Peak row hint: alias ≤ 0.01 % of output power in total and above 12 kHz. Index 0: native-rate model match.

R5 (`tools/qualify_sequencer_reaper.py --fm`):

- Records and measures seven algorithms with SUB: serial, full_loop, dual_mutual, cascade, loop_fork, loop_merge, trio_drive.
- `tools/measure_linear.py` options `--fm-fixture`, `--fm-algorithm`, `--fm-waveforms`, `--fm-row-fade`, `--fm-silent-ops` verify through live status that every WT operator has a resolved SINGLE bank (`kind` SINGLE, `frame_count` > 0) before measuring.

## Factory programs

Banks B001–B011 hold FM Programs by role; B000 holds 28 ([factory Programs](../control/factory-programs.md)). Sources: [`definitions/presets/official_banks.json`](../../../../definitions/presets/official_banks.json).
