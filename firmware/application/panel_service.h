/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_PANEL_SERVICE_H
#define SLATE_PANEL_SERVICE_H
#include "panel_controls.h"
#include "panel_decode.h"
#include "bounded_queue.h"
namespace slate {
struct PanelServiceAccess;
class PanelService {
public:
    PanelService() = default;

private:
    DebouncedButton buttons_[SLATE_PANEL_BUTTONS];
    uint8_t phases_[SLATE_PANEL_ENCODERS];
    int8_t edges_[SLATE_PANEL_ENCODERS];
    BoundedQueue<slate_panel_event, SLATE_PANEL_EVENT_CAPACITY> events_;
    uint32_t loss_;
    uint32_t invalid_transitions_;
    bool reconcile_;

    friend struct PanelServiceAccess;
};
struct PanelServiceMetrics {
    uint32_t loss;
    uint32_t invalid_transitions;
};
void initialize_panel(PanelService& panel, const slate_runtime_panel_sample& sample, uint32_t now);
void normalize_panel(PanelService& panel, const slate_runtime_panel_sample& sample, uint32_t now);
bool submit_panel_event(PanelService& panel, const slate_panel_event& event);
bool pop_panel_event(PanelService& panel, slate_panel_event& event);
bool acknowledge_panel_loss(PanelService& panel);
PanelServiceMetrics panel_service_metrics(const PanelService& panel);
}
#endif
