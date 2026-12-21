# SysEx reference

The public SysEx protocol is used by Slate Manager and Slate Editor. This chapter is for tool authors.

## Identity

<!-- @generate sysex_identity -->

- Frames with another identity, command or structure get no reply.
- USB IDs use test VID `0x1209`: application `0x1209:0x0001`, bootloader USB drive `0x1209:0x0002`.

## Frame

```text
F0 7D MODEL DEVICE VERSION CMD TARGET TX0 TX1 SEQ0 SEQ1 LEN0 LEN1 DATA… CRC0 CRC1 CRC2 F7
```

| Field | Content |
| --- | --- |
| `CMD` | Command code. A reply sets bit 6: `CMD \| 0x40` |
| `TARGET` | Target code |
| `TX` | 14-bit mutation id, low 7 bits first. Nonzero. Accepted only above the session's last committed id |
| `SEQ` | 14-bit sequence number. Echoed in the reply |
| `LEN` | 14-bit decoded body length. In a reply it counts the status byte and the payload |
| `DATA` | Body, packed in groups of up to seven octets, each group behind a mask byte that carries bit 7 of each octet |
| `CRC` | CRC-16/CCITT-FALSE (init `0xFFFF`, polynomial `0x1021`) over `MODEL` through the packed data, sent as three 7-bit parts, low part first |

- Decoded reply byte 0 is the status.
- Decoded body limit 192 bytes. Wire frame limit 256 bytes. Export and import chunks carry 188 bytes.
- Program transfers are at most 2,158 bytes. Pattern transfers are at most 220 bytes.
- Every stateful request starts with the 4-byte `session_generation`. `identify` reports it.
- One mutation is outstanding per session. Terminal replies are stored for replay. Retry with the same `TX`.
- Sessions: DIN, USB cable 0 and USB cable 1 each have one session.
- Object transfers expire after 5 s idle or 30 s total. A pending confirmation expires after 10 s. A reset token lasts 2 s.

## Targets

<!-- @generate sysex_targets -->

## Commands

<!-- @generate sysex_commands -->

- A command in group `identity`, `editor` or `presets` needs the port's matching receive and transmit masters and groups. A disallowed request is rejected before any change.
- `library_action` on Programs and Projects, Pattern `preview`, `load`, `save`, `save_as`, `rename` and `erase`, and the sequencer `capture_*`, `transport_*` and `note_rearm` actions are USB-only. So is every scalar in the band `0x4000–0x40FF` and every device-scope scalar.
- The command set has no whole-Project transfer and no bulk file access.

## Status codes

<!-- @generate sysex_status -->

## Scalar addresses

- Musical addresses are `0x0000–0x3FFE`: the NRPN addresses of [NRPN](31-ref-midi.md#nrpn). `0x3FFF` is null.
- Device scalars use the band `0x4000–0x40FF`.
- Engine ids in `live_status` and `catalog_list` use the engine codes of the NRPN selector. `0xFF` is unbound.

## Confirmations

A `CONFIRM` reply carries a token, a reason and a target. Answer with `confirm_decision` (confirm or cancel) within 10 s.

| Reason | Cause |
| --- | --- |
| `discard_sound` | A recall or engine switch would discard an edited sound |
| `discard_project` | A Project load would discard unsaved state |
| `overwrite_slot` | A save would overwrite an occupied slot |
| `enter_maintenance` | A Maintenance request |
| `discard_capture` | A capture is still open |

- DIN rejects an engine switch that needs confirmation. USB returns a confirmation.
