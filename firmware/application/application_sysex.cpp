/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime.h"
#include "reset_contract.h"
#include "synthesis_runtime.h"

namespace slate {

void ApplicationRuntime::observe_midi_short(void* context, const slate_midi_event& event, uint8_t status,
                                            uint8_t length, uint16_t group, bool allowed, uint32_t completed_us) {
    static_cast<ApplicationRuntime*>(context)->midi_tx_.accept(event, status, length, group, allowed, completed_us);
}

PublicSysExService::Context ApplicationRuntime::sysex_context() {
    return {
        preset_context_sources(),
        presets_,
        display_status_,
        public_object_,
        public_editor_,
        catalog_,
        panel_,
        config_settings(),
        sound_panel_.browser_state(),
        morph_,
    };
}

void ApplicationRuntime::accept_sysex(void* context, slate_midi_port port, uint8_t cable, uint32_t generation,
                                      const uint8_t* wire, uint32_t count) {
    auto& app = *static_cast<ApplicationRuntime*>(context);
    if (app.public_sysex_.accept_frame(app.sysex_context(), port, cable, generation, wire, count)) return;
#if defined(SLATE_TIMING)
    if (cable == SLATE_MIDI_USB_CABLE_MUSICAL)
        accept_diagnostic_request(&app.diagnostic_midi_, port, generation, wire, count);
#endif
}

void ApplicationRuntime::retire_public_source(slate_midi_port port, uint16_t groups, bool discontinuity) {
    auto ctx = sysex_context();
    public_sysex_.retire_source(ctx, port, groups, discontinuity);
    sync_panel_feedback();
}

void ApplicationRuntime::perform_panic() {
    auto ctx = sysex_context();
    public_sysex_.perform_panic(ctx);
    sync_panel_feedback();
}

void ApplicationRuntime::service_public_midi(uint32_t now) {
    auto ctx = sysex_context();
    public_sysex_.service(ctx, now);
    sync_panel_feedback();
    if (public_sysex_.take_panel_input()) {
        screensaver_.activity_us = now;
        if (screensaver_.active) wake_display();
    }
    using ResetKind = PublicSysExService::ResetKind;
    switch (public_sysex_.take_reset()) {
    case ResetKind::reboot: request_recovery(restart_synth_request); break;
    case ResetKind::rom_dfu: request_recovery(SLATE_RESET_ROM_DFU); break;
    case ResetKind::maintenance: request_recovery(SLATE_RESET_MAINTENANCE); break;
    case ResetKind::none: break;
    }
}
}
