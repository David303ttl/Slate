/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_SERVICE_LIMITS_H
#define SLATE_SERVICE_LIMITS_H
#include <stdint.h>
/* Maximum non-audio service slice, including interrupt preemption. */
#define SLATE_SERVICE_SLICE_LIMIT_US UINT32_C(100)
#endif
