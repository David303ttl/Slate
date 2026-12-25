# First 10 minutes with the box

This chapter gets you playing, browsing factory content, and building a two-part groove on the hardware before you dive into the reference chapters.

## Faceplate and defaults

If your PreenFM2 R5 carries its original printed legends, use this button map:

| Printed legend | Slate button | Use |
| --- | --- | --- |
| `Eng` | **SOUND** | Oscillators, Utility, Low-pass, Filter |
| `Op` (upper) | **ENV** | AMP, Filter and engine envelopes |
| `Op` (lower) | **MOD** | LFOs, MOD envelopes, Mod Sequence, Routes |
| `Mtx` | **SEQ** | Sequencer mode, transport, key and patterns |
| `Lfo` | **PERF** | Dynamics, Output, Morph, Randomizer, Kick mix/hit |
| `Inst` | **A/B** | Switch between Timbre A and Timbre B |
| `Menu` | **MENU/BACK** | Step back; opens **TOOLS** at the top |
| Click **E1–E4** | **PUSH** | Press any encoder inward to run the row 4 action |

Out of the box (even with no USB key fitted, when Slate runs its built-in `INIT` state):

- **Timbre A** listens on **MIDI channel 1**; **Timbre B** listens on **MIDI channel 2**. Both start on **SUB** (Saw 100 %).
- **Output mode** is **MIX** (both timbres go to both audio outs). **USB Audio** is **OFF** (`MIDI ONLY`).
- There is no front-panel "play note" button. Use an external MIDI keyboard on channel 1/2, or start Slate's built-in sequencer below.
- If you hear nothing, turn up the physical **Volume** knob on the right of the panel (the firmware does not read or override it).

## Five rules for the panel

1. **Row 4 tells you what PUSH does.** Clicking any encoder (**PUSH**) runs the action on row 4 (`PUSH GRAPH`, `PUSH MAP`, `PUSH SOLO`, `PUSH OP2`, `PUSH Load`, `PUSH Overwrite`, etc.).
2. **Section buttons jump or step.** Pressing a *different* section button (**SOUND**, **ENV**, **MOD**, **SEQ**, **PERF**) jumps to the last page you visited in that section on the current timbre. Pressing the *active* section button steps to the next page.
3. **MENU/BACK unwinds 8 steps before TOOLS.** **MENU/BACK** steps back through your last 8 page changes, then opens **TOOLS**. Inside **TOOLS**, press **MENU/BACK** once to return straight to the editor.
4. **Some encoders switch roles or show `--`.** Depending on another setting, the same encoder swaps fields (`LFO` **E2** switches `RATE` ↔ `DIV`; `WT` switches `POS` ↔ `FRM`; `KICK` `TUNE` **E2** follows `NOTE`/`HZ`/`KEYS`; `FM` `OPn` **E2** switches `RAT` ↔ `FREQ`) or shows `--` when inactive.
5. **Naming Programs and banks.** When saving a Program or naming a bank, the naming screen uses **E1** to move the cursor (`^`), **E2** to pick a character, **E3** left/right to delete or insert a space, **E4** to pick a Program category, and **PUSH** to accept.

## Sweep factory Patterns and Programs

You can audition factory sounds and patterns directly on the unit with no MIDI keyboard connected (requires `P000` installed on the USB key).

### 1. Start the internal sequencer

1. Press **A/B** so row 1 shows `A` (Timbre A).
2. Press **SEQ** until **MODE** opens (`1/3`). Turn **E1** (`MODE`) to `ACID` (or `LIN`).
3. Press **SEQ** once to open **TRANSP**. **E1** (`CMD`) defaults to `START`.
4. Turn **E3** (`LNCH`) to `NOW` if you want pattern changes below to switch right away instead of waiting for the current pattern to wrap.
5. **PUSH** any encoder. The pattern starts playing.

### 2. Sweep factory Patterns

1. With `ACID` or `LIN` selected, press **SEQ** until **LIBRARY** opens.
2. **E4** (`BANK`) selects the bank (`000` for ACID; `000` or `001` for LINEAR), and **E1** (`SLOT`) selects slots `001–128`.
3. **E2** (`ACT`) opens on `LOAD`. Turn **E1** to pick a slot and **PUSH** to load and hear it (if `PUSH=OK MENU=CANCEL` appears, **PUSH** again to confirm).

