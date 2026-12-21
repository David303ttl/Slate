/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "status_sampler.h"
#include "midi_service.h"
#include "panel_service.h"
#include "audio_producer.h"
#include "usb_device.h"
void slate::sample_status(slate::RuntimeStatus& diagnostics, const slate::MidiService& midi, const slate::PanelService& panel, const slate::AudioProducer& producer) {
    slate_platform_audio_counters(&diagnostics.audio);
    const slate::MidiServiceMetrics midi_metrics = slate::midi_service_metrics(midi);
    for (uint32_t port = 0; port < SLATE_MIDI_PORT_COUNT; ++port) {
        auto& output = diagnostics.midi[port];
        slate_midi_capture_status(static_cast<slate_midi_port>(port), &output.capture);
        output.accepted = midi_metrics.ports[port].accepted;
        output.loss = midi_metrics.ports[port].queue_loss;
        output.malformed = midi_metrics.ports[port].malformed;
        output.high_water = midi_metrics.ports[port].queue_high_water;
    }
    diagnostics.midi_protected_high_water = midi_metrics.protected_high_water;
    slate_platform_usb_diagnostics(&diagnostics.usb);
    const slate::PanelServiceMetrics panel_metrics = slate::panel_service_metrics(panel);
    diagnostics.panel_loss = panel_metrics.loss;
    diagnostics.panel_invalid = panel_metrics.invalid_transitions;
    diagnostics.producer_deadline_misses = slate::audio_producer_metrics(producer).deadline_misses;
}
