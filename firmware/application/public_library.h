/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PUBLIC_LIBRARY_H
#define SLATE_PUBLIC_LIBRARY_H

#include "preset_lifecycle.h"

namespace slate {
class PresetMorph;
}

namespace slate::public_library {
struct Context {
    PresetAdmitContext admit;
    PresetFinishContext finish;
    PresetMorph& morph;
};

void action(PresetLifecycle& presets, const Context& ctx, const public_sysex::Request& request,
            PublicMidi::Session& session, public_sysex::Reply& reply, uint32_t now);
void save_config(PresetLifecycle& presets, const Context& ctx, const public_sysex::Request& request,
                 PublicMidi::Session& session, public_sysex::Reply& reply, uint32_t now);
}  // namespace slate::public_library

#endif
