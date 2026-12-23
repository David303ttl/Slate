# Physical MIDI service, filters, Thru and generated output

[Realtime kernel](../runtime/realtime-kernel.md) · [Routing](../runtime/performance-routing-and-note-ownership.md)

## Data path

| Stage | Owner |
| --- | --- |
| DIN and USB capture, timestamps, fixed ingress | [`midi_capture.c`](../../../../firmware/platform/midi_capture.c), [`midi_capture.h`](../../../../firmware/platform/midi_capture.h) |
| Framing, filters, admission, queues | [`MidiService`](../../../../firmware/application/midi_service.cpp) |
| Note, clock and sound consumers | [routing](../runtime/performance-routing-and-note-ownership.md), [MIDI control](midi-control-and-sysex-protocol.md) |
| Generated notes, Clock and transport | [`GeneratedMidi`](../../../../firmware/application/generated_midi.cpp) |
| Replies, Thru, generated output and downstream cleanup | [`MidiTransmit`](../../../../firmware/application/midi_transmit.cpp) |

- DIN and USB `cable 0` carry musical traffic and clock. USB `cable 1` carries SysEx editor traffic only.
- Replies return on the requesting port.

## Physical ports

### DIN

- USART3, 31,250 baud (`SLATE_DIN_BAUD`, `din.c`).
- RX on PB11 and TX on PB10, alternate function 7 (`board_pins.h`).
- `slate_platform_din_tx_byte` checks TXE once per attempt and writes one byte when the UART accepts it. `slate_platform_din_tx_complete` reports wire completion (TC).

### USB MIDI device

- OTG_FS Full-Speed device. EP0 control, MIDI bulk OUT `0x01` and bulk IN `0x81`, 64-byte maximum packets (`SLATE_USB_BULK_MAX_PACKET_BYTES`).
- Test identity: VID `0x1209`, PID `0x0001` (`usb_device.h`). The USB identity is separate from the SysEx manufacturer identity.
- FIFO allocation: RX 128 words (`SLATE_USB_RX_FIFO_WORDS`); TX 64 words per endpoint (`SLATE_USB_TX_FIFO_WORDS`).
- Fixed device mode without VBUS sensing (`SLATE_USB_PHY_NO_VBUS_SENSE`).
- Device waits that span foreground calls share a 20,000 µs stage deadline (`SLATE_USB_STAGE_DEADLINE_US`).
- Endpoint halt, clear-halt, configuration and storage-reset changes finish before their status stage is sent (`changes_bulk`, `usb_ep0.c`). Clearing a halt restarts only the named endpoint's data toggle (`next_toggle`, `usb_bulk.c`).
- Runtime faults quiesce the core and reconnect up to `SLATE_USB_RECOVERY_ATTEMPT_LIMIT` (3) consecutive times; the next fault latches `failed`. The count resets on enumeration. Initialization faults latch at once (`usb_device.c` `usb_fault`).
- `usb_last_fault` in the USB timing snapshot reports the last fault site.

| Cable | Name | Jacks: embedded IN, external IN, embedded OUT, external OUT | Use |
| --- | --- | --- | --- |
| 0 | `Slate` (string 3) | 1, 2, 3, 4 | Musical MIDI, clock, CC, NRPN, Thru, public SysEx |
| 1 | `Slate Control` (string 4) | 5, 6, 7, 8 | Public SysEx editor only |

- Bulk OUT `0x01` associates with embedded IN jacks 1 and 5. Bulk IN `0x81` associates with embedded OUT jacks 3 and 7 (`usb_descriptors.c`).
- Strings: manufacturer `Pawel Marczak` (1), product `Slate` (2).
- `SLATE_MIDI_PORT_COUNT` is 2: DIN and USB (`midi_port.h`).
- Cable 1 SysEx uses its own reassembly buffer, limited to `midi_sysex_wire_limit_bytes` (256). It shares USB RX and TX masters and the `identity`, `editor` and `presets` groups with cable 0 (`source_allowed`). Replies carry their cable number.

### USB Audio capture

