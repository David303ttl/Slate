# Monophonic Kick Engine

Kick (`EngineId::kick`, [`kick_engine.h`](../../../../firmware/engines/kick_engine.h)) is a one-member drum synthesizer with three layers in editing order: Body (fundamental), Punch (pitch-swept tone) and Click (transient). It uses the shared timing, note ownership, Accent, modulation and filter path. It has no AMP envelope; each layer owns its amplitude envelope (`kick::Amplitude`). All layers run at the native rate.

Signal flow, Direct lane and gain staging: [signal path](../runtime/signal-path.md#kick).

## Pitch

| Tuning Mode | Value | Range, default | Trigger behavior |
| --- | --- | --- | --- |
| NOTE (default) | Tune Note | C1–C4 (MIDI 24–60), default F1 (MIDI 29) | Selected note on every trigger |
| HZ | Tune Frequency | 30–265 Hz, default 43.65 Hz | Selected frequency on every trigger |
| KEYS | Transpose | −36…+36 st, default 0 | Resolved key + Transpose, clamped to MIDI 0–127 |

- Each mode keeps its own value. `Pitch::base()` reads the active mode's value (`kick_engine.cpp`); `kick::prepare_controls` stages the values.
- NOTE and HZ ignore the resolved key and [pitch shape](shared-pitch.md#pitch-shape). KEYS uses the [shared pitch](shared-pitch.md#identity-and-domains) key.
- Pitch Bend (±2 st, `pitch_bend_range_semitones`) and the shared Pitch Offset apply to both layers in every mode (`Pitch::frequency`).
- Both oscillator increments are limited to 45% of the native rate after pitch composition (`oscillator_limited_increment`, `oscillator_maximum_frequency_percent`).
- A Tuning Mode edit takes effect at the next hit (`Pitch::apply_admitted_action` copies `controls->mode` on a new hit). An edit to the active value, bend or Pitch Offset moves a sounding hit linearly across one block (`render_source`, `BlockRamp`).

## Layers

| Layer | Fields |
| --- | --- |
| Body | Wave, Harmonics, Level, Attack, Hold, Decay, Decay Curve, Direct, Phase Align, HP Mode, HP Frequency, HP Ratio |
| Punch | Wave, Start Phase, Level, Shape, Sweep Depth, Drop, Knee, Settle, Sweep Curve, Attack, Decay, Decay Curve |
| Click | Beater, Balance, Noise, Tone, Q, Fall, Delay, Decay, Level, HP |

Layer order: [signal path](../runtime/signal-path.md#kick).

| Field | Range | Default | Owner |
| --- | --- | --- | --- |
| Body, Punch, Click Level | 0–100%, linear | 75%, 70%, 20% | `engine.kick.{body,punch,click}.level` |
| Body Harmonics, Punch Shape | 0–100% blend | 0%, 20% | `layer_wave<triangle, shaped>` (`kick_contour.h`) |
| Punch Start Phase | 0–359° | 0° | `Oscillators::start` sets the Punch phase on every hit |
| Accent Click, Accent Shape | 0–100%, 0–100 pp | 25%, 15 | `effective<false>` (see [Accent](#accent-velocity-and-modulation)) |

- Harmonics and Shape: for normalized input `x`, `u = clamp(3x, −1, 1)` and wet signal `u × (1.5 − 0.5u²)`; output is `clean + amount × (wet − clean)`. Polarity and zero crossings are preserved. The blend precedes the amplitude envelope.
- Layer trims are binary32 constants: `main_trim = 0.3745036384` (Click and Punch) and `body_trim = 0.2500004039` (Body) (`kick_source.h`). `layer_peaks` checks them against binary64 references (relative tolerance 1e-6).
- A hit starts Body and Punch and arms Click on the same frame (`Generator::trigger`, `Hit::start`).

## Body high-pass

- SOUND → BODY HP (`engine.kick.body.hp_mode`): OFF bypasses; FIXED 15–150 Hz (default 30 Hz); TRACK 25–100% of the fundamental (default 50%).
- TRACK uses the fundamental at the end of each render span, including bend, Pitch Offset and Slide. The cutoff is capped at `filter_qualified_ceiling_hz` (`BodyCutoff::g`).
- Two-pole Butterworth, native rate (`LayerHighpass`, `prepare_filter`, `filter_butterworth_damping`).
- Mode and cutoff edits ramp over one native block (`LayerHighpass::retarget_highpass`). History is cleared at hit onset (`Hit::start`). The tail renders until `within_bounds(silence)` (`Hit::active`).
- Mode, FIXED and TRACK values are saved in every mode.
- Body HP acts on the Body output after Phase Align, so it shifts Body relative to Punch.

## Phase Align

- `engine.kick.body.phase_align`, default ON (`Entry::align`).
- ON: the Body start phase in cycles is `Start Phase / 360 + f0 × Σ`, modulo one (`Oscillators::start`, `landing`). `f0` is the hit fundamental including bend and Pitch Offset. `Σ` is the excess sweep time in seconds returned by `Sweep::start`.
- Per segment of `N` native intervals from ratio `a` to `b`, the excess is `(N × ((b − 1) + (a − b) × m) + (a − b) × (1/2 − expm1(−k/N)/12)) / native rate`, where `k` is Sweep Curve and `m = 1/k − exp(−k) / (1 − exp(−k))` (`FallingCurve::mean`, 0.5 at k = 0).
- ON: Body attack is at least `SLATE_AUDIO_BLOCK_FRAMES` (32) frames. Start Phase shifts both layers' start phases; the landing stays aligned.
- OFF: Body starts at phase 0. Relative layer phase varies with pitch.
- Above the 45% frequency limit the realized frequency, and therefore the landing, can differ from the formula.

## Body Direct

- `engine.kick.body.direct`, default ON.
- ON: Body takes the Direct lane (`Hit::render`, `direct_lane`). Routing, gain law, crossfade and bound: [Direct lanes](../runtime/signal-path.md#direct-lanes).
- Row 4 of UTILITY, Low-pass and FILTER shows `BODY DIR` while ON ([panel](#panel-and-midi)).

## Shared filter and gain defaults

| Control | Kick default | Source |
| --- | --- | --- |
| Utility | Bypass (base at minimum, width at maximum) | `is_bypass` (`utility_filter_controls.cpp`) |
| Low-pass | CLEAN12, cutoff 1.0 (18.9 kHz), resonance 0%, track 0%, envelope amount 0% | `filter.synthesis.lowpass.*`, `env.filter.amount` |
| Drive, Drive Type, Bass Compensation | 0%, SOFT, OFF | `filter.synthesis.lowpass.{drive,drive_type,bass_comp}` |
| VCA and VCF velocity depths, Velocity Curve | 0% (range −100…+100%) | `engine.sub.velocity.{vca_depth,vcf_depth,curve}` |
| Accent Level, Accent Filter | +1.9 dB, 0.50 | `accent.level`, `accent.filter` |
| Timbre Level | +5.5 dB | `output.timbre_level` |

- Key tracking applies only in KEYS, from the resolved key before Transpose (`Timbre::filter_key` → `Pitch::tracking`). In NOTE and HZ, TRK% shows `--`.

## Punch pitch envelope

| Field | Range | Default | Owner |
| --- | --- | --- | --- |
| Sweep Depth | 0…+96 st | +36 st | `engine.kick.sweep.depth` |
| Drop | 0.2–100 ms | 4 ms | `engine.kick.sweep.drop` |
| Knee | 0–100% of Depth | 33% | `engine.kick.sweep.knee` |
| Settle | 1–1,000 ms | 40 ms | `engine.kick.sweep.settle` |
| Sweep Curve | −3…+6 | +3 | `engine.kick.sweep.curve` |

- Depth, Drop and Settle are captured at the hit (`effective<true>` → `Entry`). Knee and Sweep Curve come from prepared controls. The contour is fixed for that hit.
- The knee interval is `Depth × Knee`. Knee 0% skips Settle. Knee 100% skips Drop. Zero Depth bypasses the sweep (`Sweep::start`).
- Each segment interpolates ratios `2^(s/12)` with the falling weight `w` of its curve. The ratio then holds at 1 (`Sweep::render`, `FallingCurve::prepare`, `Segment::prepare`).
- Phase is continuous across segments. Bend, tuning and KEYS slides move both layers together.

## Click synthesis

Click synthesizes its beater and contact noise. Its tone, decay and noise do not follow the drum key, bend or Slide (`ClickTone::prepare`, `Click::excite`).

| Beater | Excitation before noise | Partials |
| --- | --- | --- |
| Tap (default) | One impulse on the first Click frame | None |
| Knock | Sine at Tone with a pitch fall | Tone |
| Metal | Equal mix of sines | Tone and 1.47 × Tone (`metal_frequency_ratio`) |

| Field | Range | Default | Effect |
| --- | --- | --- | --- |
| Balance | 0–100% noise | 25% | Linear blend from the beater to noise |
| Tone | 300 Hz–12 kHz | 3 kHz | Resting partial frequency and band-pass center |
| Q | 0.5–6 | 1 | Band-pass selectivity |
| Fall | 0–300% | 0% | Partial frequency `f × (1 + Fall × w²)`, `w` the Click decay weight. Knock and Metal only; Tap ignores it |
| Delay | 0–50 ms | 0 ms | Click onset delay |
| Noise | Fixed or Vary | Fixed | Noise seed per hit |
| Decay | 0.5–200 ms | 4 ms | Fixed exponential, `click_decay_curve` 6.9 |

- Partials start at a rising zero crossing and are limited to 45% of the native rate (`Click::excite`).
- Fixed uses `fixed_seed` (0x9E3779B9) on every hit. Vary advances `Generator::noise`, which is timbre-owned.
- Captured at the hit: beater, balance, tone, Q, fall, delay, decay and noise (`Entry`, `Click::start`). Tone, Q and Decay are recomputed at the hit only when routed.
- Chain: source trims → sum → unity-peak two-pole band-pass → Click decay → clip to ±1 → Click HP (two-pole Butterworth, OFF or 30 Hz–12 kHz; OFF is a true bypass).
- Click filter histories clear at onset. The output filter tail renders until silent.

### Source trims

With `f` Tone (Hz), `T` Click Decay (s), `ω = 2πf / native rate`, `α = sin ω / (2Q)`, `b = α / (1 + α)` and `F = 1 / (1 + 6Q / (fT))`:

| Source | Trim | Code |
| --- | --- | --- |
| Tap | `1 / max(b, abs(2b cos ω / (1 + α)))` | `ClickTone::tap_trim` |
| Knock, Metal | `1 / F` | `ClickTone::pitched_trim` |
| Noise | `0.7 / sqrt(b × F)` | `ClickTone::noise_trim` |

- Test `source_trims` requires post-decay peaks of at least −6 dBFS for Tap and Knock and at least −12 dBFS for Metal and mean noise, over Tone 300 Hz–12 kHz, Q 0.5–6, decay 4–200 ms and Fall 0%.

## Layer amplitude envelopes

| Layer | Attack | Hold | Decay | Decay Curve |
| --- | --- | --- | --- | --- |
| Body | 0–500 ms, default 12 ms | 0–2,000 ms, default 25 ms | 30–10,000 ms, default 650 ms | k −3…+10, default +6.9 |
| Punch | 0–100 ms, default 0 ms | none | 10–4,000 ms, default 120 ms | k −3…+10, default +6.9 |
| Click | none (starts after Delay) | none | 0.5–200 ms, default 4 ms | fixed k +6.9 |

- Attack rises linearly to unity. Hold stays at unity. Decay reaches exact zero at its end (`Amplitude::render`).
- Effective durations are captured at stage entry and the decay curve at decay entry. Positive durations round up to whole native samples (`intervals`). Zero-length stages are skipped.
- Falling weight for normalized time `x`: `w = (exp(−kx) − exp(−k)) / (1 − exp(−k))`, or `1 − x` at k = 0. The value is `end + (start − end) × w`. Prepared coefficients are used in the sample loop (`FallingCurve::prepare`, `falling_curve.h`).

| k | w(0.5) | Shape |
| ---: | ---: | --- |
| −3 | 0.82 | Holds, falls late |
| 0 | 0.50 | Linear |
| +3 | 0.18 | Exponential |
| +6 | 0.05 | Fast |
| +10 | 0.007 | Near-instant (Decay Curve only) |

## Mono articulation

- **Retrigger:** the new hit starts at full level. The last output of each lane fades linearly to zero over 32 frames (`Generator::trigger`, `overlap`). The engine declares `continuous_retrigger`, so the kernel adds no handoff fade (`synthesis_kernel_lifecycle_impl.h`). A retrigger during the fade starts from the current output (`Generator::last`).
- **One-shot:** Note Off and gate release do not shorten a hit. `KickArticulation::trigger` ignores release, and `sustains_amplifier` holds the AMP role while the source sounds.
- **Retirement:** the member retires when its gate is closed, no layer is active and filter tails are below `silence_threshold` (1e-6). A pending Attack keeps the hit active (`Amplitude::active`, `query_voice_lifecycle`).
- **Triggers:** Note On, LINEAR, EUCLIDEAN DIRECT and native ACID NOTE start a hit (`anticipate`). TIE and REST leave the tail running.
- **Slide:** a NOTE connected to an open gate with the slide flag starts no hit. It applies its entry levels to the sounding hit (`KickArticulation::trigger`, `update_hit`). Without an open gate it starts a hit.
- **KEYS glide:** Body and Punch glide together on the [Slide trajectory](acid-engine.md#pitch-transition-and-slide). NOTE and HZ pitch does not move.
- **Panic and captured-member silence** retire the member immediately (`silence_members`, `silence_captured_member`).

## Accent, velocity and modulation

- Velocity depths: [shared ±100% range](../runtime/modulation-contract.md#note-velocity), default 0%.
- Accent: Click Level is multiplied by `1 + Accent Click` and Punch Shape is increased by Accent Shape, applied after route summation and bounded to unity (`effective<false>`). A muted Click stays silent. Accent alone does not start a hit.
- The kernel latches the Accent flag per pitch-bearing action ([lifecycle](engine-voice-lifecycle.md#accent-latch)).
- A hit entry triggers FILTER and both MOD envelopes. Gate release releases them (`apply_note_action`).
- Kick sources are the shared list without AMP (AMP is available to acid, sub and wavetable only). No source comes from the other timbre.
- Routes follow the [shared source modes](../runtime/modulation-contract.md#4-sources-and-scope).

### Matrix destinations

Destinations are the Kick fields with `modulation.destination` true in [`parameters.json`](../../../../definitions/parameters/parameters.json).

| Destination | Capture |
| --- | --- |
| Sweep Depth, Drop, Settle, Click Tone, Click Balance, Click Fall, Click Decay | At the hit. Envelope sources are zero on trigger (`engine_modulation.h`). Tap ignores Fall and keeps its value. |
| Punch Decay, Body Decay | At decay entry |
| Body, Punch, Click Level | At hit start. Live changes ramp over one block. |
| Body Harmonics, Punch Shape | With level timing, before the layer envelope |

- Routes add to the saved value and bound the result to the field range (`bounded`, `modulation_program.cpp`). Saved values are not changed.
- Discrete fields are not matrix destinations.

## Resources

- **State:** three layer states, filter histories, prepared coefficients and the last lane output live in the kernel storage in CCM (`BasicSynthesisKernel`, `SLATE_CPU_DATA`). Each Click holds two phase accumulators, a noise word, a delay counter, a decay and a filter chain (`Click`).
- No new lookup tables, delay lines or asset buffers.
- **Audio CPU:** the complete producer through publication, including the retrigger fade and preemption, is at most 121,508 of 127,904 cycles per block ([envelope](../platform/f405-resource-envelope.md#audio-and-foreground-budgets)).
- **Foreground:** prepare authored coefficients on edit. Note admission resets layer state and computes captured sweep ratios and the Phase Align offset. It derives Click filter coefficients only when Click Tone or Click Decay is routed. Each service slice is at most 16,800 cycles with zero new foreground overruns.

## Panel and MIDI

Pages, labels, defaults and bindings are generated from the [parameter schema](../../../../definitions/parameters/parameters.json). Every Kick field has one [panel home](../control/operator-ui-and-scale-contract.md#panel) and an NRPN route. A PERF mirror edits the same saved value.

| Section | Page (label) | E1 | E2 | E3 | E4 |
| --- | --- | --- | --- | --- | --- |
| PERF | KICK MIX | Body Level (BODY) | Punch Level (PNCH) | Click Level (CLIK) | Click Tone (TONE) |
| PERF | KICK HIT | Sweep Depth (BEND) | Settle (SETL) | Punch Decay (BODY) | Body Decay (TAIL) |
| SOUND | TUNE | Tuning Mode | Tune Note / Tune Frequency / Transpose | Slide Time | |
| SOUND | BODY | Wave | Harmonics | Direct | Phase Align |
| SOUND | BODY HP | Mode | Frequency | Ratio | |
| SOUND | PUNCH | Wave | Start Phase | Shape | Accent Shape |
| SOUND | CLICK | Beater | Balance | Fall | Noise |
| SOUND | CLICK EQ | Tone | Q | HP | Accent Click |
| ENV | BODY EG | Attack | Hold | Decay | Decay Curve |
| ENV | SWEEP | Sweep Depth | Drop | Knee | Settle |
| ENV | PUNCH EG | Attack | Decay | Decay Curve | Sweep Curve |
| ENV | CLICK EG | Delay | Decay | | |

- Time fields use the generated `percussion_time` scale: 0.1 ms steps to 10 ms, 1 ms to 200 ms, 5 ms to 500 ms, 10 ms to 2 s and 50 ms above. Click Tone and HP use `percussion_frequency`: 5 Hz steps to 300 Hz, 10 Hz to 1 kHz, 20 Hz to 3 kHz and 50 Hz above.
- Sweep Depth steps by 0.1 st and Tune Frequency by 0.02 Hz (editor steps).
- `--` display (`inactive_when`): Tune Note unless NOTE; Slide Time and Low-pass TRK% unless KEYS; Click Fall with Tap; Sweep Drop at Knee 100%; Sweep Settle at Knee 0%.
- Tuning Mode selects the TUNE E2 field (`alternate_selector`).
- BODY EG, SWEEP and PUNCH EG offer PUSH GRAPH ([graph view](../control/operator-ui-and-scale-contract.md#parameter-editor-layout-locked)).

### Layer solo

- PUSH on KICK MIX cycles Off → Body → Punch → Click → Off (`SynthesisKernel::cycle_solo_layer`).
- Solo sets the other layers' effective levels to zero. The change ramps over one block (`effective`, `Hit::update`). Envelopes, phases, saved levels and the other timbre are not affected.
- Row 4 (`SoundPanel::render_editor_help`):
  - Solo active: `SOLO BODY`, `SOLO PNCH` or `SOLO CLIK` in the first nine cells on Kick SOUND, ENV and PERF pages. On KICK MIX, `PUSH SOLO` follows it.
  - Solo off on KICK MIX: `PUSH SOLO BODY`.
  - ENV graph pages: `PUSH GRAPH`.
  - UTILITY: `BYPASS` when bypassed.
  - UTILITY, Low-pass and FILTER: `BODY DIR` when Direct is ON. On UTILITY, with solo active and Utility bypassed, `BODY DIR` is hidden.
- Solo is volatile: no parameter, MIDI or SysEx address. It clears on binding change (`publish_binding`), Program or Project recall and audition (`kick_solo_recall`).

### CC shortcuts

| CC | Field | CC | Field | CC | Field |
| ---: | --- | ---: | --- | ---: | --- |
| 20 | Body Level | 3 | Body Hold | 102 | Tuning Mode |
| 21 | Punch Level | 5 | Slide Time | 108 | Sweep Drop |
| 22 | Click Level | 9 | Body Decay Curve | 109 | Sweep Knee |
| 23 | Click Tone | 12 | Body Wave | 112 | Tune Note |
| 24 | Sweep Depth | 13 | Punch Wave | 113 | Punch Shape |
| 25 | Sweep Settle | 15 | Body Direct | 114 | Click Balance |
| 26 | Punch Decay | 30 | Punch Attack | 115 | Body Harmonics |
| 27 | Body Decay | 73 | Body Attack | 116 | Sweep Curve |
| 16 | Body HP Mode | 75 | Click Decay | 117 | Click Noise |
| 17 | Body HP Frequency | | | 118 | Click HP |
| 18 | Body HP Ratio | | | 119 | Body Phase Align |

- CC 20–27 follow the PERF pages left to right (KICK MIX, then KICK HIT).
- Each Kick CC is also bound to a parameter of another engine. Resolution is engine-scoped (`slate_parameter_cc_binding(engine, cc)`).
- Tune Note ignores its CC outside NOTE (`ignore_cc`).
- CC 5, 73 and 75 are also bound to the portamento time, AMP attack and AMP decay of the other engines.
- No CC (NRPN only): Transpose, Punch Decay Curve, Punch Start Phase, Click Beater, Click Delay, Click Fall, Click Q, Tune Frequency, Accent Shape and Accent Click.

## Factory Programs

- Sixteen Kick Programs in slots 113–128 of factory bank 000. Owner: [`definitions/presets/programs.json`](../../../../definitions/presets/programs.json) (`engine: kick`).
- Each record lists the fields the Program sets; other fields hold their defaults.
- [AUDITION](../control/operator-ui-and-scale-contract.md) browses them.
- Timbre Level calibration to the factory peak band: `tools/calibrate_factory_levels.py`.

| Slot | Program | Slot | Program |
| ---: | --- | ---: | --- |
| 113 | Init Kick | 121 | Minimal Tick |
| 114 | Long 808 | 122 | Dry Thud |
| 115 | Short 808 | 123 | Felt Acoustic |
| 116 | Punch 909 | 124 | Wood Acoustic |
| 117 | Hard 909 | 125 | Trap Bass |
| 118 | Techno Drive | 126 | Laser Drop |
| 119 | Hard Tail | 127 | Metal Strike |
| 120 | Deep House | 128 | Sub Only |

## Pairing qualification

- Kick is admitted per pairing ([mono member admission](engine-voice-lifecycle.md#mono-member-admission)). Kick pairs with every engine, including Kick: it is not `single_instance`.
- Measure on R5 Timing with SUB, Acid, Wavetable and FM in both A/B orders, plus Kick with Kick, using the [musical workload](../platform/f405-resource-envelope.md#r5-musical-qualification) and the production render path.
- Report the complete producer peak through publication including preemption, the worst foreground slice and fault counts per assignment. Require at most 121,508 cycles per 32-frame block, at most 16,800 cycles per foreground slice and zero new foreground overruns, underruns or deadline misses.
- Admit a pairing on its worse A/B result. Both assignments must pass. A missing measurement leaves support open.

## Verification

Host (`tools/slate.py test --target <name>` with the pinned Python `-I -S`):

| Target | Coverage |
| --- | --- |
| `kick_reference` | `source_trims`, `alignment` (Phase Align error ≤ 3°), `compare_clicks` (sample error < 0.001), `click_isolation`, `decay_capture`, `body_highpass`, `every_source_shape_matches_reference`, `rapid_retrigger` (32-frame fade), `layer_peaks` (trims), `aligned_landing_carries_more_energy`, `prepared_click_curve_matches_runtime_preparation` |
| `control_publication` | `kick_note_lifecycle`, `kick_retrigger_gain_join`, `kick_gate_and_entry_routes` |
| `application_runtime` | `kick_panel` (`engines.cpp`), `kick_solo_recall` (`sequencers.cpp`), `recall_refuses_a_second_bank_engine` (`presets.cpp`, Kick pairs with every engine) |
| `parameters` | `kick_editor_scales`, `kick_bindings` (`parameters.c`) |

R5: [pairing qualification](#pairing-qualification) with the complete producer peak and foreground-slice limits above.
