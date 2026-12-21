/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_DIAGNOSTIC_SNAPSHOT_H
#define SLATE_DIAGNOSTIC_SNAPSHOT_H
#include "status.h"
#include "diagnostic_format.h"
#if defined(SLATE_TIMING)
namespace slate {
struct DiagnosticSnapshot {
    uint32_t words[diagnostic_snapshot_words];
    uint32_t& operator[](DiagnosticField field) { return words[static_cast<uint32_t>(field)]; }
    uint32_t& operator[](DiagnosticPhaseField field) { return words[static_cast<uint32_t>(field)]; }
    uint32_t& operator[](DiagnosticWorkloadField field) { return words[static_cast<uint32_t>(field)]; }
    uint32_t& operator[](DiagnosticUsbTimingField field) { return words[static_cast<uint32_t>(field)]; }
};
static_assert(diagnostic_usb_timing_words <= diagnostic_snapshot_words, "USB timing snapshot storage");
uint32_t capture_diagnostics(DiagnosticSnapshot& snapshot, const RuntimeStatus& status, uint32_t now_us,
                             DiagnosticOperation operation, uint16_t next_pause_transaction);
uint32_t capture_profile(DiagnosticSnapshot& snapshot, DiagnosticOperation operation,
                         uint32_t epoch, uint32_t groups, uint32_t page);
inline bool diagnostic_profile_operation(DiagnosticOperation operation) {
    return operation >= DiagnosticOperation::profile_arm && operation <= DiagnosticOperation::profile_page;
}
inline bool diagnostic_program_operation(DiagnosticOperation operation) {
    return operation == DiagnosticOperation::program_state_a || operation == DiagnosticOperation::program_state_b;
}
}
#endif
#endif
