/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DIAGNOSTIC_CONTROLS_H
#define SLATE_DIAGNOSTIC_CONTROLS_H
#if defined(SLATE_TIMING)
#include "diagnostic_snapshot.h"
#include "elapsed_time.h"
namespace slate {
constexpr uint32_t diagnostic_audio_pause_us = 100000;
constexpr uint32_t diagnostic_midi_pause_us = 2000000;
class DiagnosticPause {
public:
    void start(uint32_t now_us) { started_us_ = now_us; active_ = true; }
    bool active(uint32_t now_us, uint32_t duration_us) {
        if (active_ && elapsed(now_us, started_us_, duration_us)) active_ = false;
        return active_;
    }

private:
    uint32_t started_us_{};
    bool active_{};
};
class DiagnosticControls {
public:
    void accept_diagnostic_operation(DiagnosticOperation operation, uint32_t now_us) {
        if (operation == DiagnosticOperation::pause_audio) audio_.start(now_us);
        if (operation == DiagnosticOperation::pause_midi) midi_.start(now_us);
        if (operation == DiagnosticOperation::stop_audio) stopped_ = true;
        if (operation == DiagnosticOperation::resume_audio) stopped_ = false;
    }
    bool audio_stopped() const { return stopped_; }
    bool audio_paused(uint32_t now_us) { return audio_.active(now_us, diagnostic_audio_pause_us); }
    bool midi_paused(uint32_t now_us) { return midi_.active(now_us, diagnostic_midi_pause_us); }

private:
    DiagnosticPause audio_;
    DiagnosticPause midi_;
    bool stopped_{};
};
}
#endif
#endif
