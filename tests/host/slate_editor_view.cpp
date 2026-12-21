/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Host view lifecycle in a hidden Win32 window: attach, resize, minimum size and detach, with no MIDI I/O. */
#include "host_test.h"
#include "editor_view.h"
#include "slate_editor_fixture.h"

#include <windows.h>

HINSTANCE ghInst = nullptr;  // The plug-in takes this from the VST3 module entry.

namespace {
using namespace slate_editor;

constexpr SIZE kViewSizes[] = {{kEditorMinWidth, kEditorMinHeight}, {1400, 800}, {540, 780}};
constexpr DWORD kPumpMilliseconds = 100;  // Several redraw timer periods.

class NoDevice final : public MidiTransport {
public:
    std::vector<MidiEndpoint> enumerate_candidates() override { return {}; }
    bool open(const MidiEndpoint&) override { return false; }
    void close() override {}
    bool is_open() const override { return false; }
    bool send_sysex(const std::vector<uint8_t>&) override { return false; }
    bool receive_sysex(std::vector<uint8_t>&, uint32_t) override { return false; }
};

void pump() {
    for (const DWORD start = GetTickCount(); GetTickCount() - start < kPumpMilliseconds; Sleep(1)) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    }
}

} // namespace

SLATE_TEST(host_view_attach_resize_and_detach) {
    ghInst = GetModuleHandleW(nullptr);
    const CatalogModel catalog = fixture::catalog();
    ConnectionOwner owner(std::make_unique<NoDevice>(), catalog);  // Never started.
    const HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, 0, 0, 1600, 1000,
                                        nullptr, nullptr, ghInst, nullptr);
    SLATE_REQUIRE(parent != nullptr);
    const Steinberg::IPtr<EditorView> view = Steinberg::owned(new EditorView(owner, catalog, {}));

    SLATE_REQUIRE(view->canResize() == Steinberg::kResultTrue);
    Steinberg::ViewRect proposed(10, 10, 100, 100);
    SLATE_REQUIRE(view->checkSizeConstraint(&proposed) == Steinberg::kResultTrue);
    SLATE_REQUIRE(proposed.getWidth() == kEditorMinWidth && proposed.getHeight() == kEditorMinHeight);

    for (int attach = 0; attach < 2; ++attach) {  // The second attach registers the window class again.
        SLATE_REQUIRE(view->attached(parent, Steinberg::kPlatformTypeHWND) == Steinberg::kResultTrue);
        const HWND child = GetWindow(parent, GW_CHILD);
        SLATE_REQUIRE(child != nullptr);
        pump();
        for (const SIZE& size : kViewSizes) {
            Steinberg::ViewRect bounds(0, 0, size.cx, size.cy);
            SLATE_REQUIRE(view->onSize(&bounds) == Steinberg::kResultTrue);
            pump();
            RECT client{};
            SLATE_REQUIRE(GetClientRect(child, &client) && client.right == size.cx && client.bottom == size.cy);
        }
        SLATE_REQUIRE(view->removed() == Steinberg::kResultTrue);
        SLATE_REQUIRE(GetWindow(parent, GW_CHILD) == nullptr);
    }
    DestroyWindow(parent);
}
