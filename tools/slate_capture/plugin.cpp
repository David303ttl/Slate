/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "capture.h"

#include "base/source/fstreamer.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#if defined(_WIN32)
#include "public.sdk/source/common/pluginview.h"
#include <commctrl.h>
#include <cwchar>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>

#if defined(_WIN32)
extern HINSTANCE ghInst;
#endif

namespace slate_capture {
namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;

constexpr FIDString pluginName = SLATE_CAPTURE_NAME;
constexpr ParamID gainId = 0;
constexpr ParamID connectedId = 1;
constexpr ParamID errorsId = 2;
constexpr ParamID queueId = 3;
constexpr ParamID inputLatencyId = 4;
constexpr ParamID burstId = 5;
constexpr ParamID ageId = 6;
constexpr ParamID ageJitterId = 7;
constexpr double errorRange = 1.0e6;
constexpr double latencyRangeMs = 1000.0;
constexpr double burstRange = 65536.0;
constexpr double millisecondsPerSecond = 1000.0;
constexpr float minGainDb = -60.0f;
constexpr float maxGainDb = 12.0f;
constexpr float unityGain = -minGainDb / (maxGainDb - minGainDb);
constexpr float meterDecaySeconds = 0.25f;
constexpr float amplitudeDbFactor = 20.0f;
constexpr std::size_t labelBufferChars = 80;

float gainDb(float normalized) { return minGainDb + normalized * (maxGainDb - minGainDb); }

class Effect final : public SingleComponentEffect {
public:
    static FUnknown* create(void*) { return static_cast<IComponent*>(new Effect); }

    tresult PLUGIN_API initialize(FUnknown* context) override {
        const auto result = SingleComponentEffect::initialize(context);
        if (result != kResultOk)
            return result;
        addEventInput(STR16("Event Input"), 1);
        addAudioOutput(STR16("Output A / Left"), SpeakerArr::kMono);
        addAudioOutput(STR16("Output B / Right"), SpeakerArr::kMono, kAux);
        auto* gain = new RangeParameter(STR16("Output gain"), gainId, STR16("dB"),
                                        minGainDb, maxGainDb, 0.0, 0, ParameterInfo::kCanAutomate);
        gain->setPrecision(1);
        parameters.addParameter(gain);
        parameters.addParameter(STR16("Connected"), nullptr, 1, 0.0, ParameterInfo::kIsReadOnly, connectedId);
        const auto readOnly = [&](const char16* name, ParamID id, const char16* units, double maximum, int32 precision) {
            auto* parameter = new RangeParameter(name, id, units, 0.0, maximum, 0.0, 0, ParameterInfo::kIsReadOnly);
            parameter->setPrecision(precision);
            parameters.addParameter(parameter);
        };
        readOnly(STR16("Buffer errors"), errorsId, STR16(""), errorRange, 0);
        readOnly(STR16("Queue latency"), queueId, STR16("ms"), latencyRangeMs, 3);
        readOnly(STR16("Input latency"), inputLatencyId, STR16("ms"), latencyRangeMs, 3);
        readOnly(STR16("Largest input burst"), burstId, STR16("frames"), burstRange, 0);
        readOnly(STR16("Capture age"), ageId, STR16("ms"), latencyRangeMs, 3);
        readOnly(STR16("Capture age jitter"), ageJitterId, STR16("ms"), latencyRangeMs, 3);
        return kResultOk;
    }

    tresult PLUGIN_API terminate() override {
        capture_.stop();
        return SingleComponentEffect::terminate();
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement*, int32 inputs,
                                         SpeakerArrangement* outputs, int32 count) override {
        return inputs == 0 && count == 2 && outputs && outputs[0] == SpeakerArr::kMono &&
                       outputs[1] == SpeakerArr::kMono
                   ? kResultTrue : kResultFalse;
    }

    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
        const auto result = SingleComponentEffect::setupProcessing(setup);
        if (result == kResultOk)
            supportedRate_.store(setup.sampleRate == sampleRateHz, std::memory_order_relaxed);
        return result;
    }

    tresult PLUGIN_API setActive(TBool active) override {
        if (active && supportedRate())
            capture_.start();
        else
            capture_.request(false);
        return kResultOk;
    }

    tresult PLUGIN_API setProcessing(TBool processing) override {
        resetReader_ = true;
        if (!processing) {
            capture_.request(false);
            leftPeak_.store(0.0f, std::memory_order_relaxed);
            rightPeak_.store(0.0f, std::memory_order_relaxed);
        }
        return kResultOk;
    }

    uint32 PLUGIN_API getTailSamples() override { return kInfiniteTail; }

