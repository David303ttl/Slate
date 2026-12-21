/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_EDITOR_CATALOG_MODEL_H
#define SLATE_EDITOR_CATALOG_MODEL_H

#include "wire_protocol.h"
#include "engine_metadata.h"
#include "parameters.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace slate_editor {

enum class ParamScope : uint8_t {
    global = 0,
    timbre = 1,
    performance = 2,
    device = 3,
    device_timbre = 4,
};

struct CatalogChoice {
    std::string token;
    std::string label;
};

/* Generated engine mask of an engine, which the editor indexes by engine id. */
inline uint8_t generated_engine_mask(uint8_t engine) {
    const auto* metadata = slate::engine_metadata_for(static_cast<slate::EngineId>(engine));
    return metadata == nullptr ? 0u : metadata->mask;
}

struct CatalogParam {
    uint16_t address{};
    uint16_t span{1};
    std::string name;
    std::string label;
    std::string unit;
    std::string bank_parameter;  // Bank whose resident kind enables this field; empty otherwise.
    uint8_t bank_kind{};         // The kind that enables it.
    uint8_t bank_kinds{};        // For a bank number: bit kind - 1 admits a kind. Zero for other fields.

    bool follows_bank() const { return !bank_parameter.empty(); }
    uint32_t parameter_index{SLATE_PARAMETER_COUNT};
    ParamScope scope{ParamScope::timbre};
    ScalarCodec codec{ScalarCodec::float32};
    uint8_t engine_mask{0};  // SLATE_PARAMETER_ENGINE_* bits; zero for every engine.
    bool is_boolean{false};
    bool is_device_scalar{false};
    double min_val{0.0};
    double max_val{1.0};
    double step{0.0};
    std::vector<CatalogChoice> choices;

    bool active_for_engine(uint8_t engine) const {
        return engine_mask == 0 || (engine_mask & generated_engine_mask(engine)) != 0;
    }
    bool is_indexed() const { return span > 1u; }
};

inline wire::Target target_for_timbre(uint8_t timbre) {
    return timbre == 0u ? wire::Target::a : wire::Target::b;
}

inline wire::Target target_of(const CatalogParam& param, uint8_t timbre) {
    if (param.scope == ParamScope::global) return wire::Target::shared;
    if (param.scope == ParamScope::device) return wire::Target::device;
    return target_for_timbre(timbre);
}

struct PatternKind {
    uint8_t code{};
    std::string label;
};

struct UnitDef {
    int32_t unit_id{};
    int32_t parent_id{};
    std::string name;
};

struct AutomationLane {
    static constexpr uint16_t kUnusedAddress = 0xFFFFu;

    uint32_t vst_param_id{};
    int32_t unit_id{0};
    wire::Target target{wire::Target::shared};
    uint8_t timbre{0}; // 0=A, 1=B (valid when target == a or b)
    bool dynamic_engine_slot{false};
    std::string default_title;
    std::array<std::string, SLATE_ENGINE_PARAMETER_ENGINE_COUNT> engine_param_names; // Engine selector order.
    std::array<std::string, SLATE_ENGINE_PARAMETER_ENGINE_COUNT> engine_titles;
    std::array<uint16_t, SLATE_ENGINE_PARAMETER_ENGINE_COUNT> engine_addresses = [] {
        std::array<uint16_t, SLATE_ENGINE_PARAMETER_ENGINE_COUNT> out{};
        out.fill(kUnusedAddress);
        return out;
    }();

    uint16_t address_for_engine(uint8_t engine_index) const {
        return engine_addresses[engine_index < engine_addresses.size() ? engine_index : 0u];
    }
    bool active_for_engine(uint8_t engine_index) const {
        return address_for_engine(engine_index) != kUnusedAddress;
    }
    const std::string& title_for_engine(uint8_t engine_index) const {
        return dynamic_engine_slot && engine_index < engine_addresses.size() ? engine_titles[engine_index] : default_title;
    }
};

class CatalogModel {
public:
    bool load_json(const std::string& json_text, const std::array<uint8_t, 32>* expected_sha256 = nullptr);

    bool valid() const { return valid_; }
    const std::array<uint8_t, 32>& sha256() const { return sha256_; }
    const std::vector<CatalogParam>& all_params() const { return params_; }
    const std::vector<UnitDef>& unit_defs() const { return units_; }
    const std::vector<AutomationLane>& automation_lanes() const { return automation_lanes_; }
    const std::vector<PatternKind>& pattern_kinds() const { return pattern_kinds_; }

    const CatalogParam* find_by_address(uint16_t address) const;
    const CatalogParam* find_by_name(const std::string& name) const;
    const AutomationLane* find_lane(uint32_t vst_param_id) const;

    /* Normalized [0, 1] <-> wire scalar & DAW display helpers. */
    double normalize(const CatalogParam& param, const ScalarWireValue& wire_val) const;
    ScalarWireValue denormalize(const CatalogParam& param, double normalized) const;
    int32_t step_count(const CatalogParam& param) const;
    std::string short_unit_label(const CatalogParam& param) const;
    std::string format_value(const CatalogParam& param, const ScalarWireValue& wire_val) const;
    std::string format_normalized(const CatalogParam& param, double normalized) const;
    bool parse_display_value(const CatalogParam& param, const std::string& text, double& out_normalized) const;

    static const char* engine_name(uint8_t engine_index);
    static const char* confirm_reason_text(wire::ConfirmReason reason);

private:

    bool valid_{false};
    std::array<uint8_t, 32> sha256_{};
    std::vector<CatalogParam> params_;
    std::unordered_map<uint16_t, size_t> by_address_;
    std::unordered_map<std::string, size_t> by_name_;
    std::vector<UnitDef> units_;
    std::vector<PatternKind> pattern_kinds_;
    std::vector<AutomationLane> automation_lanes_;
    std::unordered_map<uint32_t, size_t> lane_by_id_;
};

} // namespace slate_editor
#endif