- Setting: `system.usb_audio` (System Config, default OFF) selects the mode. Setup → USB Audio applies it through `set_config_setting`; config restore applies the saved value through `config_setting`. The public `usb_audio` command reads the live mode on an empty request and sets it from a one-byte request (`public_usb_audio_request`) without changing the saved config. The reply is `enabled`, `reconnecting`, `failed`.
- OFF enumerates MIDI only. ON adds a USB Audio Class 2 recording function (`usb_descriptors.c`).
- Device class `0xEF/0x02/0x01`. Interface associations: MIDI 1.0 (interfaces 0–1), Audio Class 2 (interfaces 2–3, protocol `0x20`).
- Audio Class 2 entities: input terminal 1 (line connector), output terminal 2 (USB streaming), clock source 3: internal fixed, synchronized to SOF (`SLATE_USB_AUDIO_*_ID`, `usb_device.h`).
- Clock source requests: `GET CUR` and `GET RANGE` sample frequency (48 kHz single range) and `GET CUR` validity (1). Every other class request, including `SET CUR`, stalls (`clock_request`, `usb_control.c`).
- A setting change triggers a bounded USB reconnect and USB MIDI source-loss cleanup, including TX invalidation (`usb_device.c`).
- The Audio Class 2 input carries the published DAC frames after Digital Master, Output Mode and OutputSafety. Alternate 0 has zero streaming bandwidth. `SET_INTERFACE` alternate 1 starts synchronous isochronous IN `0x82` (`SLATE_USB_AUDIO_IN`, interval 1 frame), committed after the status stage (`usb_control.c`).
- Format: 48 kHz stereo signed PCM16. Each 1 ms frame carries 48 frames, 192 bytes (`SLATE_USB_AUDIO_PACKET_FRAMES`, `SLATE_USB_AUDIO_PACKET_BYTES`).
- Capture ring: 256 frames (`capture_frames`, `usb_audio_stream.cpp`). Packet preparation waits for 128 frames of preroll (`preroll_frames`).
- Ready queue: 1 packet (`ready_packets`, `usb_audio_endpoint.c`). The next packet is armed before 950 µs into the frame (`arm_latest_us` = 1000 − 50 µs guard).
- Silence packets are sent while waiting for the host or when the ready queue is empty.
- Timing counters: packets, missed packets, silence frames, dropped frames, faults and buffered frames (`usb_audio_*` in `runtime.json`).
- In SPLIT mode the USB left channel carries A and the right channel carries B, matching the DAC.
- [Slate Capture](../../../../tools/slate_capture/README.md) maps the two USB channels to separate mono buses.

## Input capture

