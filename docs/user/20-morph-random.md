# PERF MORPH and RANDOM

## MORPH

Each timbre holds two sounds: **A**, the sound you edit, and **B**, a Program loaded as the morph target. The **MRPH** amount `m` blends from A (0 %) to B (100 %).

| MORPH page | Control |
| --- | --- |
| E1 MRPH | Morph amount, 0–100 % |
| E2 LOAD | Opens the B browser. Shows `S` and the slot of the loaded B, or `OFF` |
| E3 CLR B | Turn to arm. PUSH confirms. Row 4 shows `PUSH:CLEAR B` |
| Row 4 | `B:<name>` when active, `E2:LOAD B` when empty, `BUSY`, `ENGINE MISMATCH`, `B MISSING` |

### Load B

1. Open PERF → MORPH. Turn E2.
2. The browser opens with the heading `MORPH B`. It lists Programs of the timbre's engine. Turn E3 to switch between the same engine (`E3:SAME`) and all engines (`E3:ALL`). Turn E4 to filter by category.
3. Select the Program. Press PUSH. A Program of another engine shows `MISMATCH PUSH Load B`.

- In Slate Editor, **As B** on a Library row loads the Program as B.

### Rules

| Rule | Behavior |
| --- | --- |
| Same engine | Morph runs only when B uses the same engine as A. With another engine, B stays loaded, morph is suspended and row 4 shows `ENGINE MISMATCH`. The sound stays A |
| Missing B | `B MISSING` on row 4. B is cleared without failing a Project load |
| Edits | With amount 0, edits apply to A. With amount above 0, edits apply to A and the blend restages |
| Audition | Bypasses morph. B's bank pairs are released and restored when Audition ends |
| Saving | A Program save while morphing stores the blend at the authored amount, without MORPH modulation. A, B, the amount and A's address are unchanged. Overwriting an occupied slot, including A's or B's, asks for confirmation |
| Dirty state | Changing the amount, `LOAD B` or `CLEAR B` marks the Project dirty. Program A is unchanged |
| Project | A and the amount are saved with the Project. B is restored from its saved bank and slot on Project load |

### How parameters blend

| Law | Parameters | Result |
| --- | --- | --- |
| Linear | Continuous values, including values on editor scales | Interpolated between A and B. `m = 0` is A, `m = 1` is B |
| Snap | Choices, switches, banks and waveforms | Switches at `m` = 0.51 rising and 0.49 falling |

- Utility Base and Width are constrained after blending so the window stays valid.
- Wavetable and FM banks may differ between A and B. Crossing the snap point swaps the banks without USB access.

### Modulation under morph

Routes match by (source, destination) regardless of row.

| Unique routes in A and B | Blend |
| --- | --- |
| 8 or fewer | All routes stay active. A-only routes scale by `1 − m`. B-only routes scale by `m`. Matched routes interpolate |
| More than 8 | Matched routes interpolate. A-only routes fade to 0 at `m` = 0.5. B-only routes fade in from 0 over `m` = 0.5 to 1 |

- A's own MORPH route rows stay at full depth at every `m`. B's are stored and ignored.

### Modulating the amount

- **Route:** destination `MORPH` (`morph.amount`) on a MOD route. The effective amount is `m = clamp(authored + clamp(Σ source × depth, −1, 1), 0, 1)`.
- **MIDI:** CC 106 and NRPN set the authored amount. See [MIDI CC](31-ref-midi.md#midi-cc).
- The authored amount stays the stored, displayed and readback value.
- Targets: continuous parameters that differ between A and B and that are modulation destinations of the engine. LFO rate, LFO amount, sequence amount, the morph amount itself and snap parameters are excluded.
- Up to 16 targets blend under modulation, ordered by the difference between A and B. Targets beyond 16 follow the authored amount.
- The blend restages at most every 10 ms, in steps of 1/1024.

## RANDOM

The Program randomizer replaces a timbre's sound with a randomized variation. Settings are per timbre and are not saved.

| Page | E1 | E2 | E3 | E4 |
| --- | --- | --- | --- | --- |
| RANDOM | MODE: MUT, FULL, UNDO | AMT 0–100 % (`--` outside MUT) | | PERF ON/OFF |
| RND GRP | OSC ON/OFF | FILT ON/OFF | ENV ON/OFF | MOD ON/OFF |

- Defaults: MUT, 25 %, OSC, FILT, ENV and MOD ON, PERF OFF.
- **PUSH** rolls. In UNDO, PUSH restores.

| Group | Fields |
| --- | --- |
| OSC | Engine sound pages |
| FILT | UTILITY, Low-pass, FILTER, Kick BODY HP |
| ENV | Envelope pages |
| MOD | Modulation pages |
| PERF | Performance pages (only when PERF is ON) |

### Modes

| Mode | Numeric field | Choice or switch |
| --- | --- | --- |
| MUT | Moves from the base value by a random offset within ±AMT of the field's range, limited to the field's randomize range and always including the base value | Redrawn with probability AMT |
| FULL | Uniform within the field's randomize range | Uniform choice |
| UNDO | Restores the base sound | |

- The **base sound** is the sound before the first roll. Every roll varies the base, so rolls never accumulate. If the timbre changed since the last roll, the working sound becomes the new base.
- Fields excluded from randomization stay unchanged. Bank numbers keep their source references.

### Safety constraints

- The loudest audible level is raised to a floor of 0.2 (normalized) when a roll would leave it lower.
- Illegal route rows, and rows that target MORPH, are cleared. FULL keeps up to 3 rolled route rows.
- The Utility pair is constrained to a valid window.
- Never written: Morph B, its address, the Morph amount and the Program name.
- A roll runs in steps across several service slices. It is abandoned if the timbre changes before the sound is staged.
- The same base, settings and roll count give identical values.

### Status

| Row 4 | Meaning |
| --- | --- |
| `PUSH:ROLL` | Ready |
| `PUSH:ROLL  UNDO:E1` | Ready. A roll exists to undo |
| `ROLLING` | A roll is running |
| `PUSH:UNDO` | UNDO mode selected |
| `BUSY` | Another job is running |

- `!` appears in the heading when the editor is busy, a preset job, save or audition runs, the sound has an unpublished edit, Morph is staging or a roll is running.

### RANDOM with MORPH

- A roll on a morphing timbre rolls A. The blend restages. B is never changed, so a B loaded from the original Program stays available for blending.
