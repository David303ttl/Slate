/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "catalog_model.h"
#include "connection_owner.h"
#include "editor_catalog.h"
#include "editor_catalog_embedded.h"
#include "editor_view.h"

#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace slate_editor {
namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;

constexpr FIDString kPluginName = "Slate Editor";
constexpr uint32_t kStateMagic = 0x534C4531u;
constexpr uint32_t kStateVersion = 1u;

const FUID kEditorClassId(0x6B4C8F21u, 0x3E9A4B72u, 0x91D54C83u, 0x534C4154u);

const CatalogModel& shared_catalog() {
    static CatalogModel model = [] {
        CatalogModel m;
        std::array<uint8_t, 32> expected{};
        std::memcpy(expected.data(), slate::editor_catalog::sha256, 32u);
        const std::string json(reinterpret_cast<const char*>(kEmbeddedEditorCatalogJson),
                               kEmbeddedEditorCatalogJsonSize);
        (void)m.load_json(json, &expected);
        return m;
    }();
    return model;
}

constexpr int32 kString128Chars = static_cast<int32>(sizeof(String128) / sizeof(TChar));
constexpr TChar kFirstNonAsciiChar = 0x80;

void copy_utf8_to_str128(const std::string& src, String128 dst) {
    UString(dst, kString128Chars).fromAscii(src.c_str());
}

std::string str128_to_utf8(const TChar* src) {
    std::string out;
    if (!src) return out;
    for (int32 i = 0; i < kString128Chars && src[i] != 0; ++i)
        out.push_back(src[i] < kFirstNonAsciiChar ? static_cast<char>(src[i]) : '?');
    return out;
}

class CatalogParameter final : public Parameter {
public:
    CatalogParameter(const CatalogModel& catalog, const AutomationLane& lane, uint8_t initial_engine,
                     ConnectionOwner& owner)
        : catalog_(catalog), lane_(lane), owner_(owner) {
        info.id = lane.vst_param_id;
        info.unitId = lane.unit_id;
        info.defaultNormalizedValue = 0.0;
        apply_engine(initial_engine);
    }

    void apply_engine(uint8_t engine_index) {
        copy_utf8_to_str128(lane_.title_for_engine(engine_index), info.title);
        copy_utf8_to_str128(lane_.title_for_engine(engine_index), info.shortTitle);
        info.units[0] = 0;
        const uint16_t addr = lane_.address_for_engine(engine_index);
        active_param_ = addr == AutomationLane::kUnusedAddress ? nullptr : catalog_.find_by_address(addr);
        if (active_param_) {
            info.stepCount = catalog_.step_count(bounded());
            info.flags = ParameterInfo::kCanAutomate;
        } else {
            info.stepCount = 0;
            info.flags = ParameterInfo::kIsReadOnly;
        }
    }

    void toString(ParamValue normValue, String128 string) const override {
        if (!active_param_) {
            copy_utf8_to_str128("--", string);
            return;
        }
        copy_utf8_to_str128(catalog_.format_normalized(bounded(), normValue), string);
    }

    bool refresh_bounds() {
        if (!active_param_ || !active_param_->follows_bank()) return false;
        const int32_t steps = catalog_.step_count(bounded());
        if (steps == info.stepCount) return false;
        info.stepCount = steps;
        return true;
    }

    bool fromString(const TChar* string, ParamValue& normValue) const override {
        if (!active_param_) return false;
        double parsed = 0.0;
        if (!catalog_.parse_display_value(bounded(), str128_to_utf8(string), parsed)) return false;
        normValue = parsed;
        return true;
    }

private:
    CatalogParam bounded() const {
        return active_param_->follows_bank() ? owner_.frame_bounded_param(*active_param_, lane_.target) : *active_param_;
    }

    const CatalogModel& catalog_;
    const AutomationLane& lane_;
    ConnectionOwner& owner_;
    const CatalogParam* active_param_{nullptr};
};

class EditorEffect final : public SingleComponentEffect {
public:
    static FUnknown* create(void*) { return static_cast<IComponent*>(new EditorEffect()); }

    tresult PLUGIN_API initialize(FUnknown* context) override {
        const auto res = SingleComponentEffect::initialize(context);
        if (res != kResultOk) return res;
        addEventInput(STR16("Event In"), 1);
        addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);

