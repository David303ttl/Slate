/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
// Resident banks through control staging, publication and the production engines.
#include "host_test.h"
#include "fm_engine.h"
#include "parameter_controls.h"
#include "production_engines.h"
#include "shared_pitch.h"
#include "wavetable_engine.h"
#include "wavetable_test_banks.h"
#include <array>
#include <cassert>
#include <cstring>
#include <memory>
#include <vector>

namespace {
using namespace slate;
using test::resident_set;
constexpr uint16_t block_frames = SLATE_AUDIO_BLOCK_FRAMES;
using Output = std::vector<float>;

slate_parameter_value whole(int32_t number) {
    slate_parameter_value value{};
    value.discrete = number;
    return value;
}
slate_parameter_value real(float number) {
    slate_parameter_value value{};
    value.continuous = number;
    return value;
}

// A SINGLE file's selected cycle.
WavetableBank cycle(const test::ResidentBank& bank, uint8_t frame, uint8_t frames) {
    auto view = bank.view();
    view.source_frame = frame;
    view.source_frames = frames;
    return view;
}

struct Rig {
    std::unique_ptr<SynthesisKernel> kernel = std::make_unique<SynthesisKernel>();
    std::unique_ptr<ControlPublication> controls = std::make_unique<ControlPublication>();
    const EngineRegistryEntry* engine{};
    uint32_t start{};

