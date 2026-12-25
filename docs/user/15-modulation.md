# Modulation and interaction

Per-timbre modulation combines three LFOs, envelopes (`FILTER`, `MOD1`, `MOD2`, plus `AMP` on SUB, Acid and Wavetable), a 1–16 step modulation sequencer (`MOD SEQ`), 8 route rows (`ROUTES`), Velocity, Accent and live MIDI expression.

<!-- @generate flow modulation -->

## LFO 1–3

| Page / Field | Values | Default |
| --- | --- | --- |
| `LFO1`–`LFO3` Timebase | `Hz` or `Sync` | `Hz` |
| Rate / Division | `0.01–20 Hz` (`Hz`), or 21 divisions `16/1–1/32` (`Sync`) | `1 Hz` |
| Run mode | `Free`, `Retrigger`, `One-shot` | `Free` |
| Shape | `Sine`, `Triangle`, `Rising Ramp`, `Falling Ramp`, `Square`, `Sample & Hold`, `Smooth Random`, `Curved Rise`, `Curved Fall` | `Sine` |
| `MOD AMT` (`L1AM`–`L3AM`) | `0–100 %` | `100 %` |

- Outputs are bipolar `[-1, +1] × amount`.
- `Sync` divisions match the shared transport clock (including dotted and triplet values). While an external clock has no usable tempo, a `Sync` LFO holds without advancing.
- `Retrigger` and `One-shot` restart at phase 0 and draw fresh random values on triggered notes; `Free` runs continuously. `One-shot` stops at the end of one cycle and holds its endpoint.

## Envelopes

| Envelope | Scope | Role |
| --- | --- | --- |
| `AMP` ADSR | SUB, Acid, Wavetable | Shapes the VCA stage (`MOD` source + audio envelope). FM and Kick keep AMP open and use operator/layer envelopes |
| `FILT ENV` ADSR | Every engine | Modulates Low-pass cutoff via `ENV%` and Accent filter; also a `MOD` source |
| `MOD1`, `MOD2` ADSR | Every engine | Unipolar `[0, 1]` `MOD` sources (`0–16 s` per stage) |

- Attack is linear; Decay and Release ease quadratically toward their endpoints.
- Triggered notes restart Attack; connected notes (Legato, Acid Slide, `TIE`) keep running stages. Gate close / Note Off starts Release.

## Modulation sequencer (`MOD SEQ`)

A 1–16 step bipolar modulation lane per timbre, configured across `MOD SEQ`, `MOD STEP` and `MOD AMT`:

| Control | Location | Values | Default |
| --- | --- | --- | --- |
| `LEN` | `MOD SEQ` E1 | `1–16` steps | `16` |
| `RATE` | `MOD SEQ` E2 | 21 divisions (`16/1–1/32`) | `1/16` |
| `PLAY` | `MOD SEQ` E3 | `Loop`, `Retrigger`, `One-shot` | `Loop` |
| `MOVE` | `MOD SEQ` E4 | `Hold`, `Glide` | `Hold` |
| `STEP` | `MOD STEP` | `-100 % … +100 %` per step `1–16` | `0 %` |
| `SQAM` | `MOD AMT` E4 | `0–100 %` | `100 %` |

- `Loop` locks step position to the shared transport clock; `Retrigger` and `One-shot` count steps from note articulation. `One-shot` holds the final step.
- `Hold` steps immediately at each division boundary; `Glide` interpolates smoothly to the next step across the step interval.

## Modulation routes (`ROUTES`)

Each timbre has 8 route rows (`Source`, `Destination`, signed `Depth` `-100 % … +100 %`).

<!-- @generate mod_sources -->

