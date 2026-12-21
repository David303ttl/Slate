# Kick engine

One monophonic drum voice with three layers: **Body** (fundamental), **Punch** (pitch-swept tone) and **Click** (transient). Each layer has its own amplitude envelope. Kick has no AMP envelope.

<!-- @generate flow kick -->

| Layer | Fields |
| --- | --- |
| Body | Wave, Harmonics, Level, Attack, Hold, Decay, Decay Curve, Direct, Phase Align, HP mode, HP frequency, HP ratio |
| Punch | Wave, Start Phase, Level, Shape, Sweep (Depth, Drop, Knee, Settle, Curve), Attack, Decay, Decay Curve |
| Click | Beater, Balance, Noise, Tone, Q, Fall, Delay, Decay, Level, HP |

- A hit starts Body and Punch and arms Click on the same frame.
- Layer levels: Body 75 %, Punch 70 %, Click 20 %. Timbre Level default is +5.5 dB.
- Kick pairs with every engine, including Kick.

## Pitch

| Tuning mode | Value | Range, default | Behavior |
| --- | --- | --- | --- |
| NOTE (default) | Tune Note | C1–C4 (MIDI 24–60), F1 (29) | Every hit plays the selected note |
| HZ | Tune Frequency | 30–265 Hz, 43.65 Hz | Every hit plays the selected frequency |
| KEYS | Transpose | −36…+36 st, 0 | Played key + Transpose, limited to MIDI 0–127 |

- Each mode keeps its own value. TUNE E2 shows the value of the active mode.
- NOTE and HZ ignore the played key and the SEQ KEY pitch shape. KEYS follows both.
- Pitch Bend (±2 semitones) and Pitch Offset apply in every mode.
- A mode change takes effect at the next hit. An edit of the active value moves a sounding hit across one block.
- Oscillator increments are limited to 45 % of the native rate.
- Slide time (0–0.5 s, default 0.066 s) glides Body and Punch together in KEYS only. TRK% and Slide read `--` outside KEYS.

## Controls

<!-- @generate fields kick -->

- `--` is shown for: Tune Note unless NOTE, Slide time and TRK% unless KEYS, Click Fall with the Tap beater, Sweep Drop at Knee 100 %, Sweep Settle at Knee 0 %.
- Time fields use a finer step at short times: 0.1 ms to 10 ms, 1 ms to 200 ms, 5 ms to 500 ms, 10 ms to 2 s, 50 ms above. Click Tone and HP: 5 Hz to 300 Hz, 10 Hz to 1 kHz, 20 Hz to 3 kHz, 50 Hz above.
- Click HP at 0 is OFF.
- BODY EG, PUNCH EG and SWEEP offer PUSH GRAPH.

## Body

- Wave: SINE or TRI. **Harmonics** 0–100 % blends in an odd-harmonic shaper. Polarity and zero crossings are preserved.
- **Body HP** high-passes the Body output:

| Mode | Cutoff |
| --- | --- |
| OFF (default) | Bypass |
| FIXED | 15–150 Hz, default 30 Hz |
| TRACK | 25–100 % of the fundamental, default 50 % |

- TRACK follows bend, Pitch Offset and Slide. The filter is a two-pole Butterworth.
- Body HP acts after Phase Align, so it shifts Body relative to Punch.
- **Phase Align** (default ON) offsets Body's start phase by the phase that the Punch sweep accumulates, so both layers are in phase when the sweep lands. Start Phase shifts both layers.
- With Phase Align ON, the Body attack is at least 32 frames.
- With Phase Align OFF, Body starts at phase 0 and the relative phase varies with pitch.

### Body Direct

- **DIR ON** (default): Body takes the Direct lane. It bypasses Utility, low-pass and Drive, with its own saturating knee. Only Punch and Click pass through the filter and Drive.
- **DIR OFF**: Body joins the main lane before Utility.
- Row 4 shows `BODY DIR` on UTILITY, Low-pass and FILTER while Direct is ON.

## Punch and sweep

| Field | Range | Default |
| --- | --- | --- |
| Sweep Depth | 0–96 st | 36 st |
| Drop | 0.2–100 ms | 4 ms |
| Knee | 0–100 % of Depth | 33 % |
| Settle | 1–1,000 ms | 40 ms |
| Sweep Curve | −3 … +6 | +3 |
| Punch Start Phase | 0–359° | 0° |
| Punch Shape | 0–100 % | 20 % |

- The sweep starts at Depth above the target pitch, falls to Knee × Depth above the target over Drop, then to the target over Settle.
- Knee 0 % skips Settle. Knee 100 % skips Drop. Depth 0 bypasses the sweep.
- Depth, Drop and Settle are captured at the hit. The contour is fixed for that hit.
- Punch Shape blends in the same shaper as Body Harmonics.

## Click

The Click layer synthesizes a beater and contact noise. Its tone, decay and noise do not follow the key, bend or Slide.