    tresult PLUGIN_API process(ProcessData& data) override {
        if (data.inputParameterChanges) {
            for (int32 i = 0; i < data.inputParameterChanges->getParameterCount(); ++i) {
                auto* queue = data.inputParameterChanges->getParameterData(i);
                int32 offset;
                ParamValue value;
                if (queue && queue->getParameterId() == gainId && queue->getPointCount() > 0 &&
                    queue->getPoint(queue->getPointCount() - 1, offset, value) == kResultTrue)
                    storeGain(value);
            }
        }
        if (data.numSamples <= 0 || data.numOutputs == 0)
            return kResultOk;
        if (data.symbolicSampleSize != kSample32 || !data.outputs || data.numOutputs > 2)
            return kResultFalse;
        for (int32 i = 0; i < data.numOutputs; ++i) {
            if (data.outputs[i].numChannels != 1)
                return kResultFalse;
            data.outputs[i].silenceFlags = 1;
        }

        const bool live = supportedRate() && data.processMode == kRealtime;
        capture_.request(live);
        const auto frames = static_cast<std::size_t>(data.numSamples);
        const auto gain = normalizedGain();
        if (gain != lastGain_) {
            gainScale_ = std::pow(10.0f, gainDb(gain) / amplitudeDbFactor);
            lastGain_ = gain;
        }
        constexpr std::size_t scratchFrames = 256;
        float leftScratch[scratchFrames];
        float rightScratch[scratchFrames];
        auto channel = [&](int32 index) -> float* {
            if (index >= data.numOutputs || !data.outputs[index].channelBuffers32)
                return nullptr;
            return data.outputs[index].channelBuffers32[0];
        };
        auto* leftOutput = channel(0);
        auto* rightOutput = channel(1);
        if (resetReader_) {
            capture_.render(false, leftScratch, rightScratch, 0, gainScale_);
            resetReader_ = false;
        }
        for (std::size_t offset = 0; offset < frames;) {
            const auto count = leftOutput && rightOutput ? frames - offset : std::min(scratchFrames, frames - offset);
            auto* left = leftOutput ? leftOutput + offset : leftScratch;
            auto* right = rightOutput ? rightOutput + offset : rightScratch;
            const auto produced = capture_.render(live, left, right, count, gainScale_);
            std::fill(left + produced, left + count, 0.0f);
            std::fill(right + produced, right + count, 0.0f);
            const float decay = std::max(0.0f, 1.0f - static_cast<float>(count) / (sampleRateHz * meterDecaySeconds));
            if (meter(left, produced, decay, leftPeak_) && leftOutput)
                data.outputs[0].silenceFlags = 0;
            if (meter(right, produced, decay, rightPeak_) && rightOutput)
                data.outputs[1].silenceFlags = 0;
            offset += count;
        }
        return kResultOk;
    }

    tresult PLUGIN_API getState(IBStream* state) override {
        if (!state)
            return kInvalidArgument;
        IBStreamer stream(state, kLittleEndian);
        return stream.writeFloat(normalizedGain()) ? kResultOk : kResultFalse;
    }

    tresult PLUGIN_API setState(IBStream* state) override { return setComponentState(state); }

    tresult PLUGIN_API setComponentState(IBStream* state) override {
        if (!state)
            return kInvalidArgument;
        IBStreamer stream(state, kLittleEndian);
        float gain;
        if (!stream.readFloat(gain) || !std::isfinite(gain))
            return kResultFalse;
        return setParamNormalized(gainId, std::clamp(gain, 0.0f, 1.0f));
    }

    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue value) override {
        const auto result = SingleComponentEffect::setParamNormalized(id, value);
        if (result == kResultOk && id == gainId)
            storeGain(value);
        return result;
    }

    ParamValue PLUGIN_API getParamNormalized(ParamID id) override {
        if (id == connectedId)
            return status() == Capture::Status::connected ? 1.0 : 0.0;
        if (id == errorsId)
            return std::min(1.0, capture_.errors() / errorRange);
        if (id == queueId)
            return std::min(1.0, capture_.queueFrames() * millisecondsPerSecond / sampleRateHz / latencyRangeMs);
        if (id == inputLatencyId)
            return std::min(1.0, capture_.inputLatencySeconds() * millisecondsPerSecond / latencyRangeMs);
        if (id == burstId)
            return std::min(1.0, capture_.largestBurstFrames() / burstRange);
        if (id == ageId)
            return std::clamp(capture_.ageSeconds() * millisecondsPerSecond / latencyRangeMs, 0.0, 1.0);
        if (id == ageJitterId)
            return std::clamp(capture_.ageJitterSeconds() * millisecondsPerSecond / latencyRangeMs, 0.0, 1.0);
        return SingleComponentEffect::getParamNormalized(id);
    }

    IPlugView* PLUGIN_API createView(FIDString name) override;

    bool supportedRate() const noexcept { return supportedRate_.load(std::memory_order_relaxed); }
    float normalizedGain() const noexcept { return gain_.load(std::memory_order_relaxed); }
    float leftPeak() const noexcept { return leftPeak_.load(std::memory_order_relaxed); }
    float rightPeak() const noexcept { return rightPeak_.load(std::memory_order_relaxed); }
    Capture::Status status() const noexcept { return capture_.status(); }
    std::uint32_t errors() const noexcept { return capture_.errors(); }

