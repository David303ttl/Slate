# Envelope and modulation contract

## Contract

### 1. Ownership and identity

- Per timbre: three LFOs (`modulation_lfo_count`), FILTER ADSR, two MOD ADSRs (`modulation_envelope_count`), one sequence of 1–16 steps (`SLATE_MODULATION_SEQUENCE_STEP_COUNT`), eight route rows (`SLATE_MODULATION_ROUTE_COUNT`). AMP ADSR for SUB, Wavetable and Acid.
- Authored controls are stored in Program and Project records ([preset contract](../control/preset-state-and-recovery.md)).
- Runtime state owns phase, stage progress, random streams and effective values: `ModulationSourceState`, `ModulationRuntime` (`firmware/core/modulation_sources.h`, `firmware/core/modulation_program.h`).
- Identities, ranges, laws and defaults come from generated descriptors ([parameter contract](shared-parameter-contract.md)).
- Free-running LFO phase and the sequence belong to the timbre. Envelope state belongs to the articulation, including release.

### 2. LFOs

- Timebase (`mod.lfo.N.timebase`): Hz or Sync. Run mode (`mod.lfo.N.run_mode`): Free, Retrigger, One-shot (`ModulationLfoRunMode`).
- Hz (`mod.lfo.N.rate`): 0.01–20 Hz, default 1 Hz.
- Sync divisions: 21 choices (`SLATE_MODULATION_DIVISION_COUNT`) from 16/1 to 1/32: 16/1, 8/1, 4/1, regular 2/1 to 1/32, dotted (3/2 to 3/64) and triplet (2/3 to 1/24) within the endpoints. Catalog built in `tools/slate_tools/generation/parameters.py` (`resolve_choice_catalogs`).
- Sync rate: `ticks_per_sample × audio_native_rate_hz / division_ticks` (`lfo_rate_hz`). Zero while the selected clock has no usable tempo, so the LFO does not advance.
- Amount (`mod.lfo.N.amount`): 0–1, default 1. Output is `bipolar(lfo_value) × amount` (`source_value`).
- Shapes (`ModulationLfoShape`, `lfo_value`): Sine, Triangle, Rising Ramp, Falling Ramp, Square, Sample & Hold, Smooth Random, Curved Rise (`2·p² − 1`), Curved Fall (`2·(1 − p)² − 1`).
- Random shapes draw from a per-LFO stream. Sample & Hold draws one value per cycle; Smooth Random interpolates from the held to the next value (`random_cycle`).
- Triggers (`trigger_lfo`): Retrigger and One-shot restart at phase zero and draw new random values. Free runs continuously.
- One-shot (`advance_lfo`): stops at the end of the first cycle and holds the endpoint. Sine holds 0; Sample & Hold and Smooth Random hold their captured values.

### 3. Composition and depth