    Rig() {
        kernel->initialize();
        controls->initialize();
    }
    std::array<slate_parameter_value, SLATE_ENGINE_PARAMETER_MAX_COUNT> defaults(EngineId id) const {
        std::array<slate_parameter_value, SLATE_ENGINE_PARAMETER_MAX_COUNT> values{};
        assert(generated_defaults(*ProductionEngineSet::find(id), values.data()));
        return values;
    }
    ControlStageStatus bind(EngineId id, const slate_parameter_value* values, const WavetableSet* banks) {
        engine = ProductionEngineSet::find(id);
        if (kernel->bound_engine(0) == EngineId::unbound) assert(kernel->request_binding(0, id) == CoreStatus::applied);
        return controls->stage(0, *engine, values, engine->parameter_layout->count, nullptr, nullptr, 0, banks);
    }
    ControlStageStatus edit(uint32_t parameter, slate_parameter_value value, const WavetableSet* banks = nullptr) {
        uint8_t mask = 0;
        const auto slot = bank_selection_slot(*engine->banks, parameter);
        if (slot != no_engine_bank && kernel->bank_transition_active(0, static_cast<uint8_t>(slot)))
            mask = bank_slot_mask(static_cast<uint8_t>(slot));
        return controls->stage_parameter(0, *engine, parameter, value, nullptr, nullptr, mask, banks);
    }
    // A note is admitted inside a prepared block.
    void note(Output& output) {
        prepare();
        const TimedEngineNoteAction action{{kernel->bound_generation(0), EngineActionKind::note_on, StepKind::none,
                                            SharedPitchService::from_key(48), 100, 0, 0}, 0};
        assert(kernel->admit_note(0, action, block_frames).status == CoreStatus::applied);
        render(output);
    }
    void prepare() { kernel->prepare_block(*controls, block_frames, {}, start); }
    void render(Output& output) {
        float a[block_frames]{}, b[block_frames]{};
        const bool sounding = kernel->render_block(a, b, block_frames, {block_frames, 0, start});
        assert(sounding == (kernel->member_count(0) != 0));
        start += block_frames;
        output.insert(output.end(), a, a + block_frames);
    }
    void block(Output& output) {
        prepare();
        render(output);
    }
    const PreparedSoundControls& prepared() const { return controls->active(0)->prepared; }
    uint8_t range(uint32_t parameter) const {
        return selected_bank_frames(*engine->banks, prepared(), parameter);
    }
};

SLATE_TEST(publication) {
    const auto sweep = test::stepped_bank(3, true), other = test::stepped_bank(4, true, 900),
        replaced = test::stepped_bank(4, true, -700), fifth = test::stepped_bank(9, false, 10),
        last = test::stepped_bank(9, false, 2000);
    Rig rig;
    Output output;
    const auto values = rig.defaults(EngineId::wavetable);
    assert(rig.bind(EngineId::wavetable, values.data(), nullptr) == ControlStageStatus::bank_unresolved);
    const auto misnumbered = resident_set({sweep.view(), sweep.view()});
    assert(rig.bind(EngineId::wavetable, values.data(), &misnumbered) == ControlStageStatus::invalid_value);
    assert(rig.bind(EngineId::wavetable, values.data(), &test::default_wavetable_set()) == ControlStageStatus::staged);
    rig.block(output);
    rig.note(output);
    rig.block(output);
    assert(rig.kernel->banks_settled(*rig.controls));

    // Number, kind, range and PCM change together at the block that adopts the set.
    const auto current = rig.prepared();
    const auto initial = *prepared_bank(wavetable_bank_fields, current, 1);
    auto set = resident_set({cycle(fifth, 1, 12), initial});
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC1_BANK, whole(9)) == ControlStageStatus::bank_unresolved);
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC1_BANK, whole(9), &set) == ControlStageStatus::staged);
    assert(rig.range(SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME) == 0 && !rig.kernel->banks_settled(*rig.controls));
    rig.prepare();
    assert(rig.range(SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME) == 12 && rig.range(SLATE_PARAMETER_ENGINE_WT_OSC2_FRAME) == 0);
    assert(rig.kernel->bank_transition_active(0, 0) && !rig.kernel->bank_transition_active(0, 1) &&
           !rig.kernel->banks_settled(*rig.controls));
    // One transition per oscillator at a time; the companion stays available.
    const auto next = resident_set({cycle(last, 12, 12), initial});
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME, whole(32), &next) == ControlStageStatus::bank_busy);
    const auto companion = resident_set({cycle(fifth, 1, 12), sweep.view()});
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC2_BANK, whole(3), &companion) == ControlStageStatus::staged);
    rig.render(output);
    rig.block(output);
    assert(rig.kernel->banks_settled(*rig.controls));

    // An authored frame past the bank plays the last one; frames with equal resident content need no load.
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME, whole(7)) == ControlStageStatus::bank_unresolved);
    const auto clamped = resident_set({cycle(last, 12, 12), sweep.view()});
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME, whole(20), &clamped) == ControlStageStatus::staged);
    rig.block(output);
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME, whole(31)) == ControlStageStatus::staged);
    rig.block(output);
    assert(control_parameter(rig.controls->active(0)->view(), SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME)->discrete == 31);

    // POS is inactive on SINGLE and FRM on MORPH; both keep their authored values without a load.
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC1_POSITION, real(.5f)) == ControlStageStatus::staged);
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC2_FRAME, whole(9)) == ControlStageStatus::staged);
    rig.block(output);

    // Another file under the same number is a change although every value is equal.
    const auto fourth = resident_set({cycle(last, 12, 12), other.view()});
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC2_BANK, whole(4), &fourth) == ControlStageStatus::staged);
    rig.block(output);
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC2_BANK, whole(4), &fourth) == ControlStageStatus::unchanged);
    const auto reloaded = resident_set({cycle(last, 12, 12), replaced.view()});
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC2_BANK, whole(4), &reloaded) == ControlStageStatus::staged);
    // A value edited and returned before publication keeps the replacement pending.
    const float level = control_parameter(rig.controls->active(0)->view(),
                                          SLATE_PARAMETER_ENGINE_WT_OSC2_LEVEL)->continuous;
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC2_LEVEL, real(level == .5f ? .25f : .5f)) == ControlStageStatus::staged);
    assert(rig.edit(SLATE_PARAMETER_ENGINE_WT_OSC2_LEVEL, real(level)) == ControlStageStatus::staged);
    rig.prepare();
    assert(prepared_bank(wavetable_bank_fields, rig.prepared(), 1)->pcm == replaced.view().pcm);
    // The muted lane adopts directly and the unedited one keeps playing.
    assert(!rig.kernel->bank_transition_active(0, 1) && !rig.kernel->bank_transition_active(0, 0));
    rig.render(output);
}

