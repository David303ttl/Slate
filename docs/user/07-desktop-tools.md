# Desktop tools

| Tool | Type | Function |
| --- | --- | --- |
| Slate Manager | Standalone application | Firmware and bootloader update, Project and Program libraries on the key, wavetable banks |
| Slate Capture | VST3 instrument | Records Slate's USB Audio inside a DAW |
| Slate Editor | VST3 instrument | Edits Slate from a DAW over USB, with DAW automation |

- Windows x64 is verified on hardware and in a live DAW; Linux (`x86_64`/`aarch64`) builds and host tests have run in Docker only and are not yet verified with bare-metal `usbfs`, ALSA, X11/OpenGL or a live DAW.
- Slate Capture and Slate Editor appear under vendor `David303ttl`. Place the `.vst3` bundles where the DAW scans for VST3 plug-ins, then rescan.

## Slate Manager

| Tab | Function |
| --- | --- |
| Projects | The 128 Project folders `P000`–`P127`: New, Duplicate, swap, renumber, delete |
| Library | Edit one Project's Program, ACID, LINEAR and EUCLID banks and its `PROJECT.SLT` |
| Wavetables | Banks `W000`–`W255` in `SLATE/WAVES` |
| Firmware | Application update ([Install or update firmware](02-setup.md#install-or-update-firmware)) |
| Bootloader | Bootloader replacement. Service only |

- The Library tab opens at launch. Projects, Library and Wavetables share one `SLATE` folder: select the key root and the Manager resolves its `SLATE` folder. The last folder is remembered in `%LOCALAPPDATA%\Slate Manager\folder.txt` (`~/Slate Manager/folder.txt` on Linux). Firmware works without a folder.
- Double-click a Project, or press Enter, to open it in the Library.
- Folder changes are blocked while a job runs. Replacing unsaved Library edits asks for confirmation.
- The status bar shows the latest message. **Show log** expands the log.

### Projects

- New creates an INIT Project. Duplicate and renumber refuse an existing target. A duplicate appears only after the whole folder is copied. Delete asks for confirmation.
- These operations do not touch the shared wavetable banks.

### Library

| Item | Function |
| --- | --- |
| Slots | Move with shift, swap, copy, clear, rename |
| Export / import | One slot as an `.sltr` record |
| Preview | Read-only summary of the selected slot. **Used only** hides empty slots |
| Copy to key | Copies a Program to a slot on another key, with the wavetable banks it uses |
| Rename bank | Names the selected bank; the panel shows the name |

- A rejected file is never modified: wrong size, bad header, wrong kind, CRC mismatch or an invalid name.
- Save replaces the file only if its bytes still equal the bytes that were opened.
- Program previews show the engine, filter type, oscillator or operator settings, the banks and frames it uses, and the stored AMP, FILTER and MOD envelopes.
- Pattern previews: ACID shows length, meter, grid, notes, Accent and Slide. LINEAR shows length, semitone offsets and velocity. EUCLIDEAN shows the rotated pulses, steps, pulses, rotation, division and Density Lock.
- Program copies keep their bank numbers. An occupied destination asks before it is overwritten.

### Wavetables

| Property | Value |
| --- | --- |
| Files | `SLATE/WAVES/W000.BIN`–`W255.BIN`. Gaps are allowed |
| MORPH bank | 16 frames of 128 samples |
| SINGLE bank | 1–32 independent frames of 256 samples |
| Name | 1–16 characters |
| Import | WAV files or a validated BIN |
| Preview | 200 Hz at 48 kHz |

1. Import audio. Several WAV files load in filename order, one cycle each. A single WAV needs a whole cycle length or an exact frame length.
2. Choose MORPH or SINGLE. FM operators use SINGLE banks only.
3. Choose **Save as new** (vacant consecutive numbers) or **Replace** (only the selected number).
4. Review the affected Projects and Programs, then write.

- Channels are averaged to mono. Silent or DC-only frames, and frames that lose more than half their power at the bank cutoff, are flagged.
- Frames can be renamed, reordered or removed in a SINGLE bank.
- A bank number is global: it is shared by every Project. Replacing a bank changes every Program that references it.
- Power loss during a multi-file edit can leave a partial result.

## Slate Capture

| Item | Value |
| --- | --- |
| Capture | Slate USB Audio, 48 kHz stereo |
| Output | Two mono buses |
| Instances | One active instance per DAW session |
| Display | Connection status, peaks, output gain, buffer errors |

| Slate mode | Output A / left | Output B / right |
| --- | --- | --- |
| MIX | A + B | A + B |
| SPLIT | Timbre A | Timbre B |

1. Enable **USB Audio** in Slate (Setup → USB Audio → ON, PUSH). Save Config to keep it.
2. Set the DAW audio device to 48 kHz.
3. Add one **Slate Capture** instance. Keep the track in real-time processing.
4. For separate timbres, select **SPLIT** on Slate and enable both output buses. Route each mono bus to its own track.
5. Route MIDI to Slate separately. The plug-in's MIDI input does not reach Slate.

- Slate applies Output mode, Timbre Level, Mute and Master gain before sending USB Audio.
- Capture is silent while disconnected, at an unsupported sample rate, while buffering and during offline rendering. It reconnects when the endpoint returns.
- Record in real time. Live USB audio is not available to offline rendering.
- Read-only parameters report buffer errors, queue and input latency, the largest input burst and capture age.

## Slate Editor

Slate Editor talks to Slate over USB cable 1 (`Slate Control`). Several instances share one device session. It opens only Slate ports and releases them when the last instance is removed.

| Tab | Content |
| --- | --- |
| Timbre A, Timbre B | Sound, Envelopes, Modulation and Performance cards in panel order, plus parameter filter and Morph B status |
| Sequencer | Timbre A/B selector, Sequencer cards, LINEAR capture, ACID working slots and launch |
| Library | Projects, Programs and Patterns of the key |
| System & MIDI | USB Audio, MIDI, System (`GENERAL`) and Tools (`LOOP`) cards |

| Header control | Function |
| --- | --- |
| Start, Stop, Continue | Transport |
| Sync From Slate | Reads every parameter from the device |
| Restore DAW State | Applies the Programs and automation saved in the DAW project |
| PANIC | Releases all notes |
| Save Config | Writes System Config. `*` marks unsaved settings |
| Maintenance | Opens the Maintenance request |
| Keep A / Cancel A, Keep B / Cancel B | Shown during editor audition to keep or restore the sound |

- Every automatable parameter has a DAW automation lane, grouped by Global, Timbre A and Timbre B, then by panel section. Lane names are the panel's names.
- With a window open, the editor follows changes made on Slate.
- Opening a DAW project never changes Slate. **Restore DAW State** is the only way saved state is applied.
- Automation continues across Program changes and engine switches.
- Library rows: Audition, Load, As B (loads the Program into Morph B). Audition restores the original sound on cancel or on loss of the session.
- A confirmation window appears for discarding a sound or Project, overwriting a slot, entering Maintenance or discarding a capture. It sends your choice to Slate.
- A version banner blocks edits when the editor's catalog does not match the device.
- The window opens at 1040 × 720 and resizes down to 480 × 360.
- Connect sequence: identify, renew session, read live status, read assets, read all parameters.

## Keyboard and mouse

- Slate Manager and Slate Editor define no keyboard shortcuts. In Slate Manager, Enter or a double-click opens the selected Project.