| Beater | Excitation |
| --- | --- |
| TAP (default) | One impulse |
| KNOCK | Sine at Tone with a pitch fall |
| METAL | Two sines, Tone and 1.47 × Tone |

| Field | Range | Default |
| --- | --- | --- |
| Balance | 0–100 % noise | 25 % |
| Tone | 300 Hz–12 kHz | 3 kHz |
| Q | 0.5–6 | 1 |
| Fall | 0–300 % | 0 % (KNOCK and METAL only) |
| Delay | 0–50 ms | 0 ms |
| Noise | FIX or VARY | FIX |
| Decay | 0.5–200 ms | 4 ms |
| HP | OFF, 30 Hz–12 kHz | OFF |

- Chain: beater and noise → band-pass at Tone → decay → clip → Click HP.
- FIX uses the same noise seed on every hit. VARY draws a new seed per hit.
- Beater, Balance, Tone, Q, Fall, Delay, Decay and Noise are captured at the hit.

## Layer envelopes

| Layer | Attack | Hold | Decay | Decay curve |
| --- | --- | --- | --- | --- |
| Body | 0–500 ms (12 ms) | 0–2,000 ms (25 ms) | 30–10,000 ms (650 ms) | −3 … +10 (+6.9) |
| Punch | 0–100 ms (0 ms) | none | 10–4,000 ms (120 ms) | −3 … +10 (+6.9) |
| Click | none | none | 0.5–200 ms (4 ms) | fixed |

- Attack rises linearly to unity. Hold stays at unity. Decay reaches exactly zero.
- Decay curve 0 is linear. Positive values fall faster early. Negative values hold, then fall late.

| Curve k | Level at the midpoint | Shape |
| ---: | ---: | --- |
| −3 | 0.82 | Holds, falls late |
| 0 | 0.50 | Linear |
| +3 | 0.18 | Exponential |
| +6 | 0.05 | Fast |
| +10 | 0.007 | Near-instant |

## Articulation

- **One-shot:** Note Off and gate release do not shorten a hit.
- **Retrigger:** the new hit starts at full level. The previous hit's output fades to zero over 32 frames.
- **Triggers:** Note On, LINEAR, EUCLIDEAN DIRECT and native ACID NOTE start a hit. TIE and REST leave the tail running.
- **Slide:** a NOTE with the Slide flag on an open gate applies its levels to the sounding hit. It starts no new hit.
- **Retirement:** the voice ends when its gate is closed, every layer is silent and the filter tails are below threshold.
- **Panic** silences the voice at once.
- A hit starts the FILTER and both MOD envelopes. Gate release releases them.

## Accent, velocity and modulation

- Accent multiplies Click Level by `1 + Accent Click` (default 25 %) and adds Accent Shape (default 15 points) to Punch Shape. A muted Click stays silent. Accent alone does not start a hit.
- VCA% and VCF% default to 0 %.
- Modulation sources: the shared list without AMP.
- Routes add to the saved value and are limited to the field's range. Discrete fields are not destinations.

| Destination | Applied |
| --- | --- |
| Sweep Depth, Drop, Settle, Click Tone, Balance, Fall, Decay | At the hit |
| Punch Decay, Body Decay | At decay entry |
| Body, Punch, Click Level | At the hit, then ramped live |
| Body Harmonics, Punch Shape | With level timing |

<!-- @generate mod_destinations kick -->

## Layer solo

- PUSH on **KICK MIX** cycles Off, Body, Punch, Click, Off.
- Row 4 shows `SOLO BODY`, `SOLO PNCH` or `SOLO CLIK`. On KICK MIX, `PUSH SOLO` follows it.
- Solo sets the other layers' levels to zero without changing saved values.
- Solo is volatile. It clears on Program or Project recall, audition and engine change. It has no MIDI address.

## Filter defaults

| Control | Default |
| --- | --- |
| Utility | Bypass |
| Low-pass | CLEAN12, cutoff 18,900 Hz, resonance 0 %, TRK 0 %, ENV 0 % |
| Drive, type, bass comp | 0 %, SOFT, OFF |
| Accent level, filter | +1.9 dB, 50 % |

## Kick CC shortcuts

<!-- @generate cc kick -->

- CC 20–27 follow the PERF pages left to right: KICK MIX, then KICK HIT.
- CC 16–18 (Body HP) are Kick-only and share numbers with the default `CC A–C` modulation sources. Other Kick CCs are also bound to fields of other engines; the timbre's active engine decides which (CC 5, 73 and 75 also set portamento time, AMP attack and AMP decay).
- Tune Note ignores its CC outside NOTE.
- NRPN only: Transpose, Punch Decay Curve, Punch Start Phase, Click Beater, Click Delay, Click Fall, Click Q, Tune Frequency, Accent Shape and Accent Click.

## Factory Programs

<!-- @generate factory_engine kick -->

- Slots 113–128 of bank B000 hold 16 Kick Programs.