- Only sources referenced by a nonzero route advance and evaluate (`MOD SEQ` restarts from step 1 and LFOs/MOD ADSRs start from zero when newly activated).
- **Rules:**
  - Envelope sources (`AMP`, `FILTER`, `MOD1`, `MOD2`) cannot target envelope stage parameters (`Attack`, `Decay`, `Sustain`, `Release`).
  - In **FM**, route-depth destinations only appear for routes used by the active algorithm.
  - An unavailable destination on a stored row reads `INVALID ROUTE` and accepts no nonzero depth.
  - Up to 16 distinct destinations compile per timbre; routes are refreshed every second 32-frame block (alternating A and B).
  - Routing to `MORPH` (`morph.amount`) blends up to 16 continuous differences between Program A and Program B (see [MORPH](20-morph-random.md#morph)).

## Velocity, Accent and MIDI expression

| Mechanism | Source | Targets |
| --- | --- | --- |
| Velocity (`VCA%`, `VCF%`, `VCRV`) | Note On `1–127`, shaped by `VCRV` (`-100 % … +100 %`, exponent `0.25–4`) | `VCA%` scales AMP gain (SUB, Wavetable, Kick); `VCF%` shifts cutoff (SUB, Wavetable, FM, Kick); FM operator `VEL` replaces `VCA%`; `VEL` route source |
| Accent (`ALVL`, `AFLT`) | Velocity `101–127` (DIN/USB MIDI, LINEAR, EUCLIDEAN DIRECT) or explicit `Accent` flag (native ACID at nominal velocity 100) | Multiplies AMP by `ALVL` (`0–12 dB`) and adds `AFLT × FILT ENV` to cutoff; on Kick scales Click Level and Punch Shape |
| MIDI sources | Pitch Bend (`BEND`), Channel Pressure (`PRESSURE`), `CC1` (`MODWHEEL`), `CC2` (`BREATH`), `CC11` (`EXPR`), `CC A–D` (Setup → MIDI → `CC SRC`, default `CC16–CC19`) | Bipolar (`BEND`) or unipolar `[0, 1]` route sources adopted at block boundaries |

- If a controller assigned to `CC A–D` is also bound as an engine CC shortcut on the active engine, it edits that engine parameter on that timbre and feeds the modulation source on the other.

## How sequencer, Euclidean and modulation relate

| Event / State | Sequencer & Euclidean | Modulation & Voice |
| --- | --- | --- |
| **Transport clock** (`Internal` / `DIN` / `USB`, 24 PPQN) | Advances `CLOCK`-driven LINEAR/ACID, `EUCLIDEAN DIRECT`, `EUCLIDEAN`-triggered patterns, and the shared Loop Clock (`LEN` `AUTO` or `1–16` bars) | Advances `Sync` LFOs and `Loop`-mode `MOD SEQ`; holds both still when an external clock is absent |
| **Pattern step + `COND` gate** | In `EUCLIDEAN` trigger mode, a step fires only when **both** the Euclidean pulse `COND` and the LINEAR/ACID step `COND` pass; a failed `COND` plays `REST` | Passing `NOTE` acts as a triggered note: starts `AMP`/`FILTER`/`MOD1–2` Attack, restarts `Retrigger`/`One-shot` LFOs and `MOD SEQ`, latches Velocity, Accent and `RND`, and emits Note On/Off to `MIDI OUT` when `OUT` is enabled |
| **Connected notes** (`TIE`, `ACID` outgoing `Slide`, Legato MIDI) | Continues the open gate without retriggering; `ACID` `Slide` glides pitch to the next `NOTE` | Preserves running `AMP`/`FILTER`/`MOD1–2` stages, `Retrigger`/`One-shot` LFOs and `MOD SEQ`; updates pitch/Key tracking and Velocity; `MIDI OUT` sends new Note On then old Note Off on pitch change |
| **Incoming MIDI note** | `OFF`: plays voice directly. `LIN` / `EUC D` / `ACID`: overrides playback root (or drives next cell under `NOTE` trigger, or appends cells when `RECORD` is armed) | Updates `KEY` tracking and triggers envelopes/LFOs when the note starts a voice (`OFF` or `NOTE` trigger); root overrides transpose sequenced pitch through `SEQ → KEY` |
| **Transport `STOP` / `START` / `CONTINUE`** | `START` resets step position and Loop Clock to `Start Loop`; `STOP` holds cursors; `CONTINUE` resumes | `START` resets clock-synced `Sync` LFOs and `Loop` `MOD SEQ` to phase/step 0; `STOP` pauses synced LFOs and `Loop` `MOD SEQ` |
