# Slate VST3 Editor Specification

Host-only Windows x64 and Linux VST3 editor plug-in (`distr/Slate Editor.vst3`) consuming the [public MIDI editor backend](../control/midi-control-and-sysex-protocol.md#command-table-and-exact-byte-layouts) over USB `cable 1` (`Slate Control`).

## Host integration

| Area | Implementation | Notes |
| --- | --- | --- |
| UI toolkit | **Dear ImGui `v1.91.9b`** (Direct3D 11 on Windows; X11 + OpenGL 3/GLX on Linux) | Pinned commits in [`toolchain.lock.json`](../../../../tools/environment/toolchain.lock.json): ImGui `f5befd2d29e66809cd1110a152e375a7f1981f06` (MIT), Steinberg VST3 SDK `3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96`. One `ImGuiContext*` per `IPlugView` window. MSVC x64 static CRT (`/MT`) on Windows; GCC/Ninja with `X11` and `OpenGL` on Linux. |
| Host MIDI backend | **WinMM** (`winmm.lib`) / **ALSA rawmidi** (`libasound`) | SysEx RX/TX (`midi_transport.cpp`). Discovers `cable 1` through `identify` (`cable1` feature flag), preferring the secondary Slate MIDI pair (`MIDIIN2 (Slate)` / `MIDIOUT2 (Slate)` on Windows, subdevice 1 on Linux). |
| DAW automation | Generated `IParameterChanges` lanes and `IUnitInfo` units from `automation` in [`editor_catalog.json`](../../../../firmware/generated/midi/editor_catalog.json). One lane per automatable scalar and target, in panel order. A field with several engines has its own lane. Units: Global, then Timbre A and B, each split by panel section. Lane titles are the unit path plus the schema label. |

- Engine switches update engine slots (`kCanAutomate` or `kIsReadOnly`) and call `IComponentHandler::restartComponent(kParamTitlesChanged)` (`plugin.cpp`).
- Indexed step cells and the engine selector have no lane.
- `CatalogParameter` metadata: `stepCount`, short `units`, `toString` and `fromString`.

## Architecture and thread safety

- **Connection owner (`ConnectionOwner`, `connection_owner.h`):** one shared in-process owner holds the host `cable 1` MIDI connection and one worker thread. Any number of open `Slate Editor.vst3` instances share the device session (`session_generation`). Transactions are stop-and-wait with increasing IDs. A mutation answered `sequence` renews the session and is resent once (`mutate`).
- **Port ownership:** only ports named after Slate are opened (`slate_endpoints`, `midi_transport.cpp`); `cable 0` is used only when no `cable 1` port is listed. The first `register_client` starts the worker. The last `unregister_client` stops it and closes the port.
- **Audio thread (`process()`):** registered as a VST3 Instrument (`PlugType::kInstrumentSynth`) under vendor `David303ttl` (as in [Slate Capture](../../../../tools/slate_capture/plugin.cpp)). One MIDI `Event In` bus and one `Stereo Out` bus. No MIDI I/O, no locks and no heap allocation in `process()`. Automation events go into a fixed 256-entry lock-free SPSC ring (`SpscRing<AutomationEvent, 256>`) consumed by the worker thread. UI-thread host edits coalesce into the same automation map while transport is stopped.
- **Fingerprint gate:** the embedded `editor_catalog.json` (`firmware/generated/midi/editor_catalog.json`) must match its 32-byte SHA-256 (`CatalogModel::load_json`). The device's `identify` reply must also match. A mismatch shows a version banner and blocks mutations.
- **Connect sequence:** `identify` → `session_renew` → `live_status` → `asset_list` → full parameter sync.
- **Device following:** with a view open, `live_status`, then `parameter_read` over the non-indexed Global, Device and active-engine scalars (`refresh_step`); cycles start at least 20 ms apart. Without a view, `live_status` every 50 ms.
- **Edit priority:** at most one refresh request between UI commands. Consecutive queued writes to one parameter, or auditions on one timbre, coalesce to the latest.
- **Program capture:** `SLPO` A and B are exported after connect, **Sync From Slate** and each sound incarnation change, once neither timbre auditions and no confirmation is pending (`capture_programs`).
- **Library actions:** Load, Save, Rename, As B and Clear B end that timbre's audition first; Audition ends the other timbre's; Project actions and **Restore DAW State** end any (`end_auditions`). Program actions bind the sound guard read at send time.
- **Saved DAW state:** `SLPO` Program A and B blobs and automation parameters in `setState` are held separately. They are applied only by **Restore DAW State**. Opening a DAW project never overwrites Slate automatically.
- **Guards:**
  - DAW automation writes use unguarded mode `guard = (0, 0)`, so automation continues across Program Changes and engine switches.
  - Interactive UI edits bind the observed `sound_incarnation` (timbre sound), `config_revision` (`0x4000+` device scalars), `phrase_identity` (LINEAR cells) or `(incarnation, revision)` (ACID cells). Any rejection or panel change refreshes from `live_status`.
- **Confirmation modal:** every `Status::confirm` reply opens one modal with the reason and target, and sends `confirm_decision(confirm|cancel)`. Reasons: `discard_sound`, `discard_project`, `overwrite_slot`, `enter_maintenance`, `discard_capture` (`catalog_model.cpp`). A no-reply reset is handled for `enter_maintenance`.

## Window layout

- Dark theme only. The view also requests a dark title bar for its host window (`use_dark_caption`).
- Resizable from 480 × 360 (`kEditorMinWidth`, `kEditorMinHeight`, `checkSizeConstraint`). Default 1040 × 720 (`kEditorDefaultWidth`, `kEditorDefaultHeight`). Redraws while resizing.
- The header (status, transport, device actions, audition) and the tab bar stay fixed. Each tab body scrolls, action rows wrap, the status message sits below the body, and library lists fill the remaining height.
- Parameters appear in one card per generated panel page, in panel order, with generated titles and labels, in as many columns as fit. FM operators group as `OP1`–`OP4`. Mod routes and MIDI port filters are matrices.
- Routes follow the panel. FM `ROUTES` shows only the selected algorithm's routes, or `NO ROUTES`. Mod route selectors, depth and `INVALID ROUTE` follow the [modulation contract](../runtime/modulation-contract.md#3-composition-and-depth).
- Engines are indexed by `engine.selector.engine` choice, which equals the device [engine ID](../control/midi-control-and-sysex-protocol.md#engine-ids).
- Shared USB banks: browse by absolute number (see [shared USB banks](../control/midi-control-and-sysex-protocol.md#wavetable-selection)). Kind and frame range come from published `live_status` selections. POS is shown for MORPH and a clamped FRM for SINGLE. Inactive values are preserved. Bank lanes are sent before dependent frame edits, and the editor waits for publication. Catalog pages are invalidated on media change.
- Program and Pattern banks: 128 slots per bank in the active Project. Populated banks (000–127) are read from the device. Row actions address the listed bank even if the bank input changes.
- Catalog pages must be complete and consecutive, with matching kind, Project, bank, epoch and counts, and no media error. Listings are invalidated and queued actions from an earlier view are rejected after session, medium or Project changes, incomplete scans and editor library writes.
- Pattern library rows offer Load, Save As, Rename and Erase. Save writes the resident's linked source. Return to Working reselects the working Pattern under the current Launch mode. Load, Save and Save As are guarded by the selected resident's `pattern_status` (incarnation, revision). They appear only after that status is read for the selected kind and timbre.
- Pattern kinds come from `editor_catalog.json`. MIDI group names come from `preset_bindings.h`.
- `editor_ui` has no OS windowing, graphics or VST3 dependency. Headless tests: [`slate_editor_ui.cpp`](../../../../tests/host/slate_editor_ui.cpp) (layout, control coverage, route rules), plus Windows [`slate_editor_render.cpp`](../../../../tests/host/slate_editor_render.cpp) (PNG views) and [`slate_editor_view.cpp`](../../../../tests/host/slate_editor_view.cpp) (host view). `verify-editor` builds the plug-in and runs the host tests.

## VST3 automation catalog

- The [editor catalog generator](../../../../tools/slate_tools/generation/editor_catalog.py) owns lane and unit IDs. A lane's VST parameter ID is its index.
- Every NRPN scalar except the engine selector has lanes. Public device scalars marked `midi.automation` in the [parameter schema](../../../../definitions/parameters/parameters.json) also have lanes.
- [`catalog_model.cpp`](../../../../tools/slate_editor/catalog_model.cpp) builds lanes from the catalog. Engine slots update their titles and availability with the selected engine. Each `CatalogParameter` has a hierarchical flat title for hosts without tree rendering.
- Control and DAW value text use the [generated parameter display projection](../runtime/shared-parameter-contract.md), including rounding, signs and choice labels. Frequency is shown in Hz, including values the LCD abbreviates in kHz. Numeric entry accepts the displayed units and uses the generated inverse law.
- VST3 includes the unit suffix in formatted text, including the value-dependent time unit (`ms` or `s`). Automation writes normalized values through the native scalar mapping.

## Licensing and bundling

- Slate-owned editor sources under `tools/slate_editor/` and `tests/host/slate_editor_*` are GPL-3.0-only, `2026 Pawel Marczak`.
- `distr/Slate Editor.vst3` includes `Contents/Resources/LICENSE`, `VST3-SDK-LICENSE.txt` and `IMGUI-LICENSE.txt` (`tools/slate_editor/CMakeLists.txt`).
- Identity: the SysEx manufacturer ID is 125 and the USB descriptors use the test VID/PID (`SLATE_USB_TEST_VID`, `SLATE_USB_TEST_PID`). Public distribution requires an authorized SysEx manufacturer ID and a non-test USB VID/PID.

## Operator coverage

The editor uses the [public MIDI protocol](../control/midi-control-and-sysex-protocol.md#public-sysex) independently of the panel page shown on the device. [`editor_ui.cpp`](../../../../tools/slate_editor/editor_ui.cpp) implements the controls. The [operator contract](../control/operator-ui-and-scale-contract.md) owns panel workflows.

- Sound, modulation, transport, LINEAR, Euclidean and native ACID controls use generated domains and explicit A/B targeting. Edits and publication keep the guards and the working, playing and queued identities of their firmware owners.
- Browser reads do not audition. Program audition restores its starting sound on cancellation or session loss. Discard and overwrite require confirmation.
- System and MIDI controls use Device scalars and the dedicated USB Audio command. Config persistence, transport, panic, maintenance and reset follow the device owners.

### Verification

Exercise these surfaces with the panel on an unrelated page: stale guards, deferred publication, queued edits, confirmation, audition cancellation and reconnect.