### 3. Sweep factory Programs live

While the sequencer keeps playing:

1. Press **MENU/BACK** until **TOOLS** opens, select **Program** with **E1**, and **PUSH**.
2. Turn **E3** left to **AUDITION** (the heading changes to `PREVIEW`).
3. Turn **E1** (`Bank`, `000–027`) and **E2** (`Slot`, `001–128`), or **E4** to filter by category. Every highlighted Program plays live over your running pattern.
4. **PUSH** to keep a sound you like, or press **MENU/BACK** (or turn **E3**) to restore the previous sound.

Row 4 shows the bank name, such as `FM Bass`, often in place of the `E3:Mode` hint. E3 still changes the mode.

| Program browser | E1 | E2 | E3 | E4 |
| --- | --- | --- | --- | --- |
| LOAD, AUDITION | Bank | Slot | Mode | Category filter |
| SAVE | Bank | Slot | Mode | Name edit |
| BANK NAME | Bank | — | Mode | — |

| Mode | Action |
| --- | --- |
| LOAD | PUSH loads the highlighted Program (`PUSH discard edits` warns before losing edits) |
| AUDITION | Heading reads `PREVIEW`. Plays each highlighted Program. PUSH keeps it; BACK or turning E3 restores the original sound |
| SAVE | PUSH writes the working sound (`PUSH Overwrite` warns on an occupied slot) |
| BANK NAME | PUSH edits the bank's name; PUSH again saves it |

## Quick 2-part groove

Try pairing **Kick** on Timbre A with **Acid** on Timbre B:

1. **Timbre A (Kick):** Open **TOOLS** → **Program**, set **E1** to bank `021` (*Kick Classic*, or bank `000` slots `113–128`), **PUSH** to load. Press **SEQ** (`MODE`), set **E1** to `EUC D` (Euclidean Direct). Press **SEQ** to **EUCLID** (`STEP 16`, `PULS 4` gives four-on-the-floor; turn **E1**/**E2**/**E3** to vary steps, pulses, rotation). Or set `MODE` to `LIN` and load a drum pattern from **LIBRARY** bank `001`.
2. **Timbre B (Acid):** Press **A/B** to switch to `B`. Open **TOOLS** → **Program**, load an Acid Program from bank `027`. Press **SEQ** (`MODE`), set **E1** to `ACID`, then load an ACID pattern from **LIBRARY** bank `000`.
3. **Play and sculpt:** Press **SEQ** to **TRANSP** and **PUSH** (`START`). Press **A/B** to jump between A and B, and hold **PERF** + press **SOUND** to jump straight to **Low-pass** (`CUT` and `RES`).
4. **Stop:** Open **SEQ** → **TRANSP**, turn **E1** to `STOP` and **PUSH**.

## Common first-session surprises

- **MIDI keyboard stops triggering notes:** When `SEQ → MODE` is `LIN`, `EUC D` or `ACID`, incoming MIDI notes transpose/set the pattern root instead of playing directly. Set `SEQ → MODE` back to `OFF` for normal keyboard play.
- **Setup changes disappear after reboot:** Edits under `TOOLS → Setup` apply immediately in RAM (`*` in the heading), but reset on power-off unless you run **Save Config** (or confirm `SAVE CONFIG?` when leaving Setup).
- **USB MIDI disconnects when enabling USB Audio:** `Setup → USB Audio` defaults to `OFF`. Switching it `ON` briefly re-enumerates USB (`USB MIDI DROPS > ON`), so reselect the MIDI port in your DAW or Slate Editor afterward.
- **Working edits stay in RAM:** Tweaks to Programs and patterns are lost on power-off until saved (`TOOLS → Program` → `SAVE`, `SEQ → LIBRARY` → `SAVE`, or `TOOLS → Projects` → `SAVE`).

Continue with [Panel](04-panel.md#panel) for all panel controls and Setup pages, [Signal chain](05-signal-chain.md#signal-chain) for filters and Drive, [Sequencing and clock](06-sequencing.md#sequencing-and-clock) for recording, conditions and MIDI sync, and [Modulation](15-modulation.md#modulation-and-interaction) for LFOs, MOD SEQ, routes and velocity/accent.