// Controls reached through coalesced edits equal a full preparation of the same values and banks.
SLATE_TEST(reuse_matches_full_preparation) {
    const auto sweep = test::stepped_bank(3, true), single = test::stepped_bank(9, false, 10);
    const auto set = resident_set({cycle(single, 5, 8), sweep.view()});
    const auto first = resident_set({cycle(single, 5, 8), test::default_wavetable_set().banks[1]});
    Rig edited;
    Output output;
    auto values = edited.defaults(EngineId::wavetable);
    assert(edited.bind(EngineId::wavetable, values.data(), &test::default_wavetable_set()) == ControlStageStatus::staged);
    edited.block(output);
    Rig full;
    assert(full.bind(EngineId::wavetable, values.data(), &test::default_wavetable_set()) == ControlStageStatus::staged);
    full.block(output);
    assert(edited.edit(SLATE_PARAMETER_ENGINE_WT_OSC1_FRAME, whole(5)) == ControlStageStatus::staged);
    assert(edited.edit(SLATE_PARAMETER_ENGINE_WT_OSC1_BANK, whole(9), &first) == ControlStageStatus::staged);
    assert(edited.edit(SLATE_PARAMETER_ENGINE_WT_OSC2_POSITION, real(.25f)) == ControlStageStatus::staged);
    assert(edited.edit(SLATE_PARAMETER_ENGINE_WT_OSC2_BANK, whole(3), &set) == ControlStageStatus::staged);
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_BANK] = whole(9);
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC1_FRAME] = whole(5);
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_BANK] = whole(3);
    values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_POSITION] = real(.25f);
    assert(full.bind(EngineId::wavetable, values.data(), &set) == ControlStageStatus::staged);
    const auto* a = edited.controls->pending(0);
    const auto* b = full.controls->pending(0);
    assert(a->generation == b->generation && std::memcmp(a->values, b->values, sizeof(a->values)) == 0);
    const auto& left = wavetable_prepared(a->prepared);
    const auto& right = wavetable_prepared(b->prepared);
    for (uint8_t i = 0; i < wavetable_oscillator_count; ++i) {
        const auto &x = left.source.oscillators[i], &y = right.source.oscillators[i];
        assert(x.bank.pcm == y.bank.pcm && x.bank.same_sound(y.bank) && x.bank.number == y.bank.number &&
               x.bank.source_frame == y.bank.source_frame && x.bank.source_frames == y.bank.source_frames);
        assert(x.position == y.position && x.level == y.level && x.start_phase == y.start_phase &&
               x.phase_warp == y.phase_warp && x.warp_mode == y.warp_mode);
        assert(left.tuning[i] == right.tuning[i] && left.pitch_offset[i] == right.pitch_offset[i]);
    }
    assert(left.source.fm_depth == right.source.fm_depth && left.source.ring_mod == right.source.ring_mod);
}

// Once the banks settle, overwriting a replaced buffer leaves the output bit-identical.
SLATE_TEST(retired_buffers_are_unread) {
    const auto play = [](bool recycle) {
        auto first = test::stepped_bank(0, true), second = test::stepped_bank(5, true, 1500),
            moved = test::stepped_bank(5, true, 1500), single = test::stepped_bank(6, false, 400);
        Rig rig;
        Output output;
        auto values = rig.defaults(EngineId::wavetable);
        values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_OSC2_LEVEL] = real(.7f);
        values[SLATE_ENGINE_PARAMETER_WAVETABLE_ENGINE_WT_FM_DEPTH] = real(1.5f);
        const auto start = resident_set({first.view(), first.view()});
        assert(rig.bind(EngineId::wavetable, values.data(), &start) == ControlStageStatus::staged);
        rig.block(output);
        rig.note(output);
        for (unsigned i = 0; i < 4; ++i) rig.block(output);
        const auto adopt = [&](uint32_t parameter, int32_t value, const WavetableSet& set, test::ResidentBank* retired) {
            assert(rig.edit(parameter, whole(value), &set) == ControlStageStatus::staged);
            unsigned blocks = 0;
            do { rig.block(output); ++blocks; } while (!rig.kernel->banks_settled(*rig.controls));
            assert(blocks == 1);
            if (recycle && retired) retired->recycle();
            for (unsigned i = 0; i < 3; ++i) rig.block(output);
        };
        adopt(SLATE_PARAMETER_ENGINE_WT_OSC1_BANK, 5, resident_set({second.view(), first.view()}), nullptr);
        // The unedited lane moves to its copy in the new pair while the edited one fades.
        adopt(SLATE_PARAMETER_ENGINE_WT_OSC2_BANK, 6, resident_set({moved.view(), single.view()}), &first);
        if (recycle) second.recycle();
        for (unsigned i = 0; i < 4; ++i) rig.block(output);
        return output;
    };
    const auto steady = play(false);
    assert(steady == play(true));
    float peak = 0;
    for (const float sample : steady) peak = sample > peak ? sample : peak;
    assert(peak > 0.001f);
}

