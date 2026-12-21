# Factory Programs

P000 holds 28 Program banks (B000–B027) of 128 Programs each, 3,584 in total. Each Program has a slot (001–128), a category (`categories.json`), a name and a reference key (MIDI note, `key` in the source).

## Contract

- Authored in [`definitions/presets/`](../../../../definitions/presets/official_banks.json): `official_banks.json` and the per-bank sources it lists. Slot names and settings live only there.
- B000 is the mixed-engine starter. Every other bank holds one engine and one role.
- Each catalog `title` is the bank's [name on the key](preset-state-and-recovery.md#bank-names).
- Every bank passes level, register stress and spectral spacing (0.21) within the bank and against the other banks of the same engine. Program names are unique across the library.
- `generate-banks` writes them to [`banks/SLATE/PROJ/P000`](../../../../banks/SLATE/PROJ/P000). `verify-assets` rejects stale output ([tools guide](../../../../tools/README.md#factory-project-p000)).
- Project layout, patterns and portability: [factory project](preset-state-and-recovery.md#factory-project). Kick B000 slots: [Kick factory programs](../engines/kick-engine.md#factory-programs). Wave banks: [factory library](../engines/wavetable-engine.md#factory-library).

## Banks

| Bank | Name | Source | Category counts | Shared banks |
| --- | --- | --- | --- | --- |
| B000 | Starter | [programs.json](../../../../definitions/presets/programs.json): SUB 28, Acid 28, Wavetable 28, FM 28, Kick 16 | ACID 26, BASS 21, LEAD 21, PAD 15, KICK 13, PLUK 12, KEYS 10, VOX 3, DRON 2, SEQ 2, BELL 1, FX 1, PERC 1 | W000–W005, W010, W011, W016, W020–W022, W024–W027, W029 |
| B001 | FM Bass | [fm_bass.json](../../../../definitions/presets/fm_bass.json) | BASS 117, ACID 11 | none |
| B002 | FM Lead | [fm_lead.json](../../../../definitions/presets/fm_lead.json) | LEAD 128 | none |
| B003 | FM Keys | [fm_keys.json](../../../../definitions/presets/fm_keys.json) | KEYS 128 | none |
| B004 | FM Bells | [fm_bells.json](../../../../definitions/presets/fm_bells.json) | BELL 128 | none |
| B005 | FM Pluck & Strings | [fm_pluck_strings.json](../../../../definitions/presets/fm_pluck_strings.json) | PLUK 82, STRG 46 | none |
| B006 | FM Brass & Voice | [fm_brass_voice.json](../../../../definitions/presets/fm_brass_voice.json) | BRAS 53, VOX 42, LEAD 32, KEYS 1 | none |
| B007 | FM Pads | [fm_pads.json](../../../../definitions/presets/fm_pads.json) | PAD 128 | W021–W023, W025, W026, W028 |
| B008 | FM Drones | [fm_drones.json](../../../../definitions/presets/fm_drones.json) | DRON 128 | W021, W022, W024–W028 |
| B009 | FM Textures | [fm_textures.json](../../../../definitions/presets/fm_textures.json) | TEXT 114, SEQ 14 | W021, W022, W024–W028 |
| B010 | FM Effects | [fm_fx.json](../../../../definitions/presets/fm_fx.json) | FX 128 | none |
| B011 | FM Drums | [fm_drums.json](../../../../definitions/presets/fm_drums.json) | PERC 63, SNAR 33, HATS 17, KICK 15 | none |
| B012 | WT Bass | [wt_bass.json](../../../../definitions/presets/wt_bass.json) | BASS 128 | W000–W010, W014, W019, W021, W022, W026, W028, W029 |
| B013 | WT Lead | [wt_lead.json](../../../../definitions/presets/wt_lead.json) | LEAD 128 | W000, W003–W008, W013–W019, W021–W028 |
| B014 | WT Keys & Bells | [wt_keys_bells.json](../../../../definitions/presets/wt_keys_bells.json) | KEYS 80, BELL 48 | W000, W003, W008–W010, W016, W017, W019, W021–W023, W025–W027 |
| B015 | WT Pluck & Sequence | [wt_pluck_seq.json](../../../../definitions/presets/wt_pluck_seq.json) | PLUK 73, SEQ 55 | W000, W003–W008, W010, W014–W020, W022, W023, W025, W026, W028 |
| B016 | WT Pads | [wt_pads.json](../../../../definitions/presets/wt_pads.json) | PAD 128 | W000–W008, W011–W023, W025–W027, W029 |
| B017 | WT Strings & Voice | [wt_strings_voice.json](../../../../definitions/presets/wt_strings_voice.json) | STRG 43, VOX 42, BRAS 26, LEAD 17 | W000, W002, W003, W008, W011–W015, W020, W022–W025 |
| B018 | WT Drones | [wt_drones.json](../../../../definitions/presets/wt_drones.json) | DRON 128 | W000–W029 |
| B019 | WT Textures | [wt_textures.json](../../../../definitions/presets/wt_textures.json) | TEXT 128 | W001–W028 |
| B020 | WT FX & Percussion | [wt_fx_perc.json](../../../../definitions/presets/wt_fx_perc.json) | FX 90, PERC 38 | W000, W003–W006, W014, W016, W017, W019–W021, W026, W028 |
| B021 | Kick Classic | [kick_classic.json](../../../../definitions/presets/kick_classic.json) | KICK 128 | none |
| B022 | Kick Hard | [kick_hard.json](../../../../definitions/presets/kick_hard.json) | KICK 128 | none |
| B023 | Kick Motion | [kick_motion.json](../../../../definitions/presets/kick_motion.json) | KICK 91, SEQ 31, PERC 4, FX 2 | none |
| B024 | Kick Tuned & Perc | [kick_tuned_perc.json](../../../../definitions/presets/kick_tuned_perc.json) | PERC 74, BASS 29, KICK 13, FX 12 | none |
| B025 | SUB Bass & Lead | [sub_bass_lead.json](../../../../definitions/presets/sub_bass_lead.json) | BASS 77, LEAD 51 | none |
| B026 | SUB Keys & Pads | [sub_keys_pads.json](../../../../definitions/presets/sub_keys_pads.json) | KEYS 38, PLUK 23, PAD 22, BRAS 15, SEQ 15, FX 15 | none |
| B027 | Acid | [acid.json](../../../../definitions/presets/acid.json) | ACID 103, SEQ 25 | none |
