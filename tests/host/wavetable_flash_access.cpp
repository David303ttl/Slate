/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "host_test.h"
#include "application_flash.h"
#include "wavetable_source.h"
#include "wavetable_test_banks.h"
#include <array>
#include <cassert>
#include <cstdio>

namespace {
using namespace slate;
uint32_t flash_writes{};
}

extern "C" {
void slate_flash_init() {}
void slate_flash_sync() {}
bool slate_flash_contains(const slate_flash_region*, uint32_t, uint32_t) { return false; }
bool slate_flash_erase(const slate_flash_region*, uint32_t) { ++flash_writes; return false; }
bool slate_flash_program(const slate_flash_region*, uint32_t, const uint8_t*, uint32_t) {
    ++flash_writes;
    return false;
}
bool slate_flash_commit(const slate_flash_region*) { ++flash_writes; return false; }
bool slate_application_flash_erase(uint32_t) { ++flash_writes; return false; }
bool slate_application_flash_program(uint32_t, const uint8_t*, uint32_t) { ++flash_writes; return false; }
bool slate_application_flash_commit() { ++flash_writes; return false; }
}

SLATE_TEST(rendering_never_writes_flash) {
    using namespace slate;
    constexpr uint16_t block_frames = 32;
    test::ResidentBank bank = test::stepped_bank(1, false);
    WavetableSourceValues values{};
    values.oscillators[0].bank = bank.view();
    values.oscillators[1].bank = bank.view();
    values.oscillators[0].level = 1.0f;

    WavetableSource source;
    assert(source.begin_block(values, true));
    std::array<WavetablePhaseFrame, block_frames> pitch{};
    for (auto& frame : pitch) frame = {{UINT32_C(1) << 24, UINT32_C(1) << 24, 0}};
    std::array<float, block_frames> output{};
    WavetableSourceScratch scratch{};
    assert(source.render(pitch.data(), output.data(), block_frames, 0, true, scratch));
    assert(flash_writes == 0);
}