- Route row: source, destination, signed depth in `[-1, 1]` (schema `modulation.depth_min`/`depth_max`). NONE or zero depth contributes nothing. Several rows may share a source or destination.
- Compile (`compile_modulation_program`): applicable nonzero rows against the engine layout. Destinations are capped at `modulation_destination_capacity` (16).
- Evaluation (`evaluate_modulation`): computes only sources read by selected routes (`active_source_mask`). Results are stored at the compiled destination index with a presence mask (`ModulationValues::present`).
- Composition: linear native↔composition law (`composition_depth`). Destinations are continuous parameters, plus the single stepped destination `engine.wt.fm.ratio`.
- Availability (`firmware/common/modulation_routes.h`): envelope sources cannot target envelope destinations; FM route depths are offered only for routes used by the selected algorithm. A stored unavailable destination does not limit source choice. An unavailable row accepts no nonzero depth and displays `INVALID ROUTE` (`sound_panel.cpp`). The [program randomizer](../control/operator-ui-and-scale-contract.md#program-randomizer) clears unavailable rows and rows that target MORPH.
- Destination masks (`ModulationProgram`):

| Mask | Meaning |
| --- | --- |
| `entry_mask` | Destinations with a note-entry capture |
| `note_fed_mask` | Destinations fed by Velocity, Key Tracking or Note Random |
| `envelope_stage_mask` | AMP and FILTER stage parameters (`envelope_masks`) |
| `cutoff_mask` | Low-pass cutoff destinations |

- Refresh (`begin_modulation_block`, `modulation_refresh_blocks` = 2): each timbre refreshes its complete program every second nominal block; timbres A and B use alternate blocks. A control change marks the program dirty (`modulation_refresh_due`).

- Destination scope (generated `modulation.destination` parameters, 83 entries):

| Scope | Destinations |
| --- | --- |
| All engines | Pitch offset, low-pass cutoff, resonance and track, FILTER amount, Accent level and filter, VCA gain, Timbre Level, LFO 1–3 rate and amount, sequence amount, MORPH amount (`morph.amount`) |
| AMP (acid, sub, wavetable) | Attack, Decay, Sustain, Release |
| FILTER (all engines) | Attack, Decay, Sustain, Release |
| SUB | Saw, pulse, sub and noise level, pulse width, portamento time |
| SUB, Wavetable, Kick | VCA velocity depth (`engine.sub.velocity.vca_depth`) |
| SUB, Wavetable, FM, Kick | VCF velocity depth (`engine.sub.velocity.vcf_depth`); Utility base and width |
| Wavetable | Per-oscillator position, level, phase and warp; FM depth; ring; sub; OSC1 and OSC2 pitch; OSC2 ratio (the only stepped destination, `engine.wt.fm.ratio`); portamento time |
| Acid | Slide time |
| FM | Feedback, route depths, OP1–4 pitch, portamento time |
| Kick | [Layer levels, sweep, timing and timbre controls](../engines/kick-engine.md#matrix-destinations) |

#### MORPH

- Effective amount: `m_eff = clamp(authored morph.amount + clamp(Σ source × depth, −1, 1), 0, 1)` (`morph_weight`). Route rows that target MORPH contribute to this sum only.
- Authored `morph.amount` is the stored, displayed and MIDI-readback value.
- Morph targets (`morph_target_parameter`): continuous, step-free `native` or `editor_scale` parameters that differ between A and B and are destinations on the engine. Excluded: MORPH amount, LFO rate and amount, sequence amount, `snap` parameters.
- Each target moves linearly from its authored composition toward B for `m_eff` above the authored amount and toward A below it. `m_eff` 0 and 1 reach A and B exactly (`morph_weight`, `evaluate_modulation`).
- Capacity: `MorphSpan::targets[16]`. Targets are ordered by descending normalized A/B distance (`PresetMorph` span build); targets beyond 16 are dropped and follow the authored amount.
- Entry capture (`add_morph_targets`): a target is entry-captured when the MORPH destination is in `entry_mask` or the target declares `entry_capture`. A note-fed MORPH destination makes every target note-fed.
- Reblend (`PresetMorph::step_timbre`): foreground blends the published sound at the authored amount. Quantum `morph_reblend_quantum` (1/1024); reblends start at most every `morph_reblend_interval_us` (10 ms).
- Inactive morph (`MorphState`: unloaded, engine_mismatch, missing; audition bypass): no targets.
- Route sources: the LFOs and envelopes that feed a MORPH row follow the authored blend like any other parameter; they are not pinned to A.

### 4. Sources and scope

- Route catalog: 20 sources (`SLATE_MODULATION_SOURCE_COUNT`): LFO 1–3, MOD 1–2, AMP, FILTER, Velocity, Key, Pitch Bend, Note Random, Sequence, Mod Wheel, Pressure, Breath, Expression, CC A–D.
- Only sources read by a nonzero route advance or evaluate (`active_source_mask`). Trigger actions apply to every source (`apply_modulation_action`).
- A source entering the active set restarts at that block (`restart_entering_modulation_sources`): LFO phase zero with new random values, MOD ADSR restarts at elapsed zero, sequence from its first step.
- Fresh and Retrigger note actions start MOD ADSRs, restart triggered LFOs and draw new held random values.

#### Pitch Bend

- Byte combination: `raw = (MSB << 7) | LSB` (`DirectMidiInputOwner`).
- Normalization (`DirectMidiInputOwner::normalize_pitch_bend`): below center `(raw − 8192) / 8192`; above center `(raw − 8192) / 8191`; maximum `midi_pitch_bend_maximum` = 16383.
- Latest valid bend by capture time across ports; ties by acceptance sequence (`pitch_bend_order.admit`).
- Pending values adopt at the nominal block boundary (`adopt_expression`, called from `block_handoff.cpp`).
- Key tracking is owned by the [shared pitch service](../engines/shared-pitch.md).

#### MIDI controller sources

| Source | Input | Port group |
| --- | --- | --- |
| MODWHEEL | CC1 | CC |
| PRESSURE | Channel Pressure | Pressure |
| BREATH | CC2 | CC |
| EXPR | CC11 | CC |
| CC A–D | `midi.source_cc.a`–`d`; defaults CC16–19 (`startup`) | CC |

- Each source is unipolar, `value / 127`, with rest 0 (`modulation_controller_rest`).
- Choices for CC A–D are the eligible controller list (`eligible_modulation_ccs`, `tools/slate_tools/generation/parameter_validation.py`). Excluded: CC0, 32, 6, 38, 64, 96–101 and 120–127; controllers bound by Performance-owned parameters; controllers bound on every engine.
- CC A–D are device-wide System Config settings (Setup → MIDI → CC SRC). Slots may share a controller.
- A controller bound on some engines edits that parameter on timbres whose active engine binds it and feeds the assigned source on the others.
- Pitch Bend and controller values adopt together at block boundaries (`DirectMidiInputOwner::adopt_expression`).

#### Accent

- Controls: `accent.level` (0 to +12 dB, default +1.9 dB, CC 89) and `accent.filter` (0–1, default 0.50, CC 107). Engines: acid, sub, wavetable, fm, kick.
- Note sources: DIN, USB, LINEAR NOTE and EUCLIDEAN DIRECT accent at velocity 101–127 (`NoteVelocity::accents`, `accent_minimum` 101). Native ACID accents from its explicit step flag at nominal velocity 100 (`nominal_step_velocity`). Accent is never inferred from velocity for ACID.
- Latch: the synthesis kernel latches the flag per timbre on pitch-bearing actions (`set_accent_latch`). Engines read the latch.
- Effect (`engine_modulation.h`): prepared amplitude gain × linear Accent Level, and cutoff composition + `accent.filter × FILTER envelope`. Control preparation converts the dB level once (`control_preparation.cpp`).
- Accent does not create a gate or extend a deadline.

#### Modulation sequencer

- Per timbre: length `mod.sequence.length` 1–16; 16 bipolar step values; division (21 choices, one step per division); playback Loop, Retrigger, One-shot; transition Hold or Glide; amount `mod.sequence.amount` 0–1, default 1 (`ModulationSequenceControls`).
- Loop follows the shared transport position (`sequence_position` with `ModulationClockPoint`). Retrigger and One-shot count from articulation.
- Glide interpolates to the next step over the step interval. The last step wraps to the first step in Loop and Retrigger; the terminal One-shot step holds.
- One-shot stops at the final step (`finished`).

#### Note velocity

- Source: `v = ((raw − 1) / 126)^e` for valid Note On raw values 1–127, `e = 4^c` from Velocity Curve `c` (`NoteVelocity::shaped`, `velocity_curve_exponent`, `PreparedSoundControls::velocity_exponent`). Gain, VCF offset, the Velocity source and FM `VEL` use it.
- Accent uses the raw value (`NoteVelocity::accents`).
- Gain (`velocity_gain`): `1 − (1 − 1/127) × a`, with `a = d × (1 − v)` for `d ≥ 0` and `a = −d × v` for `d < 0`. Unity at the loud end, gain 1/127 at the quiet end for either polarity.
- Centered offset (`velocity_centered_offset`): `d × (v − 0.5)`.
- Fresh, Retrigger and Legato adopt the incoming velocity at the resolved sample. Release keeps the last accepted velocity. Destructive reset clears it.

| Control | Generated identity | CC | Default (SUB / Wavetable / Kick) | Engines |
| --- | --- | ---: | ---: | --- |
| VCA% | `engine.sub.velocity.vca_depth` | 28 | +50% / 0% / 0% | sub, wavetable, kick |
| VCF% | `engine.sub.velocity.vcf_depth` | 29 | 0% / 0% / 0% | sub, wavetable, fm, kick |
| VCRV | `engine.sub.velocity.curve` | 90 | 0% / 0% / 0% | acid, sub, wavetable, fm, kick |

| VCRV | −100% | −50% | 0% | +50% | +100% |
| --- | ---: | ---: | ---: | ---: | ---: |
| Exponent `e` | 0.25 | 0.5 | 1 | 2 | 4 |
| raw 32 → v | 0.70 | 0.50 | 0.25 | 0.06 | 0.004 |
| raw 64 → v | 0.84 | 0.71 | 0.50 | 0.25 | 0.06 |

- VCA gain multiplies the filter output before the shared VCA saturation (`apply_amplifier_block`).
- VCF adds the centered offset to the low-pass normalized cutoff composition, alongside key tracking, FILTER ADSR and cutoff routes.

### 5. Rate, interpolation and audio-rate boundary

- Audio consumes the current AMP gain for every sample. Oscillator phase and filter recurrence advance at the native rate.
- Modulation refresh and control adoption occur at frame zero of the nominal block; mid-block events apply at their resolved sample.
- Continuous audible controls interpolate with `BlockRamp::value`: frame `i` of `N` is `previous + (target − previous) × (i+1)/N`; the last frame equals `target`.
- Coefficient generation, descriptor walks and envelope validation stay outside sample recurrences.

### 6. Envelope state and event timing

- Accepted note actions apply before the resolved frame: Fresh and Retrigger begin Attack; connected notes and valid TIEs preserve stages; Release enters from the value at its resolved sample (`apply_envelope_action`).
- AMP reaches zero when Release completes. FILTER observes gate changes at their resolved sample.
- Sustain edits while held slew to the new level over one nominal block (`EnvelopeStage::sustain_slew`).

### 7. Envelope contract

- Attack, Decay, Sustain Level, Release. Output is finite unipolar. Attack ramps to unity; Decay moves to Sustain Level; Release moves to zero.
- Attack is linear. Decay and Release ease quadratically toward their endpoints: `target + (start − target) × (1 − phase)²` (`value_at<false>`, `envelope.cpp`). The shared envelope serves the articulated engines.
- Times are seconds (schema range 0–16 s for amp attack). Stage lengths round up to whole samples (`prepare_envelope_timing`, `ceil_binary32_product`).
- Envelope evaluation is independent of render segmentation.

### 8. Engine changes, publication and failure behavior

- Complete compatible control state is validated before adoption and published at nominal block boundaries.
- Ordinary edits keep the compatible articulation. Engine replacement releases old ownership and initializes new state ([engine lifecycle](../engines/engine-voice-lifecycle.md)).
- Invalid candidates leave the active sound intact.
- Invalid numeric state is detected at its owner and recovered locally.

## Verification

- Host: `tools/slate.py test`. Covers `tests/host/modulation_sources.cpp` (sequencer stop and clock pause) and `tests/host/envelopes.cpp`.
- Free and synced endpoint rates, clock acquisition and loss, frame-zero and mid-block triggers, equivalent render splits.
- Note patterns with NOTE, REST, TIE, Slide across wrap, octave changes and independent Accent.
- Route summation, Wavetable bank edges, Utility coupling, ADSR and glide duration capture, independent A/B state, generated panel/MIDI/preset round trips.
- Velocity 1, 32, 64, 100 and 127 over DIN, USB and LINEAR.
- R5: looping note patterns with all source classes active and expensive destinations moving; audio and producer timing under the [resource gate](../platform/f405-resource-envelope.md).