        const auto& cat = shared_catalog();
        for (const auto& u : cat.unit_defs()) {
            UnitInfo uinfo{};
            uinfo.id = u.unit_id;
            uinfo.parentUnitId = u.parent_id;
            copy_utf8_to_str128(u.name, uinfo.name);
            uinfo.programListId = kNoProgramListId;
            addUnit(new Unit(uinfo));
        }

        owner_ = &ConnectionOwner::shared(cat);
        for (const auto& lane : cat.automation_lanes())
            parameters.addParameter(new CatalogParameter(cat, lane, 0u, *owner_));

        channel_ = owner_->register_client();
        return kResultOk;
    }

    tresult PLUGIN_API terminate() override {
        if (owner_ && channel_) {
            owner_->unregister_client(channel_);
            channel_.reset();
        }
        return SingleComponentEffect::terminate();
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement*, int32 numIns,
                                          SpeakerArrangement* outputs, int32 numOuts) override {
        if (numIns == 0 && numOuts == 1 && outputs && outputs[0] == SpeakerArr::kStereo)
            return kResultTrue;
        return kResultFalse;
    }

    tresult PLUGIN_API setParamNormalized(ParamID tag, ParamValue value) override {
        const auto res = SingleComponentEffect::setParamNormalized(tag, value);
        if (res == kResultOk && !syncing_from_device_ && owner_)
            owner_->enqueue_ui_automation(tag, value);
        return res;
    }

    tresult PLUGIN_API process(ProcessData& data) override {
        if (data.inputParameterChanges && channel_) {
            const int32 count = data.inputParameterChanges->getParameterCount();
            bool pushed = false;
            for (int32 i = 0; i < count; ++i) {
                if (auto* q = data.inputParameterChanges->getParameterData(i)) {
                    const int32 pts = q->getPointCount();
                    if (pts > 0) {
                        int32 offset = 0;
                        ParamValue val = 0.0;
                        if (q->getPoint(pts - 1, offset, val) == kResultOk) {
                            (void)channel_->automation_queue.push({q->getParameterId(), val});
                            pushed = true;
                        }
                    }
                }
            }
            if (pushed && owner_) owner_->wake_worker();
        }

        if (data.numOutputs > 0 && data.numSamples > 0) {
            auto& bus = data.outputs[0];
            bus.silenceFlags = (1ULL << static_cast<uint64>(bus.numChannels)) - 1ULL;
            for (int32 ch = 0; ch < bus.numChannels; ++ch) {
                if (float* out = bus.channelBuffers32[ch])
                    std::memset(out, 0, static_cast<size_t>(data.numSamples) * sizeof(float));
            }
        }
        return kResultOk;
    }

    tresult PLUGIN_API getState(IBStream* state) override {
        if (!state) return kInvalidArgument;
        IBStreamer s(state, kLittleEndian);
        s.writeInt32(static_cast<int32>(kStateMagic));
        s.writeInt32(static_cast<int32>(kStateVersion));
        std::array<std::vector<uint8_t>, 2> blobs{};
        if (owner_) {
            const auto snap = owner_->snapshot();
            blobs = snap.synced_program_slpo;
        }
        {
            std::lock_guard<std::mutex> lock(daw_state_mutex_);
            for (size_t t = 0; t < 2u; ++t)
                if (blobs[t].empty() && !daw_saved_slpo_[t].empty()) blobs[t] = daw_saved_slpo_[t];
        }
        for (size_t t = 0; t < 2u; ++t) {
            s.writeInt32(static_cast<int32>(blobs[t].size()));
            if (!blobs[t].empty()) s.writeRaw(blobs[t].data(), static_cast<int32>(blobs[t].size()));
        }
        return kResultOk;
    }

    tresult PLUGIN_API setState(IBStream* state) override {
        if (!state) return kInvalidArgument;
        IBStreamer s(state, kLittleEndian);
        int32 magic = 0, version = 0;
        if (!s.readInt32(magic) || !s.readInt32(version) ||
            static_cast<uint32_t>(magic) != kStateMagic || static_cast<uint32_t>(version) != kStateVersion)
            return kResultOk;
        std::array<std::vector<uint8_t>, 2> blobs{};
        for (size_t t = 0; t < 2u; ++t) {
            int32 len = 0;
            if (!s.readInt32(len) || len < 0 || static_cast<uint32_t>(len) > wire::program_transfer_max_bytes)
                return kResultFalse;
            if (len > 0) {
                blobs[t].resize(static_cast<size_t>(len));
                if (s.readRaw(blobs[t].data(), len) != len) return kResultFalse;
            }
        }
        std::lock_guard<std::mutex> lock(daw_state_mutex_);
        daw_saved_slpo_ = std::move(blobs);
        return kResultOk;
    }

    void sync_vst_parameters_from_snapshot() {
        if (!owner_) return;
        const auto snap = owner_->snapshot();
        if (!snap.has_live) return;
        const auto& cat = shared_catalog();
        bool engines_changed = false;
        bool bounds_changed = false;
        for (uint8_t t = 0u; t < 2u; ++t) {
            if (last_engines_[t] != snap.live.timbre[t].active_engine) {
                last_engines_[t] = snap.live.timbre[t].active_engine;
                engines_changed = true;
            }
        }
        for (const auto& lane : cat.automation_lanes()) {
            const uint8_t eng = (lane.target == wire::Target::a || lane.target == wire::Target::b)
                ? last_engines_[lane.timbre] : 0u;
            const uint16_t addr = lane.address_for_engine(eng);
            if (auto* param = static_cast<CatalogParameter*>(parameters.getParameter(lane.vst_param_id))) {
                if (engines_changed && lane.dynamic_engine_slot)
                    param->apply_engine(eng);
                if (addr != AutomationLane::kUnusedAddress) {
                    auto it = snap.values.find({lane.target, addr});
                    const auto* cp = cat.find_by_address(addr);
                    if (it != snap.values.end() && cp) {
                        bounds_changed |= param->refresh_bounds();
                        const double norm = cp->follows_bank()
                            ? cat.normalize(frame_bounded_param(snap, *cp, lane.target), it->second)
                            : cat.normalize(*cp, it->second);
                        syncing_from_device_ = true;
                        setParamNormalized(lane.vst_param_id, norm);
                        syncing_from_device_ = false;
                    }
                }
            }
        }
        if ((engines_changed || bounds_changed) && componentHandler)
            componentHandler->restartComponent(kParamTitlesChanged | (bounds_changed ? kParamValuesChanged : 0));
    }

    IPlugView* PLUGIN_API createView(FIDString name) override {
        if (!name || std::strcmp(name, ViewType::kEditor) != 0 || !owner_) return nullptr;
        DawRestoreSource src{};
        src.has_saved_programs = [this] {
            std::lock_guard<std::mutex> lock(daw_state_mutex_);
            return !daw_saved_slpo_[0].empty() || !daw_saved_slpo_[1].empty();
        };
        src.saved_programs = [this] {
            std::lock_guard<std::mutex> lock(daw_state_mutex_);
            return daw_saved_slpo_;
        };
        src.on_sync_vst_params = [this] { sync_vst_parameters_from_snapshot(); };
        return new EditorView(*owner_, shared_catalog(), std::move(src));
    }

