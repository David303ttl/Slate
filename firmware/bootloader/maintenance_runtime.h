/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MAINTENANCE_RUNTIME_H
#define SLATE_MAINTENANCE_RUNTIME_H
#include "control.h"
namespace slate { [[noreturn]] void run_maintenance(bool platform_ok, ImageReason reason, const ImageReader& reader, ImageWorkspace& workspace); }
#endif
