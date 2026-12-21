/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TESTS_HOST_MIDI_TEST_SUPPORT_H
#define SLATE_TESTS_HOST_MIDI_TEST_SUPPORT_H

#include "midi_service.h"

namespace slate::test {
inline bool pop_at_input_boundary(MidiService& service, slate_midi_event& event) {
    MidiInputBoundary boundary{};
    return begin_midi_input_boundary(service, boundary) &&
           pop_midi_event(service, boundary, event);
}
}

#endif
