# Panel

![Panel controls](figures/panel.svg)

| Control | Function |
| --- | --- |
| Display | 20 × 4 characters |
| E1–E4 | Edit the four fields shown on the page |
| SOUND | Engine sound pages, UTILITY, Low-pass and FILTER pages, USB bank selection |
| ENV | AMP, FILT ENV and engine envelope pages |
| MOD | LFO1–3, MOD AMT, MOD1, MOD2, MOD SEQ, MOD STEP and ROUTES pages |
| SEQ | Sequencer mode, transport, key, and mode-specific pattern pages |
| PERF | DYNAMICS, OUTPUT, MORPH, RANDOM, RND GRP. Kick adds KICK MIX and KICK HIT |
| A/B | Selects the timbre you edit |
| MENU/BACK | Goes back through the last 8 page changes. With no earlier page it opens TOOLS |
| PUSH | Press any encoder. Runs the displayed action: confirm, apply, graph view, map view, solo |

- Each section button steps through that section's pages for the selected engine.
- Each timbre remembers its last page in every section.
- Page order, labels and field bindings are listed per engine in [Panel pages](30-ref-panel.md#panel-pages).

## Read a page

| Row | Content |
| --- | --- |
| 1 | Timbre, engine, page label, and `page/count` at the right |
| 2 | Labels of E1–E4 |
| 3 | Values of E1–E4 |
| 4 | Blank, or page status |

```text
A SUB MIX        1/6
 SAW PULS  SUB NOIS
100% 100% 100% 100%
```

- `!` in column 15 of row 1 marks a rejected edit. The page keeps its values.
- `--` marks a value that is unavailable.
- Frequencies from 1 kHz up use the suffix `K`: the filter cutoff maximum reads `18.9K`.
- Envelope times use the suffix `m` for milliseconds.
- Row 4 shows `BYPASS` on UTILITY when the Utility window is bypassed.

### Encoder speed

| Time between detents | Steps per detent |
| --- | --- |
| 120 ms or longer | 1 |
| 20 ms or shorter | Maximum for the field |
| Between | Rises with speed |

- Choices, bank numbers and cursors do not accelerate. Fields with fewer than 48 positions keep single steps.

### Graph view

- PUSH on AMP ADSR, FILT ENV, MOD1, MOD2 and the Kick BODY EG, PUNCH EG and SWEEP pages shows the curve. The encoders stay live and the line follows each edit.

## Shortcuts

| Gesture | Result |
| --- | --- |
| Hold PERF, press SOUND | Opens the engine's Low-pass page. Press SOUND again for FILTER |
| Hold PERF, press ENV | Opens FILT ENV |
| Press PERF alone | Opens PERF when the button is released |
| MENU/BACK | Previous page; TOOLS when no history remains |
| MENU/BACK held at power-on | Maintenance menu |
| PUSH on an FM ALGO page | Toggles the algorithm map view |
| PUSH on an FM operator page | Switches to the next operator. Row 4 shows `PUSH OPn` with its number |
| PUSH on KICK MIX | Cycles layer solo: Off, Body, Punch, Click |

## TOOLS menu

| Entry | Function |
| --- | --- |
| Panic | Releases the notes and pedals of both timbres |
| Recovery | Opens the Maintenance request after a confirmation |
| Status | Shows `NOW` and `WORST` audio load against the block deadline, with `OVR` when a counter is exceeded |
| Program | Program browser: LOAD, SAVE, AUDITION, BANK NAME |
| Projects | Loads or saves a Project |
| Loop | Loop length and counters |
| Setup | System Config |

## Change engine

1. Press PERF. Open **OUTPUT**.
2. Turn E4 (ENG) to the engine.
3. Press PUSH. The panel shows `BUSY` while the engine switches.

- `PUSH discard edits` appears when the switch would discard an edited sound.
- A failed switch keeps the active engine and shows `!`.
- FM and Wavetable are single-instance engines. A timbre cannot select FM or Wavetable while the other timbre runs FM or Wavetable. SUB and Acid pair with every engine. Kick pairs with every engine, including Kick.

| Engine | Source |
| --- | --- |
| SUB | Saw, width-controlled pulse, divided sub, noise |
| Acid | Saw/square shaper, Diode18 low-pass, Slide, Accent |
| Wavetable | Two wavetable oscillators with through-zero FM and ring mix, plus a SUB oscillator |
| FM | Four operators, 34 algorithms |
| Kick | Body, Punch and Click layers |

## Edit a sound

1. Press A/B to select the timbre.
2. Press SOUND, ENV, MOD or PERF. Press again to step through the pages.
3. Turn E1–E4.

- Every timbre has the same filter pages, 3 LFOs, a FILTER envelope, 2 MOD envelopes, a 1–16 step modulation sequence and 8 route rows.
- Edits stay in working memory until saved. A Program recall that would discard edits asks for `PUSH discard edits`.

### Modulation routes

Each route row holds a source, a destination and a signed depth from −1 to 1. A route with source NONE or depth 0 does nothing.

<!-- @generate mod_sources -->

- Envelope sources cannot target envelope destinations.
- FM route depths are offered only for routes that the selected algorithm uses.
- A stored route whose destination does not apply shows `INVALID ROUTE` and accepts no nonzero depth.
- Destinations are the engine's modulation-enabled fields, plus Timbre Level, cutoff, resonance, LFO rate and amount, and Morph amount. The MIDI controllers CC A–D are assignable in Setup → MIDI → CC SRC.
- Each timbre refreshes its complete modulation program every second 32-frame audio block.
- Full LFO, envelope, MOD SEQ, velocity, accent and sequencer interaction details: [Modulation and interaction](15-modulation.md#modulation-and-interaction).

### LFOs

| Setting | Values |
| --- | --- |
| Timebase | Hz or Sync |
| Rate | 0.01–20 Hz, default 1 Hz |
| Sync division | 21 choices (straight 16/1–1/32, dotted including 3/64, triplet to 1/24) |
| Run mode | Free, Retrigger, One-shot |
| Shapes | Sine, Triangle, Rising Ramp, Falling Ramp, Square, Sample & Hold, Smooth Random, Curved Rise, Curved Fall |
| Amount | 0–1, default 1 |

- A Sync LFO does not advance while the selected clock has no usable tempo.

### Envelopes

- AMP ADSR: SUB, Acid and Wavetable. FM and Kick have no AMP envelope; they use operator or layer envelopes.
- FILTER ADSR: every engine.
- MOD1 and MOD2: every engine, as unipolar modulation sources.
- Times 0–16 s (Kick layers have their own ranges).

## Save and load

| Action | Path |
| --- | --- |
| Save a Program | TOOLS → Program, E3 right to SAVE. E1 bank, E2 slot, E4 name. PUSH. `PUSH Overwrite` for an occupied slot |
| Load a Program | TOOLS → Program (opens in LOAD). E1 bank, E2 slot. PUSH |
| Audition | TOOLS → Program, E3 left to AUDITION. The heading reads `PREVIEW` |
| Name a bank | TOOLS → Program, E3 right past SAVE to BANK NAME. E1 bank. PUSH, edit, PUSH |
| Save or load a Project | TOOLS → Projects |
| Save System Config | TOOLS → Setup → Save Config |

- Program names are up to 20 printable ASCII characters. Categories are stored with the Program.
- Replacing a Program with a different engine shows both engines in the heading.
- Save and recall report `BUSY`, a failure or completion.

<!-- @generate categories -->

## Setup

TOOLS → **Setup** lists General, USB Audio, MIDI and Save Config. Turn E1 to select a section and press PUSH. BACK returns to the list. Every Setup field is a System Config setting. Edits apply at once and stay unsaved until **Save Config**.

- `*` in column 20 of a Setup heading (`GENERAL*` on General) marks unsaved settings. The list reads `Unsaved changes` or `Saved`.
- Leaving Setup with unsaved settings shows `SAVE CONFIG?`. PUSH saves. BACK keeps the working values without saving.
- An existing Config record needs `PUSH Overwrite`.

| Section | Fields |
| --- | --- |
| General | E2 START (startup Project or INIT), E3 SAVR (screensaver), E4 MODE (output MIX or SPLIT) |
| USB Audio | E1 OFF/ON. PUSH applies. ON shows `48K 16BIT STEREO`, OFF shows `MIDI ONLY` |
| MIDI | RECEIVE → PORTS → FILTERS → THRU → CC SRC → OUT (PUSH advances) |

| MIDI page | E1 | E2 | E3 | E4 |
| --- | --- | --- | --- | --- |
| RECEIVE | CHAN (receive channel of the A/B target) | CLK (clock source) | PC (Program Receive, default ON) | PAT (Pattern Receive, default OFF) |
| PORTS | DINR | DINT | USBR | USBT |
| FILTERS | Direction | ALL or one group | ON/OFF | |
| THRU | DIN output source | USB output source | DING (DIN generated, default ON) | USBG (USB generated, default ON) |
| CC SRC | CC A (default CC16) | CC B (CC17) | CC C (CC18) | CC D (CC19) |
| OUT | OUT (Out channel of the selected timbre, OFF or 1–16, default OFF) | | | |

- PORTS values: `OFF`, `ALL`, `MIX`, `NONE`.
- Screensaver: OFF, 1, 2, 5 or 10 minutes (default 2). The first press or detent wakes the display and is consumed. Audio, MIDI and sequencing continue.
- Output **MIX** sums A and B to both channels. **SPLIT** sends A left and B right, on the analog output and on USB Audio.
- Output mode is stored in System Config. Master output gain starts at 0 dB every power-on.

## Timbre output

| Control | Page | Range |
| --- | --- | --- |
| Timbre Level (LEVL) | PERF OUTPUT E1 | −60 to +12 dB, default 0 dB (Kick 5.5 dB) |
| Mute (MUTE) | PERF OUTPUT E2 | OFF/ON. A muted timbre keeps running |
| Master Output Gain | USB public SysEx, Slate Editor | −60 to 0 dB, volatile |
| Volume knob | Hardware | Analog attenuation after the DAC |

- Two loud timbres summed in MIX can clip at Output Safety. Lower Timbre Level or Master gain.
