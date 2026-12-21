# Wavetable engine

One monophonic voice with two wavetable oscillators (OSC1, OSC2), through-zero FM from OSC2 to OSC1, ring modulation and an independent SUB oscillator.

<!-- @generate flow wavetable -->

- Wavetable and FM cannot run on both timbres at once.
- Wavetable banks come from the USB key. A bank that is already resident in RAM keeps playing after the key is removed.

## Oscillators

| Quantity | Behavior |
| --- | --- |
| Bank | W000–W255. One bank per oscillator |
| Position (POS) | Moves through a MORPH bank, 0–100 % |
| Frame (FRM) | Selects one cycle of a SINGLE bank, 1 to the bank's frame count |
| Level | Each oscillator's level in the dry mix |
| Tune, Fine | ±24 semitones, ±100 cents |
| Start phase (PHAS) | Phase at note entry, 0–100 % of a cycle |
| Warp (WARP, WMOD) | Phase warp amount ±100 % and mode |

| Bank kind | Layout | Position control |
| --- | --- | --- |
| MORPH | 16 frames of 128 samples | POS |
| SINGLE | 1–32 independent frames of 256 samples | FRM |

- The panel shows POS for a MORPH bank and FRM for a SINGLE bank on the same encoder. The unused value is kept.
- The dry mix is OSC1 + OSC2 at a fixed gain of 0.25.
- A lane the dry mix, FM and ring do not use is not read.
- Pitch is limited to 45 % of the native rate.

### Warp modes

Amount 0 is the identity in every mode. `p` is the cycle phase and `w` the amount.

| Mode | Phase read | Band-limited |
| --- | --- | --- |
| BEND | `p + w·p·(1 − p)`. Cycle endpoints fixed | yes |
| MIRROR | Identity up to a point, then reflected. Negative amounts reflect the head | yes |
| SYNC | `frac(p·(1 + 7|w|))`. Negative reads backward | no |
| PWM | Duty `½ + 0.45·w`, piecewise linear | no |
| QUANT | Keeps `10 − round(8|w|)` phase bits | no |

## FM and ring

| Control | Values | Default |
| --- | --- | --- |
| OSC2 ratio (RAT) | FREE, 1:4, 1:2, 1:1, 3:2, 2:1, 3:1, 4:1, 8:1 | FREE |
| FM depth (FM) | −8 to +8 | 0 |
| Ring mix (RING) | 0–100 % | 0 |

- FM is through-zero frequency modulation: depth × OSC2's tuned increment × OSC2's sample is added to OSC1's increment, so OSC1's phase can run backward. A negative depth inverts the modulator.
- FM uses the unscaled OSC2 sample. OSC2 level affects only its dry contribution.
- A non-FREE ratio sets OSC2's increment to OSC1's tuned increment × ratio × OSC2 tuning.
- Ring output: `0.25 × (dry + ring × (carrier × modulator − dry))`. Ring 0 is the dry mix.
- OSC1 keeps running at level 0 so that it can carry the FM.

## SUB oscillator

| Control | Values | Default |
| --- | --- | --- |
| Level (SUB) | 0–100 % | 0 % |
| Shape (SHAP) | SINE, TRI, SAW, SQR | SINE |
| Octave (OCT) | −2, −1, 0 | −1 |
| Direct (DIR) | OFF, ON | OFF |

- The SUB oscillator is independent of OSC tuning, ratio, warp, FM and ring.
- Its phase keeps running at level 0. A fresh note resets it to 0. A connected note keeps it.
- Direct ON sends the SUB oscillator around Utility, low-pass and Drive. See [Direct lanes](05-signal-chain.md#direct-lanes).

## Controls

<!-- @generate fields wavetable -->

- PH1 and PH2 hold start phase, warp amount and warp mode of each oscillator.
- Pitch Bend and portamento act on the common pitch before each oscillator's tuning.
- After a key change, a lane that still plays earlier audio shows `* RAM ONLY  RESELECT`. Select the bank again.

## Articulation

Wavetable shares the SUB articulation: RETRIGGER or LEGATO, portamento OFF, ON or AUTO, time 0–5 s, bend range 0–24 semitones. See [SUB engine](10-sub.md#articulation).

## Banks

<!-- @generate wavetable_banks -->

- Default for both oscillators: W000.
- FM operators can use the SINGLE banks.
- Banks are numbered globally. Program and Project records store the bank number. A bank file is shared by every Project.
- Manage banks in Slate Manager's **Wavetables** tab.

## Wavetable CC shortcuts

<!-- @generate cc wavetable -->

- The bank numbers use a 14-bit CC pair. See [Wavetable bank selection](31-ref-midi.md#wavetable-bank-selection).

## Factory Programs

<!-- @generate factory_engine wavetable -->
