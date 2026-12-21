/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "catalog_model.h"
#include "wavetable_format.h"
#include "sha256.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

namespace slate_editor {
namespace {

/* Minimal self-contained JSON value & recursive-descent parser for canonical editor_catalog.json. */
struct JsonVal {
    enum class Type : uint8_t { null_v, bool_v, num_v, str_v, arr_v, obj_v };
    Type type{Type::null_v};
    bool b{false};
    double n{0.0};
    std::string s;
    std::vector<JsonVal> a;
    std::map<std::string, JsonVal> o;

    const JsonVal* get(const std::string& key) const {
        if (type != Type::obj_v) return nullptr;
        auto it = o.find(key);
        return it == o.end() ? nullptr : &it->second;
    }
    std::string str(const std::string& key, const std::string& fallback = {}) const {
        const auto* v = get(key);
        return (v && v->type == JsonVal::Type::str_v) ? v->s : fallback;
    }
    double num(const std::string& key, double fallback = 0.0) const {
        const auto* v = get(key);
        return (v && v->type == JsonVal::Type::num_v) ? v->n : fallback;
    }
    bool boolean(const std::string& key, bool fallback = false) const {
        const auto* v = get(key);
        return (v && v->type == JsonVal::Type::bool_v) ? v->b : fallback;
    }
};

// Title of an engine slot whose active engine has no field in that slot.
constexpr const char* kInactiveLaneLabel = "--";

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src) {}
    bool parse(JsonVal& out) {
        skip_ws();
        if (!parse_val(out)) return false;
        skip_ws();
        return pos_ == s_.size();
    }

private:
    void skip_ws() {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n'))
            ++pos_;
    }
    bool match(const char* lit) {
        const size_t n = std::strlen(lit);
        if (pos_ + n > s_.size() || s_.compare(pos_, n, lit) != 0) return false;
        pos_ += n;
        return true;
    }
    bool parse_string(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                char esc = s_[pos_++];
                switch (esc) {
                case '"': case '\\': case '/': out.push_back(esc); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4u > s_.size()) return false;
                    unsigned code = 0;
                    for (int i = 0; i < 4; ++i) {
                        char h = s_[pos_++];
                        code <<= 4;
                        if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
                        else return false;
                    }
                    out.push_back(code < 0x80u ? static_cast<char>(code) : '?');
                    break;
                }
                default: return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }
    bool parse_number(double& out) {
        const char* start = s_.c_str() + pos_;
        char* end = nullptr;
        out = std::strtod(start, &end);
        if (end == start) return false;
        pos_ = static_cast<size_t>(end - s_.c_str());
        return true;
    }
    bool parse_val(JsonVal& out) {
        skip_ws();
        if (pos_ >= s_.size()) return false;
        char c = s_[pos_];
        if (c == '"') { out.type = JsonVal::Type::str_v; return parse_string(out.s); }
        if (c == '{') {
            ++pos_;
            out.type = JsonVal::Type::obj_v;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
            while (true) {
                skip_ws();
                std::string key;
                if (!parse_string(key)) return false;
                skip_ws();
                if (pos_ >= s_.size() || s_[pos_] != ':') return false;
                ++pos_;
                JsonVal val;
                if (!parse_val(val)) return false;
                out.o.emplace(std::move(key), std::move(val));
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
                return false;
            }
        }
        if (c == '[') {
            ++pos_;
            out.type = JsonVal::Type::arr_v;
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
            while (true) {
                JsonVal elem;
                if (!parse_val(elem)) return false;
                out.a.push_back(std::move(elem));
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
                return false;
            }
        }
        if (c == 't') { out.type = JsonVal::Type::bool_v; out.b = true; return match("true"); }
        if (c == 'f') { out.type = JsonVal::Type::bool_v; out.b = false; return match("false"); }
        if (c == 'n') { out.type = JsonVal::Type::null_v; return match("null"); }
        out.type = JsonVal::Type::num_v;
        return parse_number(out.n);
    }

    const std::string& s_;
    size_t pos_{0};
};

uint8_t engine_bit(const std::string& name) {
    const auto* metadata = slate::engine_metadata_for_name(name.c_str());
    return metadata == nullptr ? 0u : metadata->mask;
}

