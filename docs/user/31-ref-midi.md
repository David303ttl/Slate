# MIDI reference

## MIDI messages

Slate has two MIDI ports: **DIN** and **USB**. USB cable 0 (`Slate`) carries music, CC, NRPN and SysEx. USB cable 1 (`Slate Control`) carries SysEx only.

| Message | Function |
| --- | --- |
| Note On / Note Off | Plays the timbre on its receive channel. Velocity 0 is a release |
| Pitch Bend | Bends by the engine's bend range. Also the BEND modulation source |
| Channel Pressure | PRESSURE modulation source |
| CC1, CC2, CC11 | MODWHEEL, BREATH and EXPR modulation sources, unless an engine binds the CC to a field |
| CC64 | Sustain, tracked per port |
| CC120, CC123 | All Sound Off, All Notes Off on the receive channel |
| CC0, CC32, Program Change | Program and Pattern recall |
| CC98, CC99, CC6, CC38 | NRPN |
| Timing Clock, Start, Stop, Continue, Song Position | Transport, with MIDI RECEIVE **CLK** set to DIN or USB |

- Each timbre has its own receive channel (Setup → MIDI → RECEIVE, **CHAN** for the A/B target). A and B may share a channel.
- Notes and controllers are accepted only from enabled ports and groups.
- CC120–127 are Channel Mode messages. No engine binds them to a field.
- CC A–D (default CC16–CC19) are assignable modulation sources. See [Setup](04-panel.md#setup).

### Port groups

Each port has a receive and a transmit master, and a set of groups (Setup → MIDI → PORTS and FILTERS). The groups also gate MIDI Thru.

<!-- @generate midi_groups -->

### Program Change

| Message | Effect |
| --- | --- |
| CC0 `v` | Library: 0 Program, 1 ACID, 2 LINEAR, 3 Euclidean. Values 4–127 are unsupported |
| CC32 `v` | Bank 0–127 |
| Program Change `p` | Slot `p + 1` (001–128) |

- Send CC0, CC32 and Program Change in that order.
- Program Receive (PC, default ON) gates Programs. Pattern Receive (PAT, default OFF) gates Patterns.
- Examples on channel 1: `C0 00` recalls bank 000 slot 001. `B0 20 05`, `C0 00` recalls bank 005 slot 001. `B0 00 01`, `B0 20 05`, `C0 7F` recalls ACID bank 005 slot 128.
- Recall requests queue up to 8. A full queue or a pending confirmation answers BUSY.
- A Pattern recalled over MIDI plays without changing the working Patterns.

## MIDI CC

A CC shortcut is one 7-bit Control Change on the timbre's receive channel. It does not depend on the NRPN selection. The timbre's active engine decides which field a CC addresses, so one CC can address different fields on different engines. Engine-specific tables are in the engine chapters: [SUB](10-sub.md#sub-cc-shortcuts), [Acid](11-acid.md#acid-cc-shortcuts), [Wavetable](12-wavetable.md#wavetable-cc-shortcuts), [FM](13-fm.md#fm-cc-shortcuts), [Kick](14-kick.md#kick-cc-shortcuts).

### Shared CCs

<!-- @generate cc shared -->

### Performance

<!-- @generate cc performance -->

- Protocol controllers take no field: CC0, CC32, CC6, CC38, CC96–CC101 and CC120–CC127.

### Wavetable bank selection

A 14-bit pair selects a bank (W000–W255). Send the high CC first, then the low CC:

<!-- @generate cc_pairs -->

- The value is `high × 128 + low`. A high value above 1 is ignored.
- Any other control change on the same port and channel, any non-control message, Program Change or Bank Select discards the stored high value. A low CC without a stored high value does nothing.
- DIN and USB store the high value separately.

## NRPN

| Step | Message |
| --- | --- |
| 1 | CC99 (MSB) and CC98 (LSB), in either order, select the address |
| 2 | CC6 carries the value, 7-bit. CC38 carries the low byte for 14-bit values |

- Address = `128 × MSB + LSB`. `127:127` is null and deselects.
- Fields marked 14 bits take CC6 as the high byte and CC38 as the low byte. A repeated CC38 refines the latched high byte.
- Utility Base, Utility Width and the Wavetable and FM bank numbers need both bytes. For banks, CC6 carries the high bit (0 or 1) and CC38 the low seven bits.
- Choice values carry the choice code in CC6, or a 14-bit value whose low seven bits are 0.
- Numeric values map linearly to the field's positions. Centered fields reach zero at value 64.
- CC101, CC100 and CC121 clear the selection. A CC6 or CC38 while an address is incomplete writes nothing.
- NRPN writes reach the timbre on the receive channel. Performance fields are written once.
- The USB-only scalar band `0x4000–0x40FF` is not reachable by NRPN.

### Address map

The MSB selects a block and the LSB selects the field inside it. Blocks marked `n` repeat at consecutive MSBs with the same LSB layout. Spans address a table of values from the first LSB.

<!-- @generate nrpn_map -->

- LINEAR and Euclidean step spans are 64 wide: address = base + step − 1.
- ACID pattern spans are 1024 wide: address = base + 64 × (slot − 1) + (step − 1). ACID slot fields are 16 wide: address = base + slot − 1.

Engine codes (`engine.selector.engine`):

<!-- @generate engine_ids -->

### Shared timbre fields

<!-- @generate nrpn shared -->

### Performance, sequencer and transport

<!-- @generate nrpn performance -->

### SUB

<!-- @generate nrpn sub -->

### Acid

<!-- @generate nrpn acid -->

### Wavetable

<!-- @generate nrpn wavetable -->

### FM

<!-- @generate nrpn fm -->

### Kick

<!-- @generate nrpn kick -->
