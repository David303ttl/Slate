# Wavetable Engine

## Contract

- One mono timbre member: OSC1, OSC2 and one [SUB](#sub-oscillator) oscillator (`WavetableSource`, `firmware/engines/wavetable_source.h`).
- Each oscillator selects a bank from the shared USB catalog. Banks are validated PCM16 in resident RAM ([runtime lookup](wavetable-flash-profile.md#runtime-lookup), [bank file format](wavetable-flash-profile.md#bank-file-format)).
- Signal flow: [signal path](../runtime/signal-path.md#wavetable). Release and successor reuse follow the [voice lifecycle](engine-voice-lifecycle.md).
- Wavetable and FM are not admitted on the same Performance.

## Oscillators, lookup, and phase

| Quantity | Contract | Owner |
| --- | --- | --- |
| Tuned increment | Common increment × oscillator tuning, capped at `oscillator_maximum_signed_increment` (0.45 × native rate) | `tuned_increment`, `lane_tunings` (`firmware/engines/wavetable_engine.cpp`); `firmware/core/oscillator_phase.h` |
| Constant pitch | One tuned increment per span | `WavetableArticulation::render_source` |
| Moving pitch | Tuned per sample along the trajectory | `WavetableArticulation::render_source` |
| Mixer | Dry = OSC1 + OSC2, levels ramped over the nominal block, fixed gain 0.25 (dry bound ±0.5) | `wavetable_mix_gain`, `WavetableSource::render` |
| Lane skip | A lane is not read when unused by the dry mix, FM and ring | `WavetableSource::begin_block` (`audible`) |
| Row decision | At nominal block start or pitch-target change | `WavetableArticulation::render_source` (`hint.decide`) |
| Note entry | Each oscillator phase = start phase, a matrix destination evaluated at entry; SUB phase = 0; connected notes keep phase | `WavetableArticulation::trigger`, `WavetableSource::restart_phase` |

- Pitch bend and portamento act on the common trajectory before per-oscillator tuning.
- Direct, LINEAR and native ACID use the common note actions.

## Controls

Parameters from [`definitions/parameters/parameters.json`](../../../../definitions/parameters/parameters.json); direct CCs from the [generated MIDI map](../../../../firmware/generated/parameters/midi_map.json).

| Control | Range | Default | Direct CC |
| --- | --- | --- | --- |
| OSC1 / OSC2 position (`engine.wt.oscN.position`) | 0…1 | 0 | 112 / 116 |
| OSC1 / OSC2 level | 0…1 | 1 / 0 | 113 / 117 |
| OSC1 / OSC2 tuning | −24…+24 semitones | 0 | 114 / 118 |
| OSC1 / OSC2 fine tuning | −100…+100 cents | 0 | 115 / 119 |
| OSC1 / OSC2 frame (FRM) | 1…frame count | 1 | 86 / 3 |
| OSC1 / OSC2 bank | 0…255 (`initial_bank_id`…`last_bank_id`) | 0 (W000) | NRPN only |
| OSC1 / OSC2 start phase | 0…1 cycle | 0 | 22 / 23 |
| OSC1 / OSC2 phase warp | −1…+1 | 0 | 24 / 25 |
| OSC1 / OSC2 warp mode | BEND, MIRROR, SYNC, PWM, QUANT | BEND | 20 / 21 |
| OSC2 ratio (`engine.wt.fm.ratio`) | FREE, 1:4, 1:2, 1:1, 3:2, 2:1, 3:1, 4:1, 8:1 | FREE | 108 |
| FM depth (`engine.wt.fm.depth`) | −8…+8 | 0 | 109 |
| Ring mix (`engine.wt.ring_mod`) | 0…1 | 0 | 26 |
| SUB level | 0…1 | 0 | 9 |
| SUB shape | SINE, TRIANGLE, SAW, SQUARE | SINE | 12 |
| SUB octave | OCT_MINUS_2, OCT_MINUS_1, OCT_0 | OCT_MINUS_1 | 13 |
| SUB Direct | OFF, ON | OFF | 15 |
| Transition | RETRIGGER, LEGATO | RETRIGGER | 68 |
| Portamento mode | OFF, ON, AUTO | OFF | 65, 102 |
| Portamento time | 0…5 s | 0.1 s | 5 |
| Bend range | 0…24 semitones | 2 | 27 |

- Bank kind selects the active position control: MORPH uses POS (0–100 %); SINGLE uses FRM. The resident SINGLE view has one frame, so position has no effect on it ([selection and residency](wavetable-flash-profile.md#selection-and-residency)).
- Bank selectors accept absolute 0–255 NRPN and editor values ([Wavetable selection](../control/midi-control-and-sysex-protocol.md#wavetable-selection)).
- Panel: after a medium change, lanes still playing earlier PCM show `* RAM ONLY  RESELECT` (`firmware/application/sound_panel.cpp`).
- Modulation destinations: `WT1_POS`, `WT1_LEVEL`, `WT1_PITCH`, `WT1_PHASE`, `WT1_WARP`, the OSC2 counterparts, `WT_RATIO`, `WT_FM`, `WT_RING`, `WT_SUB`, `WT_PORTA` ([modulation contract](../runtime/modulation-contract.md#3-composition-and-depth)). Oscillator pitch offsets have no NRPN or CC binding.

## Sub oscillator

Implementation: `WavetableSource::render_sub` (`firmware/engines/wavetable_source.cpp`).

- Own 32-bit phase, native rate. Increment = common post-glide, post-bend, post-pitch-offset increment shifted right by the octave shift (0, 1 or 2) and capped at the oscillator limit (`tunings.sub`). Independent of OSC tuning, ratio, warp, FM and ring.
- Shapes:

| Shape | Source |
| --- | --- |
| SINE | `oscillator_sine_word` |
| TRIANGLE | `oscillator_triangle_word` |
| SAW | Shared band-limited saw rows |
| SQUARE | 50 % saw-difference pulse (`row_pulse_fraction`), bounded to ±1 |

- Row decision at nominal block starts and pitch-target changes. Rows are unheld after silence or phase restart, so the next row is adopted directly.
- Level: `sub.level` × 0.25 (`wavetable_mix_gain`). With the dry bound ±0.5, the source bound is ±0.75. Level ramps over the nominal block.
- Phase advances at every level, including zero. Fresh notes and retriggers reset it to 0; connected Legato or Tie notes keep it. No FM or ring coupling.
- Direct ON routes the sub to the Direct lane ([routing and law](../runtime/signal-path.md#direct-lanes)).

## Asset identity and lifecycle

- Each oscillator's bank and frame are validated before publication. Resident banks fill the `WavetableSet` slots (`maximum_engine_banks` = 4, `firmware/common/wavetable_set.h`).
- Resident PCM remains playable after USB removal. Buffer lifetimes are owned by the [RAM playback profile](wavetable-flash-profile.md#selection-and-residency).
- A failed candidate leaves the published sound and controls unchanged.
- Panel conflicts show `BUSY` (`sound_panel.cpp`).
- Programs and Projects store global bank numbers and authored POS/FRM values ([preset field encoding](../control/preset-state-and-recovery.md#semantic-payload), [shared USB banks](../control/preset-state-and-recovery.md#shared-usb-banks)).

### Factory library

Assignments: [`definitions/wavetables/factory.json`](../../../../definitions/wavetables/factory.json).

- Every factory source is a recipe (`MORPH_RECIPES`, `SINGLE_RECIPES`, `recipe_frames`, `tools/slate_tools/images/wavetable_author.py`); random content uses the fixed `RECIPE_SEED`.
- MORPH banks: 16 frames × 128 samples. A recipe is a sweep of 16 frames; partials above harmonic 6 are limited to 6/h of the strongest (`_tilted`).
- SINGLE banks: 32 independent 256-sample cycles. All cycles of a bank are distinct (`recipe_frames`).
- No two MORPH endpoint frames and no two SINGLE cycles are closer than the distinctness bound (`DISTINCT_CYCLE_DISTANCE`, `tools/slate_tools/checks/wavetable_mip_tests.py`).

MORPH banks (POS 0 % = frame 1, 100 % = frame 16):

| Bank | Name | Sweep |
| --- | --- | --- |
| W000 | Sine Saw | Sine, triangle, saw. Default for both WT oscillators. |
| W001 | Sub Bass | Sine with a soft 3rd, then octave and 3rd, then a rounded saw. |
| W002 | Growl Bass | Saturated saw; a notch climbs harmonics 2–8, then a vocal mid peak rises. |
| W003 | Pulse Width | Pulse duty 50 % to 5 %. |
| W004 | Resonant Sweep | Saw through a resonant low-pass; cutoff harmonic 2 to 40. |
| W005 | Hard Sync | Phase-reset slave saw, ratio 1.25 to 8. |
| W006 | Fold Depth | Sine wavefolder, gain 1 to 8; bias fades out. |
| W007 | Phase Bend | Windowed resonance phase distortion, resonance 1 to 12. |
| W008 | Drawbars | Organ drawbar registrations up to the full mixture. |
| W009 | Tine Keys | Soft tine to a barking tine (2nd, 7th–9th). |
| W010 | Plucked String | Pick position 0.5 to 0.03. |
| W011 | Bowed String | Bow pressure brightness through a fixed body resonance. |
| W012 | Brass | Lip tension: mellow to brassy. |
| W013 | Reed | Clarinet odd harmonics to a reedy even fill. |
| W014 | Vowels | Moving formants U, O, A, E, I. |
| W015 | Choir | Ensemble formants; the 3rd formant moves 2.0 to 3.6 kHz. |
| W016 | Bell Metal | Sparse chime to struck metal. |
| W017 | Glass Mallet | Marimba, vibraphone, glass. |
| W018 | Chord Stack | Octave, fifth, major, minor, sus and major-seventh partial stacks. |
| W019 | Comb Sweep | Harmonic comb, spacing 2 to 9. |
| W020 | Noise Bloom | Pitched tone, seeded band noise, sparse chord. |

SINGLE banks (FRM 1–32):

| Bank | Name | FRM | Cycles |
| --- | --- | ---: | --- |
| W021 | FM Operators | 1 | sine |
|  |  | 2–10 | sine plus one or two partials from the 2nd to the 9th |
|  |  | 11–15 | half-wave, full-wave, gated quarter, double-rate first half, rectified double-rate first half |
|  |  | 16–18 | sin⁵, sine × \|sin 3x\|, signed fourth root of sine |
|  |  | 19–29 | phase-modulated sine, modulator ratios 1–9, index 0.6–2.0 |
|  |  | 30–32 | phase-modulated 2nd and 3rd harmonic carriers, nested modulator |
| W022 | Analog | 1–4 | saw: 4, 8, 16 harmonics, full |
|  |  | 5–8 | square: to the 5th, 9th, 17th, full |
|  |  | 9 | triangle |
|  |  | 10–16 | pulse 43, 36, 30, 25, 18, 11, 5 % |
|  |  | 17–21 | saw: 2, 3, 6, 11, 28 harmonics |
|  |  | 22 | square to the 3rd |
|  |  | 23–25 | saw with a resonant peak at the 5th, 11th, 20th |
|  |  | 26–30 | saw and square, saw with reinforced 2nd or 3rd multiples, saw and pulse, triangle and square |
|  |  | 31–32 | low-passed saw, high-passed saw |
| W023 | Keys and Pads | 1–4 | tine electric piano |
|  |  | 5–8 | reed electric piano |
|  |  | 9–14 | clavinet pickup positions |
|  |  | 15–20 | organ percussion registrations |
|  |  | 21–26 | string pads |
|  |  | 27–32 | chorused pads |
| W024 | Vocal Formants | 1–24 | vowels U, O, A, E, I, ER at 98, 131, 175, 233 Hz; six frames per fundamental |
|  |  | 25–32 | choir U, O, A, E with singer formants at 131 and 175 Hz |
| W025 | Acoustic | 1–6 | plucked strings |
|  |  | 7–12 | reeds |
|  |  | 13–18 | brass |
|  |  | 19–24 | flutes |
|  |  | 25–32 | mallets |
| W026 | Digital | 1–6 | sine, saw and triangle at 2 and 3 bits |
|  |  | 7–13 | sample-held sine (5, 7, 11, 16 steps) and saw (3, 5, 7 steps) |
|  |  | 14–18 | chip pulse stacks and a stepped sequence |
|  |  | 19–27 | bitwise and modular-ramp tables |
|  |  | 28–32 | seeded stepped random tables, 6–48 steps |
| W027 | Bells | 1–32 | fundamental plus 2–5 sparse partials, dark to bright |
| W028 | Grit | 1–32 | bit-crushed noise (12), ring-modulated saws (10) and comb noise (10), dark to bright |
| W029 | Bass Cycles | 1–4 | sub: fundamental with low partials |
|  |  | 5–9 | saturated biased sines |
|  |  | 10–13 | saturated saws |
|  |  | 14–18 | fundamental-weighted pulses 42, 30, 20, 12, 7 % |
|  |  | 19–24 | saws notched at the 2nd, 3rd, 4th, 5th, 7th, 9th |
|  |  | 25–32 | saws with a formant from the 2nd to the 13th |

## Independent banks and through-zero FM

Bank formats: [runtime lookup](wavetable-flash-profile.md#runtime-lookup), [bank file format](wavetable-flash-profile.md#bank-file-format).

- Bank selectors: `engine.wt.oscN.bank`, 0–255. MORPH: 16 × 128. SINGLE: 1–32 × 256.
- FM depth: signed modulation index ±8 (`maximum_fm_index`, `wavetable_source.cpp`). The matrix destination `WT_FM` is prepared at the control cadence. The effective depth ramps per sample (`fm_depth_`).
- With depth active, OSC1 increment:
  - `deviation = index × modulator × m`, where `modulator` is OSC2's tuned increment and `m` is the bipolar OSC2 sample normalized to PCM16 full scale (`pcm16_sample_normalization`).
  - `carrier = oscillator_signed_increment(base + deviation)`, where `base` is OSC1's tuned pre-FM increment including pitch motion. A negative index inverts the modulator.
- OSC1 row hint: `fm_peak_increment` = carrier + |index| × modulator, capped at `oscillator_maximum_signed_increment`.
- OSC2 is evaluated once per native sample. FM uses the unscaled OSC2 sample; OSC2 level applies only to its mixer contribution. OSC1 phase keeps running at zero level.
- Uncoupled renderer: zero FM depth and zero ring mix.
- OSC2 ratio (`engine.wt.fm.ratio`): non-FREE choices set OSC2 increment = tuned OSC1 × ratio × OSC2 tuning. Ratio values: FREE 1, 1:4 0.25, 1:2 0.5, 1:1 1, 3:2 1.5, 2:1 2, 3:1 3, 4:1 4, 8:1 8 (`fm_ratio_values`, `wavetable_engine.cpp`). The choice is a stepped matrix destination.
- Start phase: cycle fraction 0…1, a matrix destination evaluated at note entry.
- Phase warp: amount −1…+1, zero is the identity in every mode. The mode latches at nominal block start; the amount ramps per sample. With `w` the amount and `a = |w|`:

| Mode | Lookup phase `p` |
| --- | --- |
| BEND | `p + w·p·(1 − p)`; cycle endpoints fixed |
| MIRROR | Identity up to `s = 1 − a/2`, then `s·(1 − p)/(1 − s)`. Negative `w` reflects the head instead |
| SYNC | `frac(p·(1 + 7a))`. Negative `w` reads backward |
| PWM | Duty `d = ½ + 0.45·w`; piecewise linear, `p = d` maps to ½ |
| QUANT | Keep `10 − round(8a)` phase bits, centred in each step |

  SYNC, PWM and QUANT are not band limited. Their aliasing is covered by [verification](#verification-obligations).

- Ring mix: `output = 0.25 × (dry + ring × (carrier × modulator − dry))`, `dry = L1 × carrier + L2 × modulator`, where carrier and modulator are normalized waves before their level controls. Ring 0 selects the dry mix.

## Verification obligations

- Host, `wavetable_source_test` (`tests/host/wavetable_source.cpp`): mixed kinds, independent banks, SUB waveforms, SUB level ramp and free-running phase, SUB Direct crossfade, warp modes, bank fades, FM peak increment, coupled waveforms.
- Host, `application_runtime` (`tests/host/application_runtime/wavetable.cpp`): panel and MIDI controls, articulation and tuned pitch, SUB Direct bypass of the low-pass, start phase and ratio set at note entry.
- Host, `python -I -S tools/slate.py test --target wavetable-fm` ([wavetable-fm check](wavetable-flash-profile.md#verification)).
- Flash lookup and fade checks: [verification](wavetable-flash-profile.md#verification).
- R5: both audible oscillators during a bank transition with a SUB or Acid companion, with concurrent note and control changes, under the [shared resource gate](../platform/f405-resource-envelope.md#audio-and-foreground-budgets).
- Shared MIDI qualification of every editable Wavetable control: [MIDI qualification](../control/midi-control-and-sysex-protocol.md#qualification).