private:
    ConnectionOwner* owner_{nullptr};
    std::shared_ptr<ClientChannel> channel_;
    std::array<uint8_t, slate::voice_allocation_timbre_count> last_engines_{
        static_cast<uint8_t>(slate::EngineId::unbound),
        static_cast<uint8_t>(slate::EngineId::unbound),
    };
    bool syncing_from_device_{false};
    std::mutex daw_state_mutex_;
    std::array<std::vector<uint8_t>, slate::voice_allocation_timbre_count> daw_saved_slpo_{};
};

} // namespace
} // namespace slate_editor

#ifndef SLATE_EDITOR_VERSION
#define SLATE_EDITOR_VERSION "0.1.1"
#endif

BEGIN_FACTORY("David303ttl", "https://github.com/David303ttl/Slate", "", PFactoryInfo::kUnicode)
    DEF_CLASS2(INLINE_UID_FROM_FUID(slate_editor::kEditorClassId),
               PClassInfo::kManyInstances,
               kVstAudioEffectClass,
               slate_editor::kPluginName,
               Steinberg::Vst::kDistributable,
               Steinberg::Vst::PlugType::kInstrumentSynth,
               SLATE_EDITOR_VERSION,
               kVstVersionString,
               slate_editor::EditorEffect::create)
END_FACTORY