private:
    static bool meter(const float* audio, std::size_t frames, float decay, std::atomic<float>& stored) {
        float peak = 0.0f;
        for (std::size_t i = 0; i < frames; ++i)
            peak = std::max(peak, std::abs(audio[i]));
        stored.store(std::max(peak, stored.load(std::memory_order_relaxed) * decay), std::memory_order_relaxed);
        return peak != 0.0f;
    }

    void storeGain(ParamValue value) noexcept {
        if (std::isfinite(value))
            gain_.store(static_cast<float>(std::clamp(value, 0.0, 1.0)), std::memory_order_relaxed);
    }

    static_assert(std::atomic<float>::is_always_lock_free);
    Capture capture_;
    std::atomic<bool> supportedRate_{false};
    std::atomic<float> gain_{unityGain};
    std::atomic<float> leftPeak_{0.0f};
    std::atomic<float> rightPeak_{0.0f};
    float lastGain_ = unityGain;
    float gainScale_ = 1.0f;
    bool resetReader_ = true;
};

#if defined(_WIN32)
const ViewRect editorRect{0, 0, 332, 170};
constexpr UINT_PTR refreshTimer = 1;
constexpr UINT refreshMs = 50;
constexpr int sliderSteps = 720;
constexpr int meterSteps = 100;

class Editor final : public CPluginView {
public:
    explicit Editor(Effect& effect) : CPluginView(&editorRect), effect_(&effect) {}
    ~Editor() override { removed(); }

    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
        return type && std::strcmp(type, kPlatformTypeHWND) == 0 ? kResultTrue : kResultFalse;
    }

    tresult PLUGIN_API attached(void* parent, FIDString type) override {
        if (!parent || window_ || isPlatformTypeSupported(type) != kResultTrue)
            return kResultFalse;
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_PROGRESS_CLASS};
        if (!InitCommonControlsEx(&controls))
            return kResultFalse;
        window_ = CreateWindowExW(0, L"STATIC", nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                  0, 0, editorRect.getWidth(), editorRect.getHeight(),
                                  static_cast<HWND>(parent), nullptr, ghInst, nullptr);
        if (!window_)
            return kResultFalse;
        status_ = child(L"STATIC", L"", 16, 14, 300, 21);
        child(L"STATIC", L"L", 16, 46, 14, 17);
        child(L"STATIC", L"R", 16, 67, 14, 17);
        left_ = child(PROGRESS_CLASSW, L"", 34, 48, 282, 12);
        right_ = child(PROGRESS_CLASSW, L"", 34, 69, 282, 12);
        gain_ = child(L"STATIC", L"", 16, 93, 300, 18);
        slider_ = child(TRACKBAR_CLASSW, L"", 10, 111, 311, 27, TBS_NOTICKS | WS_TABSTOP);
        errors_ = child(L"STATIC", L"", 16, 142, 300, 20);
        if (!status_ || !left_ || !right_ || !gain_ || !slider_ || !errors_ ||
            !SetWindowSubclass(window_, windowEvent, refreshTimer, reinterpret_cast<DWORD_PTR>(this)) ||
            !SetTimer(window_, refreshTimer, refreshMs, nullptr)) {
            removed();
            return kResultFalse;
        }
        SendMessageW(slider_, TBM_SETRANGE, TRUE, MAKELPARAM(0, sliderSteps));
        refresh();
        return CPluginView::attached(parent, type);
    }

    tresult PLUGIN_API removed() override {
        if (window_) {
            KillTimer(window_, refreshTimer);
            RemoveWindowSubclass(window_, windowEvent, refreshTimer);
            DestroyWindow(window_);
            window_ = nullptr;
        }
        return CPluginView::removed();
    }

