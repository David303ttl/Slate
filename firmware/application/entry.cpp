/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "application_runtime.h"
#include "synthesis_runtime.h"
#include "clock.h"
#include "diagnostics.h"
#include "image.h"
#include "memory_layout.h"
#include "memory_placement.h"
#include "timebase.h"
#include <new>
namespace slate {
alignas(SynthesisRuntime) unsigned char synthesis_runtime_storage[sizeof(SynthesisRuntime)] SLATE_CPU_DATA;
alignas(MorphStore) unsigned char morph_store_storage[sizeof(MorphStore)] SLATE_SRAM2_DATA;
alignas(preset::Candidate) unsigned char preset_candidate_storage[sizeof(preset::Candidate)] SLATE_SRAM2_DATA;
static_assert(morph_store_max_bytes + preset::candidate_budget_bytes <=
                  SLATE_LAYOUT_SRAM2_SIZE_BYTES - SLATE_LAYOUT_RESET_REQUEST_SIZE_BYTES,
              "SRAM2 holds the morph store and the preset candidate below the reset request");
alignas(ApplicationRuntime) unsigned char application_runtime_storage[sizeof(ApplicationRuntime)];
}
namespace {
[[noreturn]] void halt_application() {
    slate_diagnostics.platform_error = 1;
    slate_platform_halt();
}
}
extern "C" void slate_image_main(uint32_t boot_action) {
    (void)boot_action;
    slate_diagnostics.application_entered = 1;
    if (!slate_platform_clock()) halt_application();
    using slate::application_runtime_storage;
    auto* const synthesis_memory = slate::synthesis_runtime_storage;
    auto* const morph_memory = slate::morph_store_storage;
    auto* const synthesis = ::new (synthesis_memory) slate::SynthesisRuntime{};
    auto* const candidate_memory = slate::preset_candidate_storage;
    auto* const morph = ::new (morph_memory) slate::MorphStore{};
    auto* const candidate = ::new (candidate_memory) slate::preset::Candidate{};
    auto* const application = ::new (application_runtime_storage)
        slate::ApplicationRuntime{*synthesis, *morph, *candidate};
    if (!application->initialize()) halt_application();
    application->run();
}
