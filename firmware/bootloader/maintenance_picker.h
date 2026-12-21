/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_MAINTENANCE_PICKER_H
#define SLATE_MAINTENANCE_PICKER_H
#include "image_admission.h"
#include "maintenance_files.h"
#include "panel_input.h"
#include "usb_msc.h"

namespace slate {
[[noreturn]] void run_maintenance_picker(MaintenanceFiles& files, UsbMsc& key, PanelInput& input,
                                        const ImageReader& flash, ImageWorkspace& image);
}
#endif