private:
    HWND child(const wchar_t* type, const wchar_t* label, int x, int y, int width, int height, DWORD style = 0) {
        const auto control = CreateWindowExW(0, type, label, WS_CHILD | WS_VISIBLE | style,
                                             x, y, width, height, window_, nullptr, ghInst, nullptr);
        if (control)
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return control;
    }

    static LRESULT CALLBACK windowEvent(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                        UINT_PTR, DWORD_PTR context) {
        auto& editor = *reinterpret_cast<Editor*>(context);
        if (message == WM_TIMER && wParam == refreshTimer) {
            editor.refresh();
            return 0;
        }
        if (message == WM_HSCROLL && reinterpret_cast<HWND>(lParam) == editor.slider_) {
            editor.changeGain();
            return 0;
        }
        if (message == WM_NCDESTROY)
            editor.window_ = nullptr;
        return DefSubclassProc(window, message, wParam, lParam);
    }

    void changeGain() {
        const auto position = SendMessageW(slider_, TBM_GETPOS, 0, 0);
        const auto value = static_cast<ParamValue>(position) / sliderSteps;
        if (std::lround(effect_->normalizedGain() * sliderSteps) == position)
            return;
        effect_->beginEdit(gainId);
        effect_->setParamNormalized(gainId, value);
        effect_->performEdit(gainId, value);
        effect_->endEdit(gainId);
        refresh();
    }

    static int meterPosition(float peak) {
        constexpr float floorDb = -60.0f;
        const auto db = peak > 0.0f ? amplitudeDbFactor * std::log10(peak) : floorDb;
        return static_cast<int>(std::clamp(1.0f - db / floorDb, 0.0f, 1.0f) * meterSteps);
    }

    const wchar_t* statusText() const {
        static const auto rateText = std::to_wstring(sampleRateHz / 1000) + L" kHz";
        static const auto wrongRateText = L"Set the DAW audio device to " + rateText;
        static const auto connectedText = L"Slate connected · " + rateText + L" / " + std::to_wstring(sampleBits) + L"-bit";
        if (!effect_->supportedRate())
            return wrongRateText.c_str();
        switch (effect_->status()) {
        case Capture::Status::connected: return connectedText.c_str();
        case Capture::Status::busy: return L"Slate is in use by another instance";
        case Capture::Status::ambiguous: return L"Multiple Slate USB inputs found";
        case Capture::Status::unavailable: return L"Slate USB input unavailable";
        case Capture::Status::waiting: return L"Waiting for Slate USB Audio";
        case Capture::Status::idle: return L"Waiting for DAW audio processing";
        }
        return L"";
    }

    static void updateLabel(HWND label, const wchar_t* text) {
        wchar_t current[labelBufferChars]{};
        GetWindowTextW(label, current, static_cast<int>(std::size(current)));
        if (std::wcscmp(current, text) != 0)
            SetWindowTextW(label, text);
    }

    void refresh() {
        updateLabel(status_, statusText());
        SendMessageW(left_, PBM_SETPOS, meterPosition(effect_->leftPeak()), 0);
        SendMessageW(right_, PBM_SETPOS, meterPosition(effect_->rightPeak()), 0);
        const auto gain = effect_->normalizedGain();
        SendMessageW(slider_, TBM_SETPOS, TRUE, std::lround(gain * sliderSteps));
        wchar_t label[labelBufferChars];
        std::swprintf(label, std::size(label), L"Output gain  %+.1f dB", gainDb(gain));
        updateLabel(gain_, label);
        std::swprintf(label, std::size(label), L"Buffer errors  %u", effect_->errors());
        updateLabel(errors_, label);
    }

    IPtr<Effect> effect_;
    HWND window_ = nullptr;
    HWND status_ = nullptr;
    HWND left_ = nullptr;
    HWND right_ = nullptr;
    HWND gain_ = nullptr;
    HWND slider_ = nullptr;
    HWND errors_ = nullptr;
};

IPlugView* PLUGIN_API Effect::createView(FIDString name) {
    return name && std::strcmp(name, ViewType::kEditor) == 0 ? new Editor(*this) : nullptr;
}
#else
IPlugView* PLUGIN_API Effect::createView(FIDString) {
    return nullptr;
}
#endif

} // namespace
} // namespace slate_capture

using namespace Steinberg;
using namespace Steinberg::Vst;

BEGIN_FACTORY("David303ttl", "", "", PFactoryInfo::kUnicode)
DEF_CLASS2(INLINE_UID(0x15CC70FA, 0x820145E1, 0xB173B9A5, 0x4F39A19E),
           PClassInfo::kManyInstances, kVstAudioEffectClass, slate_capture::pluginName, 0,
           PlugType::kInstrumentSynth, SLATE_CAPTURE_VERSION, kVstVersionString, slate_capture::Effect::create)
END_FACTORY
