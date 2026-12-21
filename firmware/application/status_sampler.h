/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_STATUS_SAMPLER_H
#define SLATE_STATUS_SAMPLER_H
#include "status.h"
namespace slate {
class MidiService;
class PanelService;
class AudioProducer;
void sample_status(RuntimeStatus& status, const MidiService& midi, const PanelService& panel, const AudioProducer& producer);
}
#endif
