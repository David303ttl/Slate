/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "utility_filter.h"
#include "filter_frequency.h"
#include "parameter_controls.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace slate {
namespace {
constexpr auto base_id = SLATE_PARAMETER_FILTER_UTILITY_BASE;
constexpr auto width_id = SLATE_PARAMETER_FILTER_UTILITY_WIDTH;

bool encode_not_above(uint32_t id, float ceiling_hz, float& native, float& hz) {
    if (!slate_parameter_from_physical(id, ceiling_hz, &native)) return false;
    constexpr unsigned maximum_roundtrip_steps = 16;
    for (unsigned step = 0; step < maximum_roundtrip_steps; ++step) {
        if (!slate_parameter_to_physical(id, native, &hz)) return false;
        if (hz <= ceiling_hz) return true;
        if (!(native > slate_parameters[id].minimum)) return false;
        uint32_t bits;
        static_assert(sizeof(bits) == sizeof(native), "binary32 native scalar");
        std::memcpy(&bits, &native, sizeof(bits));
        --bits;
        std::memcpy(&native, &bits, sizeof(native));
    }
    return false;
}
bool is_bypass(const UtilityFilterRequest& request) {
    return request.base == slate_parameters[base_id].minimum &&
           request.width == slate_parameters[width_id].maximum;
}
bool read_window_hz(const UtilityFilterRequest& request, float& base_hz, float& width_hz) {
    return slate_parameter_validate(base_id, {request.base}) &&
           slate_parameter_validate(width_id, {request.width}) &&
           (is_bypass(request) ||
            (slate_parameter_to_physical(base_id, request.base, &base_hz) &&
             slate_parameter_to_physical(width_id, request.width, &width_hz)));
}
bool window_within_ceiling(float base_hz, float width_hz) {
    return base_hz + width_hz <= filter_qualified_ceiling_hz;
}
float base_ceiling_hz() {
    return filter_qualified_ceiling_hz - slate_parameters[width_id].physical_minimum;
}
float width_ceiling_hz(float base_hz) {
    return filter_qualified_ceiling_hz - base_hz;
}
}

bool valid_utility_window(const UtilityFilterRequest& request) {
    float base_hz = 0, width_hz = 0;
    return read_window_hz(request, base_hz, width_hz) && base_hz <= base_ceiling_hz() &&
           width_hz <= width_ceiling_hz(base_hz) && window_within_ceiling(base_hz, width_hz);
}

class UtilityFilterWindow {
public:
    bool resolve(UtilityFilterRequest request);

private:
    friend class UtilityFilterPrepared;
    UtilityFilterRequest request_{};
    float base_hz_ = 0;
    float width_hz_ = 0;
    bool valid_ = false;
};

bool UtilityFilterWindow::resolve(UtilityFilterRequest request) {
    valid_ = false;
    float base_hz = 0, width_hz = 0;
    if (!read_window_hz(request, base_hz, width_hz)) return false;
    if (!is_bypass(request)) {
        const float base_ceiling = base_ceiling_hz();
        if (base_hz > base_ceiling && !encode_not_above(base_id, base_ceiling, request.base, base_hz))
            return false;
        const float width_ceiling = width_ceiling_hz(base_hz);
        if (width_hz > width_ceiling && !encode_not_above(width_id, width_ceiling, request.width, width_hz))
            return false;
    }
    request_ = request;
    base_hz_ = base_hz;
    width_hz_ = width_hz;
    valid_ = true;
    return true;
}

bool UtilityFilterPrepared::constrain(UtilityFilterRequest& request) {
    if (matches(request)) return true;
    UtilityFilterWindow window;
    if (!window.resolve(request) || !prepare(window)) return false;
    request = this->request();
    return true;
}

bool UtilityFilterPrepared::prepare_modulated(const UtilityFilterRequest& request) {
    if (matches(request)) return true;
    float base_hz = 0, width_hz = 0;
    if (!read_window_hz(request, base_hz, width_hz)) return false;
    if (!is_bypass(request)) {
        base_hz = std::min(base_hz, base_ceiling_hz());
        width_hz = std::min(width_hz, width_ceiling_hz(base_hz));
    }
    return prepare_window(request, base_hz, width_hz);
}

bool UtilityFilterPrepared::prepare(const UtilityFilterWindow& window) {
    return window.valid_ && (matches(window.request_) ||
        prepare_window(window.request_, window.base_hz_, window.width_hz_));
}

bool UtilityFilterPrepared::prepare_controls(const PreparedControls& controls) {
    const auto* base = control_parameter(controls, base_id);
    const auto* width = control_parameter(controls, width_id);
    return base != nullptr && width != nullptr && prepare({base->continuous, width->continuous});
}

bool UtilityFilterPrepared::prepare(const UtilityFilterRequest& request) {
    if (matches(request)) return true;
    float base_hz = 0, width_hz = 0;
    return read_window_hz(request, base_hz, width_hz) && prepare_window(request, base_hz, width_hz);
}

bool UtilityFilterPrepared::prepare_window(const UtilityFilterRequest& request, float base_hz, float width_hz) {
    UtilityFilterPrepared candidate{};
    candidate.base_ = request.base;
    candidate.width_ = request.width;
    candidate.bypass_ = is_bypass(request);
    if (!candidate.bypass_) {
        const float upper = base_hz + width_hz;
        if (!window_within_ceiling(base_hz, width_hz)) return false;
        const float highpass_g = filter_bilinear_g(base_hz);
        const float lowpass_g = filter_bilinear_g(upper);
        if (!(highpass_g > 0 && lowpass_g > 0 && std::isfinite(highpass_g) &&
              std::isfinite(lowpass_g))) return false;
        candidate.highpass_ = prepare_filter(highpass_g, filter_butterworth_damping);
        candidate.lowpass_ = prepare_filter(lowpass_g, filter_butterworth_damping);
    }
    candidate.ready_ = true;
    *this = candidate;
    return true;
}
}
