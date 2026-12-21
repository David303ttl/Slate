/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_BOOT_PLATFORM_ADAPTERS_H
#define SLATE_BOOT_PLATFORM_ADAPTERS_H
#include "image.h"
#include "panel.h"
#include "timebase.h"
#include "diagnostics.h"
#include "memory_layout.h"
namespace slate::boot_platform {
inline bool read_flash(void*,uint32_t offset,uint8_t* destination,uint32_t count) {
 if(offset>SLATE_LAYOUT_FLASH_APPLICATION_SIZE_BYTES || count>SLATE_LAYOUT_FLASH_APPLICATION_SIZE_BYTES-offset) return false;
 const volatile uint8_t* source=reinterpret_cast<const volatile uint8_t*>(static_cast<uintptr_t>(SLATE_LAYOUT_FLASH_APPLICATION_START_ADDRESS+offset));
 for(uint32_t i=0;i<count;++i) destination[i]=source[i];
 return true;
}
inline bool panel_sample(void*,slate_panel_state& sample) { return slate_platform_panel_sample(&sample)!=0; }
inline uint32_t time_us(void*) { return slate_platform_time_us(); }
inline bool wait_us(void*,uint32_t duration) { return slate_platform_wait_us(duration)!=0; }
[[noreturn]] inline void fail_platform(void) {slate_diagnostics.platform_error=1;slate_platform_halt();}
}
#endif
