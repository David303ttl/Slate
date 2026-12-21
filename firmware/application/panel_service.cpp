/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "saturating_counter.h"
#include "panel_timing.h"
#include "panel_service.h"
namespace slate {
struct PanelServiceAccess {
    static void publish(PanelService& panel, uint8_t kind, uint8_t control, int8_t value, uint32_t now) {
        if (panel.reconcile_) return;
        const uint8_t flags = kind == SLATE_PANEL_ENCODER_DELTA ? SLATE_PANEL_PHYSICAL_DETENT : 0;
        if (!panel.events_.try_push({now, kind, control, value, flags})) {
            panel.loss_ = slate_saturating_increment(panel.loss_);
            panel.events_.clear();
            panel.reconcile_ = true;
            return;
        }
    }

    static void initialize(PanelService& panel, const slate_runtime_panel_sample& sample, uint32_t now) {
        panel.events_ = {};
        panel.loss_ = 0;
        panel.invalid_transitions_ = 0;
        panel.reconcile_ = false;
        for (uint32_t button = 0; button < SLATE_PANEL_BUTTONS; ++button) {
            const bool pressed = (sample.buttons & (UINT32_C(1) << button)) != 0;
            panel.buttons_[button] = {pressed, pressed, now};
        }
        for (uint32_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
            panel.phases_[encoder] = sample.encoders[encoder] & encoder_phase_mask;
            panel.edges_[encoder] = 0;
        }
    }

    static void normalize(PanelService& panel, const slate_runtime_panel_sample& sample, uint32_t now) {
        for (uint32_t index = 0; index < SLATE_PANEL_BUTTONS; ++index) {
            DebouncedButton& button = panel.buttons_[index];
            const bool pressed = (sample.buttons & (UINT32_C(1) << index)) != 0;
            if (debounce_button(button, pressed, now, SLATE_BUTTON_DEBOUNCE_MS * SLATE_MICROSECONDS_PER_MILLISECOND))
                publish(panel, SLATE_PANEL_BUTTON_EDGE, static_cast<uint8_t>(index),
                        button.stable ? SLATE_PANEL_PRESSED : SLATE_PANEL_RELEASED, now);
        }
        for (uint32_t encoder = 0; encoder < SLATE_PANEL_ENCODERS; ++encoder) {
            const auto transition = decode_encoder(panel.phases_[encoder], panel.edges_[encoder], sample.encoders[encoder]);
            if (transition.invalid) panel.invalid_transitions_ = slate_saturating_increment(panel.invalid_transitions_);
            if (transition.detent != 0)
                publish(panel, SLATE_PANEL_ENCODER_DELTA, static_cast<uint8_t>(encoder), transition.detent, now);
        }
    }

    static bool submit(PanelService& panel, const slate_panel_event& event) {
        return !panel.reconcile_ && panel.events_.try_push(event);
    }

    static bool pop_event(PanelService& panel, slate_panel_event& event) {
        if (panel.reconcile_) return false;
        return panel.events_.try_pop(event);
    }

    static bool acknowledge_loss(PanelService& panel) {
        if (!panel.reconcile_) return false;
        for (auto& button : panel.buttons_) button.stable = button.candidate;
        for (auto& edges : panel.edges_) edges = 0;
        panel.reconcile_ = false;
        return true;
    }

    static PanelServiceMetrics metrics(const PanelService& panel) {
        return {panel.loss_, panel.invalid_transitions_};
    }
};

void initialize_panel(PanelService& panel, const slate_runtime_panel_sample& sample, uint32_t now) {
    PanelServiceAccess::initialize(panel, sample, now);
}
void normalize_panel(PanelService& panel, const slate_runtime_panel_sample& sample, uint32_t now) {
    PanelServiceAccess::normalize(panel, sample, now);
}
bool submit_panel_event(PanelService& panel, const slate_panel_event& event) {
    return PanelServiceAccess::submit(panel, event);
}
bool pop_panel_event(PanelService& panel, slate_panel_event& event) { return PanelServiceAccess::pop_event(panel, event); }
bool acknowledge_panel_loss(PanelService& panel) { return PanelServiceAccess::acknowledge_loss(panel); }
PanelServiceMetrics panel_service_metrics(const PanelService& panel) { return PanelServiceAccess::metrics(panel); }
}
