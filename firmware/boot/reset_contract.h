/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BOOT_RESET_CONTRACT_H
#define SLATE_BOOT_RESET_CONTRACT_H
#include <stdint.h>
#define SLATE_RESET_MAGIC UINT32_C(0x534C5251)
#define SLATE_RESET_NONE UINT32_C(0)
#define SLATE_RESET_MAINTENANCE UINT32_C(1)
#define SLATE_RESET_ROM_DFU UINT32_C(2)
#define SLATE_RESET_CAUSE_SOFTWARE UINT32_C(1)
#define SLATE_RESET_CAUSE_PIN UINT32_C(2)
#define SLATE_RESET_CAUSE_POWER UINT32_C(4)
#define SLATE_RESET_CAUSE_WATCHDOG UINT32_C(8)
#define SLATE_RESET_CAUSE_LOW_POWER UINT32_C(16)
#define SLATE_RESET_WORD_MAGIC UINT32_C(0)
#define SLATE_RESET_WORD_COMMAND UINT32_C(1)
#define SLATE_RESET_WORD_MAGIC_COMPLEMENT UINT32_C(2)
#define SLATE_RESET_WORD_COMMAND_COMPLEMENT UINT32_C(3)
#define SLATE_RESET_WORD_COUNT UINT32_C(4)
#ifdef __cplusplus
extern "C" {
#endif
struct slate_reset_record { uint32_t words[SLATE_RESET_WORD_COUNT]; };
struct slate_reset_writer {
 void* context;
 void (*write)(void*, uint32_t index, uint32_t value);
 void (*barrier)(void*);
 void (*reset)(void*);
};
int slate_reset_command_valid(uint32_t command);
uint32_t slate_reset_classify(uint32_t causes, const struct slate_reset_record* record);
// Caller has completed its confirmation and service-shutdown obligations.
int slate_reset_publish(uint32_t command, const struct slate_reset_writer* writer);
#ifdef __cplusplus
}
#endif
#endif
