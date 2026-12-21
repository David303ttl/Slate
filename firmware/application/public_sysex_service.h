/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PUBLIC_SYSEX_SERVICE_H
#define SLATE_PUBLIC_SYSEX_SERVICE_H

#include "midi_service.h"
#include "midi_transmit.h"
#include "panel_controls.h"
#include "panel_service.h"
#include "preset_context_sources.h"
#include "preset_lifecycle.h"
#include "preset_morph.h"
#include "preset_operation.h"
#include "preset_storage_workspace.h"
#include "public_catalog.h"
#include "public_editor.h"
#include "public_midi.h"
#include "public_object_transfer.h"
#include "storage_activity_sources.h"
#include "status.h"

namespace slate {
struct SynthesisRuntime;
class WaveBankWork;
class WavetableResidency;

class PublicSysExService {
public:
    enum class ResetKind : uint8_t { none, reboot, rom_dfu, maintenance };

    struct Context {
        PresetContextSources preset;
        PresetLifecycle& presets;
        const ApplicationStatus& display_status;
        PublicObjectTransfer& public_object;
        PublicEditor& public_editor;
        CatalogScan& catalog;
        PanelService& panel;
        ConfigSettings settings;
        PanelBrowserState browser;
        PresetMorph& morph;
    };

    bool accept_frame(const Context& ctx, slate_midi_port port, uint8_t cable, uint32_t generation,
                      const uint8_t* wire, uint32_t count) const;
    void service(Context& ctx, uint32_t now);
    void retire_source(Context& ctx, slate_midi_port port, uint16_t groups, bool discontinuity);
    void perform_panic(Context& ctx);
    ResetKind take_reset() {
        const auto kind = requested_reset_;
        requested_reset_ = ResetKind::none;
        return kind;
    }
    bool take_panel_input() {
        const bool input = panel_input_;
        panel_input_ = false;
        return input;
    }

    bool public_allowed(const Context& ctx, public_sysex::Source source, uint16_t group) const;
    uint16_t command_permission(const Context& ctx, public_sysex::Source source,
                                public_sysex::Command command) const;
    bool reply_public(const Context& ctx, public_sysex::Source source, public_sysex::Message message,
                      const public_sysex::Reply& reply, uint16_t permission_override = 0) const;

private:
    /* One-shot reset token for ROM DFU or normal reboot, valid for its issuing source and command until used or expired. */
    struct ResetToken {
        public_sysex::Source source{};
        uint32_t token{}, issued{};
        public_sysex::Command command{};
    };

    PublicEditor::Context editor_context(Context& ctx) const;
    void service_object_capture(Context& ctx);
    bool object_request(Context& ctx, const public_sysex::Request& request, public_sysex::Reply& reply, uint32_t now);
    void pattern_request(Context& ctx, const public_sysex::Request& request, public_sysex::Reply& reply);
    void sequencer_request(Context& ctx, const public_sysex::Request& request, public_sysex::Reply& reply,
                           uint32_t now);
    void identify(const PublicMidi::Session& session, public_sysex::Reply& reply) const;
    void live_status(Context& ctx, const PublicMidi::Session& session, public_sysex::Reply& reply);
    void session_renew(Context& ctx, const public_sysex::Request& request, PublicMidi::Session& session,
                       public_sysex::Reply& reply, uint32_t now);
    void device_action_request(Context& ctx, const public_sysex::Request& request, PublicMidi::Session& session,
                               public_sysex::Reply& reply, uint32_t now);
    bool confirm_decision_request(Context& ctx, const public_sysex::Request& request, PublicMidi::Session& session,
                                  public_sysex::Reply& reply, uint32_t now);
    bool execute_confirmed_action(Context& ctx, const ConfirmState& pending, const public_sysex::Request& request,
                                  public_sysex::Reply& reply, uint32_t now, bool& remember_reply);
    void panel_request(Context& ctx, const public_sysex::Request& request, public_sysex::Reply& reply, uint32_t now);
    bool reset_request(Context& ctx, const public_sysex::Request& request, public_sysex::Reply& reply, uint32_t now);

    ResetToken reset_{};
    ResetKind requested_reset_{ResetKind::none};
    bool panel_input_{};
};
}
#endif
