/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MIDI_PORT_H
#define SLATE_MIDI_PORT_H
#include <stdint.h>
#define SLATE_MIDI_PORT_COUNT UINT32_C(2)
enum slate_midi_port { SLATE_MIDI_DIN = 0, SLATE_MIDI_USB = 1 };
#endif