bool equals_ci(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

std::string trim_display_text(const std::string& text) {
    constexpr char whitespace[] = " \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

constexpr float hertz_per_kilohertz = 1000.0f;

bool bind_display(CatalogParam& param) {
    const auto* end = slate_parameters + SLATE_PARAMETER_COUNT;
    const auto* descriptor = std::find_if(slate_parameters, end, [&](const auto& entry) {
        return param.name == entry.name;
    });
    if (descriptor == end) return false;
    param.parameter_index = static_cast<uint32_t>(descriptor - slate_parameters);
    param.label = descriptor->label;
    if (param.codec == ScalarCodec::enum_token) {
        if (!descriptor->choices || param.choices.empty()) return false;
        const auto* choices_end = descriptor->choices + descriptor->choice_count;
        for (auto& choice : param.choices) {
            const auto* entry = std::find_if(descriptor->choices, choices_end, [&](const auto& candidate) {
                return choice.token == candidate.name;
            });
            if (entry == choices_end) return false;
            choice.label = entry->label;
        }
    }
    return true;
}

// Builds units and lanes from the catalog's generated automation block.
bool build_automation(const JsonVal& automation, const JsonVal& targets, const CatalogModel& model,
                      std::vector<UnitDef>& units_, std::vector<AutomationLane>& automation_lanes_,
                      std::unordered_map<uint32_t, size_t>& lane_by_id_) {
    const auto* units = automation.get("units");
    const auto* lanes = automation.get("lanes");
    if (units == nullptr || lanes == nullptr || units->type != JsonVal::Type::arr_v ||
        lanes->type != JsonVal::Type::arr_v) return false;
    std::unordered_map<int32_t, size_t> unit_index;
    for (const auto& item : units->a) {
        unit_index[static_cast<int32_t>(item.num("id"))] = units_.size();
        units_.push_back({static_cast<int32_t>(item.num("id")), static_cast<int32_t>(item.num("parent")),
                          item.str("name")});
    }
    // A lane's title is its unit path followed by the parameter's schema label.
    const auto unit_path = [&units_, &unit_index](int32_t unit) {
        std::string path;
        for (auto it = unit_index.find(unit); it != unit_index.end(); it = unit_index.find(units_[it->second].parent_id))
            path = units_[it->second].name + (path.empty() ? "" : " | " + path);
        return path;
    };
    for (const auto& item : lanes->a) {
        const auto* parameters = item.get("parameters");
        const auto* target = targets.get(item.str("target"));
        if (parameters == nullptr || parameters->type != JsonVal::Type::obj_v || target == nullptr) return false;
        AutomationLane lane{};
        lane.vst_param_id = static_cast<uint32_t>(item.num("id"));
        lane.unit_id = static_cast<int32_t>(item.num("unit"));
        lane.target = static_cast<wire::Target>(static_cast<uint8_t>(target->n));
        lane.timbre = static_cast<uint8_t>(item.num("timbre"));
        const std::string prefix = unit_path(lane.unit_id) + " | ";
        const auto* common = parameters->get("");
        lane.dynamic_engine_slot = common == nullptr;
        for (uint8_t engine = 0; engine < lane.engine_param_names.size(); ++engine) {
            const auto* metadata = slate::engine_metadata_for(static_cast<slate::EngineId>(engine));
            const auto* named = common != nullptr ? common :
                                metadata == nullptr ? nullptr : parameters->get(metadata->name);
            const auto* param = named == nullptr ? nullptr : model.find_by_name(named->s);
            if (named != nullptr && param == nullptr) return false;
            lane.engine_param_names[engine] = param == nullptr ? std::string{} : param->name;
            lane.engine_addresses[engine] = param == nullptr ? AutomationLane::kUnusedAddress : param->address;
            lane.engine_titles[engine] = prefix + (param == nullptr ? std::string{kInactiveLaneLabel} : param->label);
        }
        lane.default_title = lane.engine_titles[0];
        lane_by_id_[lane.vst_param_id] = automation_lanes_.size();
        automation_lanes_.push_back(std::move(lane));
    }
    return true;
}

} // namespace

bool CatalogModel::load_json(const std::string& json_text, const std::array<uint8_t, 32>* expected_sha256) {
    valid_ = false;
    params_.clear();
    by_address_.clear();
    by_name_.clear();
    units_.clear();
    pattern_kinds_.clear();
    automation_lanes_.clear();
    lane_by_id_.clear();

    slate::Sha256 hasher{};
    slate::sha256_init(hasher);
    slate::sha256_update(hasher, reinterpret_cast<const uint8_t*>(json_text.data()),
                         static_cast<uint32_t>(json_text.size()));
    slate::sha256_finish(hasher, sha256_.data());
    if (expected_sha256 != nullptr && sha256_ != *expected_sha256) return false;

    JsonVal root;
    JsonParser parser(json_text);
    if (!parser.parse(root) || root.type != JsonVal::Type::obj_v) return false;

    if (const auto* nrpn = root.get("nrpn_parameters"); nrpn && nrpn->type == JsonVal::Type::arr_v) {
        for (const auto& item : nrpn->a) {
            CatalogParam p{};
            p.address = static_cast<uint16_t>(item.num("address"));
            p.span = static_cast<uint16_t>(item.num("span", 1.0));
            p.name = item.str("parameter");
            const auto bank_kind = [](const std::string& kind) {
                return static_cast<uint8_t>(kind == "morph" ? slate::wavetable_format::morph_kind :
                                            kind == "single" ? slate::wavetable_format::single_kind : 0u);
            };
            p.bank_parameter = item.str("bank_parameter");
            p.bank_kind = bank_kind(item.str("bank_kind"));
            if (const auto* kinds = item.get("bank_kinds"); kinds && kinds->type == JsonVal::Type::arr_v)
                for (const auto& kind : kinds->a)
                    if (bank_kind(kind.s) != 0u) p.bank_kinds |= static_cast<uint8_t>(1u << (bank_kind(kind.s) - 1u));
            const std::string sc = item.str("target_scope");
            if (sc == "global") p.scope = ParamScope::global;
            else if (sc == "performance") p.scope = ParamScope::performance;
            else p.scope = ParamScope::timbre;
            if (const auto* engs = item.get("active_engines"); engs && engs->type == JsonVal::Type::arr_v) {
                for (const auto& e : engs->a)
                    if (e.type == JsonVal::Type::str_v) p.engine_mask |= engine_bit(e.s);
            }
            if (const auto* dom = item.get("domain")) {
                if (const auto* nat = dom->get("native")) {
                    p.min_val = nat->num("min", 0.0);
                    p.max_val = nat->num("max", 1.0);
                    p.step = nat->num("step", 0.0);
                    p.unit = nat->str("unit");
                }
            }
            if (const auto* proj = item.get("projection")) {
                const std::string pk = proj->str("kind");
                if (pk == "choice_codes") {
                    p.codec = ScalarCodec::enum_token;
                    if (const auto* ch = proj->get("choices"); ch && ch->type == JsonVal::Type::arr_v) {
                        for (const auto& c : ch->a) p.choices.push_back({c.str("name"), {}});
                    }
                } else if (pk == "boolean_codes") {
                    p.codec = ScalarCodec::int32;
                    p.is_boolean = true;
                } else if (p.step >= 1.0) {
                    p.codec = ScalarCodec::int32;
                } else {
                    p.codec = ScalarCodec::float32;
                }
            }
            if (!bind_display(p)) return false;
            const size_t idx = params_.size();
            params_.push_back(std::move(p));
            by_address_[params_[idx].address] = idx;
            by_name_[params_[idx].name] = idx;
        }
    }

    if (const auto* dev = root.get("device_parameters"); dev && dev->type == JsonVal::Type::arr_v) {
        for (const auto& item : dev->a) {
            CatalogParam p{};
            p.address = static_cast<uint16_t>(item.num("address"));
            p.name = item.str("name");
            p.is_device_scalar = true;
            p.scope = item.str("scope") == "timbre" ? ParamScope::device_timbre : ParamScope::device;
            const std::string t = item.str("type");
            if (t == "continuous") p.codec = ScalarCodec::float32;
            else if (t == "enum") p.codec = ScalarCodec::enum_token;
            else {
                p.codec = ScalarCodec::int32;
                p.is_boolean = (t == "bool");
            }
            if (const auto* nat = item.get("native")) {
                p.min_val = nat->num("min", 0.0);
                p.max_val = nat->num("max", 1.0);
                p.step = nat->num("step", 0.0);
                p.unit = nat->str("unit");
            }
            if (const auto* ch = item.get("choices"); ch && ch->type == JsonVal::Type::arr_v) {
                for (const auto& c : ch->a)
                    if (c.type == JsonVal::Type::str_v) p.choices.push_back({c.s, {}});
            }
            if (!bind_display(p)) return false;
            const size_t idx = params_.size();
            params_.push_back(std::move(p));
            by_address_[params_[idx].address] = idx;
            by_name_[params_[idx].name] = idx;
        }
    }

    if (const auto* kinds = root.get("pattern_kinds"); kinds && kinds->type == JsonVal::Type::arr_v) {
        for (const auto& item : kinds->a)
            pattern_kinds_.push_back({static_cast<uint8_t>(item.num("kind")), item.str("label")});
    }

    const auto* automation = root.get("automation");
    const auto* targets = root.get("targets");
    if (automation == nullptr || targets == nullptr ||
        !build_automation(*automation, *targets, *this, units_, automation_lanes_, lane_by_id_)) return false;
    valid_ = !params_.empty() && !automation_lanes_.empty();
    return valid_;
}

const CatalogParam* CatalogModel::find_by_address(uint16_t address) const {
    auto it = by_address_.find(address);
    return it == by_address_.end() ? nullptr : &params_[it->second];
}

const CatalogParam* CatalogModel::find_by_name(const std::string& name) const {
    auto it = by_name_.find(name);
    return it == by_name_.end() ? nullptr : &params_[it->second];
}

const AutomationLane* CatalogModel::find_lane(uint32_t vst_param_id) const {
    auto it = lane_by_id_.find(vst_param_id);
    return it == lane_by_id_.end() ? nullptr : &automation_lanes_[it->second];
}

double CatalogModel::normalize(const CatalogParam& param, const ScalarWireValue& wire_val) const {
    if (param.codec == ScalarCodec::enum_token) {
        if (param.choices.size() <= 1u) return 0.0;
        const std::string token = wire_val.as_token();
        for (size_t i = 0; i < param.choices.size(); ++i)
            if (param.choices[i].token == token)
                return static_cast<double>(i) / static_cast<double>(param.choices.size() - 1u);
        return 0.0;
    }
    const double raw = param.codec == ScalarCodec::float32
        ? static_cast<double>(wire_val.as_float())
        : static_cast<double>(wire_val.as_int32());
    const double span = param.max_val - param.min_val;
    if (span <= 0.0) return 0.0;
    return std::clamp((raw - param.min_val) / span, 0.0, 1.0);
}

ScalarWireValue CatalogModel::denormalize(const CatalogParam& param, double normalized) const {
    const double clamped = std::clamp(normalized, 0.0, 1.0);
    if (param.codec == ScalarCodec::enum_token) {
        if (param.choices.empty()) return ScalarWireValue::from_token({});
        const size_t idx = static_cast<size_t>(std::llround(clamped * static_cast<double>(param.choices.size() - 1u)));
        return ScalarWireValue::from_token(param.choices[idx].token);
    }
    if (param.codec == ScalarCodec::float32) {
        const double raw = param.min_val + clamped * (param.max_val - param.min_val);
        return ScalarWireValue::from_float(static_cast<float>(raw));
    }
    const int32_t raw = static_cast<int32_t>(std::llround(param.min_val + clamped * (param.max_val - param.min_val)));
    return ScalarWireValue::from_int32(std::clamp(raw, static_cast<int32_t>(param.min_val),
                                                  static_cast<int32_t>(param.max_val)));
}

int32_t CatalogModel::step_count(const CatalogParam& param) const {
    if (param.codec == ScalarCodec::enum_token)
        return param.choices.size() > 1u ? static_cast<int32_t>(param.choices.size() - 1u) : 0;
    if (param.is_boolean) return 1;
    if (param.codec == ScalarCodec::int32 && param.max_val > param.min_val)
        return static_cast<int32_t>(std::llround(param.max_val - param.min_val));
    return 0;
}

std::string CatalogModel::short_unit_label(const CatalogParam& param) const {
    const auto& descriptor = slate_parameters[param.parameter_index];
    if (param.codec == ScalarCodec::enum_token || param.is_boolean || descriptor.display_kind[0] == 't') return {};
    if (*descriptor.display_unit_suffix) return descriptor.display_unit_suffix;
    if (param.unit == "beats_per_minute") return "BPM";
    if (param.unit == "cents") return "ct";
    return {};
}

std::string CatalogModel::format_value(const CatalogParam& param, const ScalarWireValue& wire_val) const {
    if (param.codec == ScalarCodec::enum_token) {
        const auto token = wire_val.as_token();
        const auto choice = std::find_if(param.choices.begin(), param.choices.end(), [&](const auto& entry) {
            return entry.token == token;
        });
        return choice != param.choices.end() ? choice->label : token;
    }
    if (param.is_boolean) return wire_val.as_bool() ? "On" : "Off";
    const float native = param.codec == ScalarCodec::float32 ? wire_val.as_float()
                                                            : static_cast<float>(wire_val.as_int32());
    slate_parameter_display_format display{};
    if (!slate_parameter_display_format_value(param.parameter_index, native, &display)) return {};

    char digits[64]{};
    std::snprintf(digits, sizeof(digits), display.show_positive_sign ? "%+.*f" : "%.*f",
                  static_cast<int>(display.decimals), static_cast<double>(display.value));
    const auto& descriptor = slate_parameters[param.parameter_index];
    const std::string unit = descriptor.display_kind[0] == 't' ? display.unit_suffix
        : short_unit_label(param);
    return unit.empty() ? digits : std::string(digits) + (unit == "%" ? "" : " ") + unit;
}

std::string CatalogModel::format_normalized(const CatalogParam& param, double normalized) const {
    return format_value(param, denormalize(param, normalized));
}

bool CatalogModel::parse_display_value(const CatalogParam& param, const std::string& text, double& out_normalized) const {
    const auto trimmed = trim_display_text(text);
    if (trimmed.empty()) return false;
    if (param.codec == ScalarCodec::enum_token) {
        auto choice = std::find_if(param.choices.begin(), param.choices.end(), [&](const auto& entry) {
            return equals_ci(entry.token, trimmed);
        });
        if (choice == param.choices.end())
            choice = std::find_if(param.choices.begin(), param.choices.end(), [&](const auto& entry) {
                return equals_ci(entry.label, trimmed);
            });
        if (choice == param.choices.end()) return false;
        out_normalized = normalize(param, ScalarWireValue::from_token(choice->token));
        return true;
    }
    if (param.is_boolean) {
        if (equals_ci(trimmed, "on") || equals_ci(trimmed, "true") || trimmed == "1") { out_normalized = 1.0; return true; }
        if (equals_ci(trimmed, "off") || equals_ci(trimmed, "false") || trimmed == "0") { out_normalized = 0.0; return true; }
        return false;
    }
    const auto& descriptor = slate_parameters[param.parameter_index];
    char* end = nullptr;
    float value = std::strtof(trimmed.c_str(), &end);
    if (end == trimmed.c_str() || !std::isfinite(value)) return false;
    const auto suffix = trim_display_text(end);
    if (descriptor.display_kind[0] == 't') {
        if (equals_ci(suffix, "ms")) value /= SLATE_PARAMETER_MILLISECONDS_PER_SECOND;
        else if (!suffix.empty() && !equals_ci(suffix, "s")) return false;
    } else {
        const auto unit = short_unit_label(param);
        if (unit == "Hz" && (equals_ci(suffix, "kHz") || equals_ci(suffix, "K")))
            value *= hertz_per_kilohertz;
        else if (!suffix.empty() && !equals_ci(suffix, unit)) return false;
    }

    float native = value;
    if (descriptor.display_projection != SLATE_PARAMETER_DISPLAY_NATIVE) {
        if (descriptor.display_projection == SLATE_PARAMETER_DISPLAY_PERCENT)
            value /= SLATE_PARAMETER_PERCENT_PER_UNIT;
        if (!slate_parameter_from_physical(param.parameter_index, value, &native)) return false;
    }
    const double span = param.max_val - param.min_val;
    if (span <= 0.0 || !std::isfinite(native)) return false;
    out_normalized = std::clamp((native - param.min_val) / span, 0.0, 1.0);
    return true;
}

const char* CatalogModel::engine_name(uint8_t engine_index) {
    const auto& selector = slate_parameters[SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE];
    return engine_index < selector.choice_count ? selector.choices[engine_index].label : "Unknown";
}

const char* CatalogModel::confirm_reason_text(wire::ConfirmReason reason) {
    switch (reason) {
    case wire::ConfirmReason::discard_sound: return "Discard unsaved sound edits?";
    case wire::ConfirmReason::discard_project: return "Discard unsaved project edits?";
    case wire::ConfirmReason::overwrite_slot: return "Overwrite occupied library slot?";
    case wire::ConfirmReason::enter_maintenance: return "Stop audio and reboot into Maintenance?";
    case wire::ConfirmReason::discard_capture: return "Discard armed LINEAR capture?";
    default: return "Confirm operation?";
    }
}

} // namespace slate_editor
