# Sequencing and clock

## Modes

<!-- @generate flow sequencer -->

SEQ → **MODE** selects the note source for the selected timbre. Each timbre has its own mode.

| Mode | Trigger | Output | Incoming MIDI notes |
| --- | --- | --- | --- |
| OFF | none | Direct MIDI note stream | Plays the voice directly |
| LINEAR | CLOCK (default), EUCLIDEAN or NOTE | One authored phrase cell per trigger | Overrides playback root (or appends cells while RECORD is armed; drives steps in NOTE trigger) |
| EUCLIDEAN DIRECT | none | One note per audible pulse at playback root | Overrides playback root |
| ACID | CLOCK (default) or EUCLIDEAN | One native ACID timing event per trigger | Selects ACID root |

- NOTE trigger is not available in ACID.
- An EUCLIDEAN trigger makes the Euclidean rhythm drive the selected LINEAR or ACID generator instead of emitting a second note stream. A driven step sounds only when both the Euclidean pulse `COND` and the LINEAR/ACID step `COND` pass.
- A mode change clears the timbre's held input, library playback and NOTE session. Transport position and cursors are kept.
- For how sequencers, triggers and modulation interact per event: [How sequencer, Euclidean and modulation relate](15-modulation.md#how-sequencer-euclidean-and-modulation-relate).

### Sequencer pages

SEQ always offers MODE, TRANSP and KEY. The other pages depend on the mode.

| Pages | Shown in |
| --- | --- |
| ROOT, CLOCK | LINEAR; also EUCLIDEAN DIRECT |
| RECORD, EDIT, COND, STRUCT, LIBRARY | LINEAR |
| EUCLID, E-STEP, E-LIB | EUCLIDEAN DIRECT, or a Euclidean trigger |
| PLAY, SETUP, RHYTHM, LIBRARY, PITCH, TIME, MODS | ACID |
| CLOCK, EUCLID, E-STEP, E-LIB | ACID with the Euclidean trigger |

<!-- @generate section_pages seq -->

## Transport and clock

| Setting | Values |
| --- | --- |
| Clock source (MIDI RECEIVE **CLK**) | Internal (default), DIN, USB |
| Internal tempo (TRANSP **BPM**) | 20–300 BPM, default 120 |
| Launch (TRANSP **LNCH**) | `NOW`, `WRAP` (default), `BAR` |
| Transport state (TRANSP E4) | STOP, WAIT, PLAY, LOST |

- There is no automatic clock source selection.
- MIDI Clock: 24 pulses per quarter note. One bar is 768 grid ticks. Song Position Pointer is accepted.
- An external clock is lost 1.5 pulse periods after its last pulse. Playback freezes until the clock returns.
- Note input does not depend on the clock source.
- START sets position zero and restarts loop counts. STOP keeps position and cursors. CONTINUE resumes from the held position.

| Launch | A selected Pattern starts |
| --- | --- |
| NOW | At the next eligible sample, re-timing the step grid |
| WRAP | At the wrap of the playing Pattern |
| BAR | At the next bar boundary |

- Selecting a Pattern while stopped adopts it without a note.

### Step division

23 divisions, from 2/1 to 1/96:

| Family | Divisions |
| --- | --- |
| Straight | 2/1, 1/1, 1/2, 1/4, 1/8, 1/16, 1/32, 1/64 |
| Dotted | 3/2, 3/4, 3/8, 3/16, 3/32, 3/64, 3/128, 3/256 |
| Triplet | 2/3, 1/3, 1/6, 1/12, 1/24, 1/48, 1/96 |

## Key

SEQ → **KEY** shapes the pitch of every note source.

| Field | Function |
| --- | --- |
| OCT | Transpose octave |
| SEMI | Transpose semitone |
| KEY | Scale root |
| SCL | Scale |

## LINEAR

A LINEAR phrase holds 0 to 64 cells. Length 0 plays nothing.

| Cell field | Values | Default |
| --- | --- | --- |
| Kind | NOTE, REST, TIE | NOTE |
| Offset | −127 to +127 semitones from the root | 0 |
| Velocity | 1–127 | 100 |
| COND | Step condition | 1:1 |

| Setting | Default |
| --- | --- |
| Division | 1/16 |
| Gate | 50 % (1–100) |
| Latch | OFF |
| Record root | MIDI 60 |
| Playback root | MIDI 60 |

- **Capture:** arm RECORD while stopped. Each Note On on the receive channel appends a NOTE cell. REST and TIE append one cell each. Duration and gaps append nothing. FINISH publishes the phrase and sets the playback root to the record root. CANCEL keeps what was captured. A full phrase accepts no more notes.
- **Root:** the playback root is the authored root unless a MIDI note overrides it. **Latch** keeps the last override after the key is released.
- **NOTE trigger:** each accepted Note On triggers the next cell. The first Note On sets the session root.
- Cell edits publish before the next event. INSERT, DELETE and LOAD publish at the phrase wrap, or at once while stopped.
- REST and TIE cells hide Offset, Velocity and COND. Their values are kept.

## EUCLIDEAN

| Setting | Range | Default |
| --- | --- | --- |
| Steps N | 1–64 | 16 |
| Pulses K | 0–N | 4 |
| Rotation R | 0–N−1 | 0 |
| Density Lock | ON/OFF | ON |
| Source division | 23 divisions | 1/16 |
| Mute (DIRECT) | ON/OFF | OFF |
| Velocity Random | 0–100 % | 0 |
| Step velocity | 1–127 | 100 |
| Step COND | 0–42 | 1:1 |

- Pulse at step `i` when `(i × K) mod N < K`, rotated by R.
- **Density Lock** keeps the pulse ratio when Steps change.
- A pulse whose COND fails is silent. A driven LINEAR or ACID step plays only when both its pulse COND and its own COND pass.
- Velocity Random moves the step velocity toward a random target between 60 and 120.
- A zero-pulse rhythm consumes no ACID event.

## ACID

| Field | Values |
| --- | --- |
| Pitch position | Note C to upper C (0–12), octave −1, 0, +1, +2, Accent, outgoing Slide |
| Timing position | NOTE, REST or TIE, with COND |
| Length | 1–64 timing events, default 16 |
| Meter | 4/4 (default) or 3/4 |
| Grid | Straight 1/16 (default) or triplet 1/8 |
| Root | MIDI 0–127, default 48 |

- A NOTE consumes the next pitch position. REST and TIE consume none.
- Straight events last 48 ticks with a 24-tick gate. Triplet events last 64 ticks with a 40-tick gate. There is no gate setting.
- Note velocity is 100. Accent is a flag, not a velocity.
- An outgoing Slide connects to the next NOTE through any TIEs. A REST breaks it.
- The root is the newest held MIDI key, then the last held key, then the authored root.
- Meter only groups the display. Length shortening keeps hidden positions.
- PITCH and MODS show 64 positions as four 16-position views; TIME and RHYTHM group positions by bar. PITCH, MODS and TIME edit through a draft: commit with PUSH, or discard with MENU/BACK.
- Each timbre holds 16 resident ACID slots. QUEUE freezes the selected slot for the next launch boundary. CANCEL removes the queue. A queue survives STOP, CONTINUE and START.

## Step conditions and loop clock

43 condition codes:

| Codes | Meaning |
| --- | --- |
| 0–35 | A:B: plays on pass A of every B passes, B = 1–8. Code 0 is 1:1 |
| 36–42 | Chance of 10, 25, 33, 50, 67, 75 or 90 % |

- A failed LINEAR or ACID NOTE plays as a REST.
- TOOLS → **Loop** sets the shared loop clock.

| Field | Function |
| --- | --- |
| LEN | `AUTO` or 1–16 bars. AUTO counts each pattern's own passes |
| STRT | Start Loop 1–8 |
| LOOP | Running count 1–840 |

- Both timbres read the same count when LEN is 1–16. Counts wrap at 840.
- A LEN edit applies at the next loop boundary. START restarts the count at Start Loop. PUSH resets all counts to Start Loop.
- LEN and Start Loop are saved with the Project. Running counts are not.
- Row 4 shows `A PASSES` under AUTO, or `BAR bb/nn` for multi-bar loops.

## Pattern library

LINEAR, EUCLIDEAN and ACID Patterns are stored per bank in the Project. Library pages (`SEQ → LIBRARY` for LINEAR and ACID, `SEQ → E-LIB` for EUCLIDEAN) offer LOAD, SAVE, SAVE AS, RENAME, DELETE and WORK.

| Action | Result |
| --- | --- |
| LOAD | Replaces the working Pattern and plays it at the next launch boundary |
| SAVE | Writes the Pattern to its linked slot |
| SAVE AS | Writes to an explicit bank and slot. An occupied slot asks for confirmation |
| RENAME | Edits up to 15 printable characters |
| DELETE | Clears the selected library record only |
| WORK | Returns to the working Pattern at the next launch boundary |

- MIDI Program Receive and Pattern Receive recall Programs and Patterns. See [MIDI messages](31-ref-midi.md#midi-messages).
- Recalling a library Pattern over MIDI does not change the working Patterns.

### Factory pattern banks (`P000`)

The factory Project `P000` ships with two populated pattern banks (`SLATE/PROJ/P000`):

| Bank | ACID | LINEAR | Euclidean |
| --- | --- | --- | --- |
| `B000` | 128 patterns | 128 patterns (bass, riffs/leads, stabs/plucks, drones, kick/percussion, effects) | 16 rhythms |
| `B001` | — | 128 kick and percussion patterns | 16 rhythms |

## Generated MIDI OUT

Any sequenced timbre (`LINEAR`, `EUCLIDEAN DIRECT` or `ACID`) can drive external hardware or a DAW over **DIN MIDI OUT** and **USB MIDI** (`Slate`), alongside Clock and Transport:

| Setting (`TOOLS → Setup → MIDI`) | Function | Default |
| --- | --- | --- |
| `OUT → OUT` | Output channel per timbre (`OFF` or `1–16`) | `OFF` |
| `THRU → DING` / `USBG` | Enable generated MIDI output on DIN / USB | `ON` / `ON` |
| `PORTS → DINT` / `USBT` | Port transmit master (`ALL`, `MIX`, etc.) | `ALL` |
| `FILTERS` (`OUT`) | Permits `notes`, `clock` and `transport` groups | `ON` |

- **Notes:** Emits Note On with step velocity and Note Off (velocity 0) on the timbre's `OUT` channel, shaped by `SEQ → KEY`. On legato or ACID `Slide` to a different pitch, the new Note On is sent before the old Note Off; `TIE` and repeated same-key holds do not retrigger.
- **Clock & Transport:** While running, emits 24 PPQN MIDI **Clock** locked to the active clock source, plus **Start**, **Continue**, **Song Position**, and **Stop** (on stop, clock loss or Panic).
- Changing `OUT` to `OFF` or to another channel, or disabling `DING`/`USBG`, automatically emits Note Off cleanup for any sounding generated notes.
