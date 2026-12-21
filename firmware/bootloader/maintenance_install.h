/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MAINTENANCE_INSTALL_H
#define SLATE_MAINTENANCE_INSTALL_H
#include "maintenance_files.h"
#include "image_admission.h"

namespace slate {
bool install_firmware(MaintenanceFiles& file, const ImageReader& flash, ImageWorkspace& workspace);
}
#endif