- IRQs capture DIN bytes and four-byte USB Event Packets with source generation and TIM2 timestamp, then push them to fixed ingress.
- DIN ingress: 128 records (`SLATE_MIDI_DIN_CAPACITY`). USB ingress: 128 records (`SLATE_MIDI_USB_CAPACITY`). Each record holds a 32-bit capture time, source generation and four payload bytes (`slate_midi_capture`).
- The USB ingress holds one complete 256-byte SysEx frame (`midi_sysex_wire_limit_bytes`, static assert in `midi_service.h`).
- A 64-byte USB payload carries at most 16 Event Packets.
- Capture priority and producer scheduling are defined by the [realtime kernel](../runtime/realtime-kernel.md#interrupt-hierarchy-and-foreground-service).

## Parser model

- Framing state is kept per physical source (`parsers_[port]`).
- Ordered parameter edits keep the capture time of their completing byte or Event Packet ([edit application](midi-control-and-sysex-protocol.md#edit-application-order)).
- Malformed input is counted per port (`malformed_[port]`) and recovered deterministically.
- Unsupported messages have no musical effect.

## Normalized event record

`slate_midi_event` is 24 bytes (`SLATE_MIDI_EVENT_SIZE_BYTES`):

| Field | Type | Meaning |
| --- | --- | --- |
| `generation` | `u32` | Source capture generation |
| `capture_us` | `u32` | Capture time |
| `acceptance_sequence` | `u64` | Deterministic order for equal times |
| `payload` | `u16` | Data 1 and data 2 |
| `port`, `channel`, `kind`, `priority` | `u8` | Source, channel, kind and class |
| `reserved` | `u16` | Zero |

- Priority classes: protected 0, realtime 1, musical 2, control 3 (`SLATE_MIDI_EVENT_PRIORITY_*`).
- Cross-port order uses timestamp provenance and `acceptance_sequence`. USB notification timestamps do not establish wire order.

## Queue admission and overflow

- Ordinary queue: 64 events per port (`SLATE_MIDI_EVENTS_PER_PORT`).
- Protected queue: 16 events (`SLATE_MIDI_PROTECTED_EVENTS`). Admission counts protected events across both ports (`protected_size`).
- Protected events: Note Off (including velocity 0), STOP, System Reset, CC120, CC123, and CC64 values below the pressed threshold.
- A full ordinary queue drops the event and counts `queue_loss_`. Loss of a Note On or CC64 requests source recovery (`request_recovery`).
- A protected overflow counts `protected_loss_` and requests source recovery.
- Recovery invalidates only that source: its parser state, queued events, held notes, expression and MIDI root override are cleared under the [routing contract](../runtime/performance-routing-and-note-ownership.md#lifecycle-and-release). Other input stays eligible.

## Input delivery and recovery

- Source generation is snapshotted and acknowledged with the input boundary. Input from a source with pending recovery is not admitted until recovery is acknowledged (`synchronize`, `recovery_pending_`). Current-generation records stay in ingress until then; older ones are discarded (`slate_midi_capture_front_current`).
- The render handoff examines an ordered prefix of `maximum_block_due_event_records` (12) due musical records per block. Excess records stay queued (`block_handoff.cpp`).
- Ordered parameter edits have a separate allowance of `midi_performance_edit_capacity` (4) per block (`block_input_events.h`).
- Ordinary musical input is consumed in the first eligible render block. Rendered samples are not backdated.

## MIDI port settings

- System Config masters: `midi.din.rx`, `midi.din.tx`, `midi.usb.rx`, `midi.usb.tx`. Each gates its direction. All start ON (`parameters.json` startup `1`).
- Group selections: `midi.din.rx.groups`, `midi.din.tx.groups`, `midi.usb.rx.groups`, `midi.usb.tx.groups`. Each is a bitmask over the generated `MidiGroup` values. Startup is `midi_groups` (all supported groups).
- `MidiService` applies RX masters and groups. `MidiTransmit` applies TX masters and groups.

| Group | Bit | Admitted traffic |
| --- | --- | --- |
| `notes` | 1 | Note On and Note Off (velocity 0 is release), direct play, capture |
| `pressure` | 2 | Channel pressure for PRESSURE modulation; Thru also forwards polyphonic and channel pressure |
| `bend` | 4 | Pitch Bend |
| `sustain` | 8 | CC64 |
| `cc` | 16 | Engine CCs, controller modulation sources, other CCs, Channel Mode CC120–127 |
| `parameter_cc` | 32 | NRPN/RPN selectors CC98–101, Data Entry CC6/38, increment/decrement CC96/97 |
| `program` | 64 | Program Change, Bank Select CC0/32 |
| `clock` | 128 | Timing Clock |
| `transport` | 256 | START, STOP, CONTINUE, Song Position |
| `system` | 512 | MTC Quarter Frame, Song Select, Tune Request, Active Sensing, System Reset |
| `identity` | 1024 | Public SysEx `identify` |
| `editor` | 2048 | Public SysEx parameter, status, catalog, action and panel requests |
| `presets` | 4096 | Public SysEx object import and export, library and catalog requests |

- Group bits are generated in `preset_bindings.h`. `midi_group_all` is 8191.
- Thru output masks use the same bits.
- A group or RX disable removes that port's queued events in the disabled groups (`MidiService::set_rx_groups`). Held notes, pedals, bend and expression are released by the [routing owner](../runtime/performance-routing-and-note-ownership.md#lifecycle-and-release). Re-enabled groups are fenced against earlier input.
- Public SysEx requires the request's RX group and the reply's TX group on the requesting port (`source_allowed`). A disallowed request is rejected before mutation.
- Clock disable on the selected source triggers clock loss; transport disable stops external playback and releases generated gates ([performance runtime](../runtime/performance-runtime-and-publication.md#command-lifecycle)).

## MIDI Thru

### Routing and controls

- Each output has one source: `midi.din.tx.thru_source` or `midi.usb.tx.thru_source`. Values: `off` (startup), DIN, USB.
- Outputs forward independently, bridge either direction, or copy one input to both outputs.
- Forwarding preserves all 16 channels. Receive-channel matching, engine applicability and clock selection do not change forwarding.
- SysEx is not forwarded. Panel edits, public replies and diagnostic replies are not forwarded.
- An output with `generated` ON and `clock` or `transport` in its TX groups drops forwarded Clock and transport; generated output owns them (`owns_clock`).
- RX source and TX destination groups both apply to each route.

### Message boundary

- The router sees complete short messages after framing and before local normalization or admission.
- Complete short messages are forwarded once in source completion order with status, channel, length and data.
- Note On velocity 0 is forwarded unchanged.
- DIN uses running-status parsing. USB forwards validated cable-0 Event Packets. Interleaved realtime bytes complete immediately.
- Channel Voice, System Common and System Realtime are eligible. SysEx and invalid framing are discarded.
- Route changes fence partial and queued forwarding work.

### Transmission and recovery

- [`MidiTransmit`](../../../../firmware/application/midi_transmit.cpp) serializes both outputs. Each output has a 32-message FIFO (`queue_capacity`).
- Non-protected messages are rejected when the FIFO holds 24 messages; the last 8 slots (`protected_reserve`) admit protected cleanup.
- Each foreground service attempts one DIN byte and at most one USB transfer. USB MIDI IN uses the endpoint epoch (`usb_epoch`), independent of the RX master.
- On DIN, realtime messages (Thru and generated) can pass a SysEx frame in progress. On USB they wait for the cable-0 frame to end: Windows MIDI drops realtime packets inside a cable-0 SysEx.
- The transmitter aborts a started cable-0 SysEx frame with EOX on recovery, on a queued short message that waits `protected_wait_us` (10 ms), or on `tx_timeout_us` (500 ms). Cable-1 packets interleave with cable-0 traffic.
- Replies share one frame buffer for public and Timing traffic (`reply_`).
- Timing status reports per output: queue high-water, rejected, aborted, undeliverable, maximum service gap and maximum capture-to-arm delay (`MidiTransmit::Metrics`).

### Downstream cleanup

- The transmitter tracks forwarded notes, sustain, bend and transport obligations per output and channel.
- Filtered CC123 emits one protected All Notes Off for a channel with forwarded notes.
- Filtered CC120 emits protected All Sound Off for sounding or sustained notes.
- Filtered CC121 closes a forwarded pedal and centres a forwarded bend.
- With CC disabled, only the required cleanup is emitted, scoped to affected channels and outputs.
- Cleanup follows FIFO order behind admitted but unsent notes and pedals.

## Generated output

| Setting | Scope | Values | Startup |
| --- | --- | --- | --- |
| `midi.din.tx.generated`, `midi.usb.tx.generated` | Port, System Config | OFF, ON | ON |
| `midi.out_channel` | Timbre, System Config | OFF, 1–16 | OFF |

| Source | Messages | Group | Sample |
| --- | --- | --- | --- |
| Generated note of a timbre (LINEAR, Euclid, ACID) | Note On with step velocity; Note Off velocity 0 | `notes` | Admission or release sample |
| Legato or slide to another key | On of the new key, then Off of the old key | `notes` | Step sample |
| Tie, or repeat of the held key | None | — | — |
| Shared transport grid while running | Clock, every `grid_ticks_per_midi_clock` | `clock` | Resolved by `SharedTransport::due` |
| Transport command | Start; Continue when it starts playback; Song Position | `transport` | Command sample |
| Running state ends (command, clock loss, panic) | Stop | `transport` | Command or block end |

- `BlockHandoff` reports facts: `play` at generated admission, `settle` at every release and once per timbre at block end, `close_generated_block` for Clock and running state. `GeneratedMidi` keeps only the last sent key per timbre and the last sent running state.
- Clock follows the selected clock source (internal, DIN or USB) through the shared grid; there is no separate output clock.
- Due time: `begin_block` maps each sample onto the block's capture timeline (`block_start_us` plus frames at `SLATE_AUDIO_FRAME_CYCLES`), the inverse of input admission.
- `GeneratedMidi` holds 64 messages (`queue_capacity`) between foreground drains. Overflow counts `rejected` and retires every port carrying generated output (`retire_generated`).
- `ApplicationRuntime::transmit_generated` drains into `MidiTransmit::accept_generated` before each transmit service.
- Each output holds generated messages in a 64-message lane (`generated_capacity`) until `due_us`; a full lane counts `generated_rejected` and retires the output. Selection order: cleanup, due generated message, Thru FIFO.
- Generated notes share the per-output note, pedal and transport tracking, so disabling `generated`, a group, the TX master, USB reconnection and loss all clean up through `retire`.
- A channel change or OFF ends a sounding note on the old channel.
- Timing status adds `generated_rejected`, `max_generated_late_us` and `generated_late` (messages sent more than 2 ms after due, `generated_late_limit_us`) per output.

### Thru and generated output verification

- Host: [`tests/host/midi.cpp`](../../../../tests/host/midi.cpp), [`tests/host/midi_transmit.cpp`](../../../../tests/host/midi_transmit.cpp), [`tests/host/generated_midi.cpp`](../../../../tests/host/generated_midi.cpp), `tests/host/block_handoff/linear.cpp`, `tests/host/application_runtime/`.
- R5: [received-wire captures](../../../../tools/README.md#reaper-capture-and-offline-scoring) of the four physical routes, cross-routes and one-source fanout. Captured output keeps admitted bytes, channel and order. Filtered traffic and all SysEx are absent.

## Verification

### Diagnostic-peripheral acceptance

- Host checks cover the DAC path on both channels, ordinary DIN and USB MIDI, panel service and recovery after bounded starvation and overflow injection.
- The Timing image uses the shared DWT facility. The [diagnostic definition](../../../../definitions/diagnostics/runtime.json) owns fixture commands and wire layouts. Normal firmware excludes timing queries and fault injection.

### Whole-instrument verification

- R5 input checks use ordinary DIN and USB performance, selected external clock and internal LINEAR.
- Capture-to-message and message-to-audio-action latencies are measured separately under the [F405 resource envelope](../platform/f405-resource-envelope.md).
- Checks cover backlog drain, malformed traffic, saturation recovery, and absence of unexpected loss, delayed release and audio deadline misses.
