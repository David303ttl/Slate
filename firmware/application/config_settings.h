/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_CONFIG_SETTINGS_H
#define SLATE_CONFIG_SETTINGS_H

#include "parameters.h"
#include <stdint.h>

namespace slate {
struct ConfigSettings {
    void* context{};
    bool (*read_setting)(void*, uint8_t timbre, uint32_t parameter, slate_parameter_value& value){};
    bool (*write_setting)(void*, uint8_t timbre, uint32_t parameter, slate_parameter_value value, uint32_t now_us){};

    bool available() const { return read_setting != nullptr && write_setting != nullptr; }
    bool read(uint8_t timbre, uint32_t parameter, slate_parameter_value& value) const {
        return read_setting != nullptr && read_setting(context, timbre, parameter, value);
    }
    bool write(uint8_t timbre, uint32_t parameter, slate_parameter_value value, uint32_t now_us) const {
        return write_setting != nullptr && write_setting(context, timbre, parameter, value, now_us);
    }
};
}
#endif