// An operator follows its WT reference: unresolved needs a set, missing is silent, MORPH is refused.
SLATE_TEST(fm_references) {
    Rig rig;
    Output output;
    auto values = rig.defaults(EngineId::fm);
    const auto number = values[SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_BANK].discrete;
    const auto single = test::stepped_bank(number, false), sweep = test::stepped_bank(number, true);
    WavetableBank missing{};
    missing.number = number;
    missing.resolved = true;
    assert(rig.bind(EngineId::fm, values.data(), nullptr) == ControlStageStatus::staged);
    rig.block(output);
    const auto waveform = whole(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM_WT);
    assert(rig.edit(SLATE_PARAMETER_ENGINE_FM_OP1_BANK, whole(number)) == ControlStageStatus::unchanged);
    assert(rig.edit(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM, waveform) == ControlStageStatus::bank_unresolved);
    const auto wrong = resident_set({sweep.view()}), absent = resident_set({missing}), set = resident_set({single.view()});
    assert(rig.edit(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM, waveform, &wrong) == ControlStageStatus::invalid_value);
    assert(rig.edit(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM, waveform, &absent) == ControlStageStatus::staged);
    rig.block(output);
    assert(!fm_prepared(rig.prepared()).banks[0].pcm && rig.range(SLATE_PARAMETER_ENGINE_FM_OP1_FRAME) == 0);
    // Established absence survives unrelated edits.
    assert(rig.edit(SLATE_PARAMETER_ENGINE_FM_OP1_LEVEL, real(.5f)) == ControlStageStatus::staged);
    rig.block(output);
    assert(rig.edit(SLATE_PARAMETER_ENGINE_FM_OP1_BANK, whole(number), &set) == ControlStageStatus::staged);
    rig.block(output);
    assert(fm_prepared(rig.prepared()).banks[0].pcm && rig.range(SLATE_PARAMETER_ENGINE_FM_OP1_FRAME) == 1);
    assert(rig.kernel->banks_settled(*rig.controls));
    assert(rig.edit(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM, whole(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM_WT - 1)) ==
           ControlStageStatus::staged);
    rig.block(output);
    assert(!fm_prepared(rig.prepared()).banks[0].pcm && !fm_prepared(rig.prepared()).banks[0].resolved);
}

// Replacing the sound fades the old engine from its own banks and never inherits them.
SLATE_TEST(engine_replacement) {
    const auto single = test::stepped_bank(1, false);
    const auto operators = resident_set({single.view()});
    const auto play = [&](bool recycle) {
        auto sweep = test::stepped_bank(0, true);
        const auto oscillators = resident_set({sweep.view(), sweep.view()});
        Rig rig;
        Output output;
        const auto wavetable = rig.defaults(EngineId::wavetable);
        auto fm = rig.defaults(EngineId::fm);
        fm[SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_BANK] = whole(single.view().number);
        fm[SLATE_ENGINE_PARAMETER_FM_ENGINE_FM_OP1_WAVEFORM] = whole(SLATE_PARAMETER_ENGINE_FM_OP1_WAVEFORM_WT);
        assert(rig.bind(EngineId::wavetable, wavetable.data(), &oscillators) == ControlStageStatus::staged);
        rig.block(output);
        rig.note(output);
        for (unsigned i = 0; i < 3; ++i) rig.block(output);
        const auto replace = [&](EngineId id, const slate_parameter_value* values, const WavetableSet* banks) {
            rig.engine = ProductionEngineSet::find(id);
            return rig.kernel->stage_replacement(0, id, values, rig.engine->parameter_layout->count, *rig.controls, banks);
        };
        assert(replace(EngineId::wavetable, wavetable.data(), nullptr) == CoreStatus::binding_controls_not_staged);
        assert(replace(EngineId::fm, fm.data(), &operators) == CoreStatus::applied);
        assert(rig.kernel->prepare_binding_transition(0, *rig.controls) == CoreStatus::applied);
        assert(rig.kernel->start_replacements() && !rig.kernel->banks_settled(*rig.controls));
        while (rig.kernel->finish_replacements(*rig.controls) != CoreStatus::applied) rig.block(output);
        assert(rig.kernel->banks_settled(*rig.controls) && rig.kernel->bound_engine(0) == EngineId::fm);
        if (recycle) sweep.recycle();
        rig.block(output);
        rig.note(output);
        for (unsigned i = 0; i < 4; ++i) rig.block(output);
        return output;
    };
    assert(play(false) == play(true));
}
}
