/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_STORAGE_STATUS_H
#define SLATE_STORAGE_STATUS_H
#include <stdint.h>
namespace slate {
enum class FatStatus : uint8_t {
    absent, waiting, unsupported, damaged, limit, timeout, stale, busy, missing, range,
    ready, pending, page, bytes, end, io, located, input, written, read_only,
    write_fail, saved, loaded, version, confirmation, recall_fault, full, occupied, deleted, bank_missing,
    engine_pair
};
inline const char* storage_label(FatStatus state) {
    switch (state) {
    case FatStatus::bank_missing: return "NO WT BANK";
    case FatStatus::engine_pair: return "WT/FM IN USE";
    case FatStatus::occupied: return "Occupied slot";
    case FatStatus::full: return "KEY FULL";
    case FatStatus::absent: return "NO KEY";
    case FatStatus::waiting: return "ATTACHING";
    case FatStatus::unsupported: return "UNSUPPORTED";
    case FatStatus::damaged: return "BAD MEDIA";
    case FatStatus::limit: return "SCAN LIMIT";
    case FatStatus::timeout: return "TIMEOUT";
    case FatStatus::stale: return "KEY CHANGED";
    case FatStatus::busy: return "BUSY";
    case FatStatus::missing: return "MISSING";
    case FatStatus::range: return "RANGE";
    case FatStatus::ready: return "READY";
    case FatStatus::pending: return "READING";
    case FatStatus::page: return "PAGE READY";
    case FatStatus::bytes: return "FILE DATA";
    case FatStatus::end: return "FILE END";
    case FatStatus::io: return "I/O ERROR";
    case FatStatus::located: return "SLOT READY";
    case FatStatus::input: return "WRITING";
    case FatStatus::written: return "WRITTEN";
    case FatStatus::read_only: return "READ ONLY";
    case FatStatus::write_fail: return "WRITE FAIL";
    case FatStatus::saved: return "SAVED";
    case FatStatus::loaded: return "LOADED";
    case FatStatus::deleted: return "DELETED";
    case FatStatus::version: return "RECORD VERSION";
    case FatStatus::confirmation: return "CONFIRM LOAD";
    case FatStatus::recall_fault: return "RECALL FAIL";
    }
    return "UNKNOWN";
}
}
#endif
