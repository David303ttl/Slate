/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "editor_view.h"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <iterator>

extern HINSTANCE ghInst;
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace slate_editor {
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kWindowClassName[] = L"SlateEditorImGuiViewClass";
constexpr UINT_PTR kRedrawTimerId = 1;
constexpr UINT kRedrawIntervalMs = 16;
constexpr float kClearColor[4] = {
    static_cast<float>((kEditorBackgroundRgb >> 16) & 0xFFu) / 255.0f,
    static_cast<float>((kEditorBackgroundRgb >> 8) & 0xFFu) / 255.0f,
    static_cast<float>(kEditorBackgroundRgb & 0xFFu) / 255.0f, 1.0f};

void use_dark_caption(HWND view) {
    const HWND window = GetAncestor(view, GA_ROOT);
    const BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark))) ||
        !IsWindowVisible(window))
        return;
    const BOOL active = GetForegroundWindow() == window;
    SendMessageW(window, WM_NCACTIVATE, !active, 0);
    SendMessageW(window, WM_NCACTIVATE, active, 0);
}

} // namespace

struct EditorView::Impl {
    ConnectionOwner& owner;
    const std::function<void()> on_snapshot;
    EditorUi ui;

    HWND hwnd{nullptr};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap_chain;
    ComPtr<ID3D11RenderTargetView> target;
    ImGuiContext* imgui{nullptr};
    DeviceSnapshot snapshot{};
    uint64_t seen_version{0};
    bool rendering{false};
    std::shared_ptr<void> viewer;

    Impl(ConnectionOwner& connection, const CatalogModel& catalog, DawRestoreSource daw)
        : owner(connection), on_snapshot(daw.on_sync_vst_params),
          ui(catalog, [&connection](UiCommand command) { connection.enqueue_ui(std::move(command)); }, std::move(daw)) {}

    ~Impl() { close(); }

    bool open(HWND parent, const Steinberg::ViewRect& bounds) {
        WNDCLASSEXW window_class{};
        window_class.cbSize = sizeof(window_class);
        window_class.lpfnWndProc = &Impl::wnd_proc;
        window_class.hInstance = ghInst;
        window_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
        window_class.lpszClassName = kWindowClassName;
        RegisterClassExW(&window_class);

        hwnd = CreateWindowExW(0, kWindowClassName, L"Slate Editor", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                               0, 0, bounds.getWidth(), bounds.getHeight(), parent, nullptr, ghInst, nullptr);
        if (!hwnd || !create_device()) {
            close();
            return false;
        }
        imgui = ImGui::CreateContext();
        ImGui::SetCurrentContext(imgui);
        ImGui::GetIO().IniFilename = nullptr;
        apply_editor_theme(ImGui::GetStyle());
        ImGui_ImplWin32_Init(hwnd);
        ImGui_ImplDX11_Init(device.Get(), context.Get());
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

        use_dark_caption(hwnd);
        render();
        SetTimer(hwnd, kRedrawTimerId, kRedrawIntervalMs, nullptr);
        viewer = owner.watch();
        return true;
    }

    void close() {
        viewer.reset();
        if (hwnd) {
            KillTimer(hwnd, kRedrawTimerId);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        if (imgui) {
            ImGui::SetCurrentContext(imgui);
            ImGui_ImplDX11_Shutdown();
            ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext(imgui);
            imgui = nullptr;
        }
        target.Reset();
        swap_chain.Reset();
        context.Reset();
        device.Reset();
        if (hwnd) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
            UnregisterClassW(kWindowClassName, ghInst);
        }
    }

    bool create_device() {
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferCount = 2;
        desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.OutputWindow = hwnd;
        desc.SampleDesc.Count = 1;
        desc.Windowed = TRUE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        constexpr D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        for (const auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
            if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, 0, levels,
                                                        static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                                                        &desc, &swap_chain, &device, nullptr, &context))) {
                create_target();
                return target != nullptr;
            }
        }
        return false;
    }

    void create_target() {
        ComPtr<ID3D11Texture2D> back;
        if (SUCCEEDED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back))))
            device->CreateRenderTargetView(back.Get(), nullptr, &target);
    }

    void resize(UINT width, UINT height) {
        if (!swap_chain || width == 0u || height == 0u) return;
        context->OMSetRenderTargets(0, nullptr, nullptr);
        target.Reset();
        swap_chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        create_target();
    }

    void render() {
        if (!target || !imgui || rendering) return;
        rendering = true;
        if (const uint64_t version = owner.snapshot_version(); version != seen_version) {
            snapshot = owner.snapshot();
            seen_version = version;
            if (on_snapshot) on_snapshot();
        }
        ImGui::SetCurrentContext(imgui);
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        ui.draw(snapshot);
        ImGui::Render();
        context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
        context->ClearRenderTargetView(target.Get(), kClearColor);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        swap_chain->Present(1, 0);
        rendering = false;
    }

    static LRESULT CALLBACK wnd_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self) {
            ImGui::SetCurrentContext(self->imgui);
            if (ImGui_ImplWin32_WndProcHandler(window, message, wparam, lparam)) return 1;
            switch (message) {
            case WM_TIMER:
                self->render();
                return 0;
            case WM_SIZE:
                if (wparam != SIZE_MINIMIZED) {
                    self->resize(LOWORD(lparam), HIWORD(lparam));
                    self->render();
                }
                return 0;
            case WM_PAINT:
                self->render();
                ValidateRect(window, nullptr);
                return 0;
            case WM_ERASEBKGND:
                return 1;
            default:
                break;
            }
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }
};

EditorView::EditorView(ConnectionOwner& owner, const CatalogModel& catalog, DawRestoreSource daw_source)
    : CPluginView(nullptr), impl_(std::make_unique<Impl>(owner, catalog, std::move(daw_source))) {
    setRect(Steinberg::ViewRect(0, 0, kEditorDefaultWidth, kEditorDefaultHeight));
}

EditorView::~EditorView() = default;

Steinberg::tresult PLUGIN_API EditorView::isPlatformTypeSupported(Steinberg::FIDString type) {
    return (type && std::strcmp(type, Steinberg::kPlatformTypeHWND) == 0)
        ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API EditorView::attached(void* parent, Steinberg::FIDString type) {
    if (isPlatformTypeSupported(type) != Steinberg::kResultTrue || !parent ||
        !impl_->open(static_cast<HWND>(parent), getRect()))
        return Steinberg::kResultFalse;
    return CPluginView::attached(parent, type);
}

Steinberg::tresult PLUGIN_API EditorView::removed() {
    impl_->close();
    return CPluginView::removed();
}

Steinberg::tresult PLUGIN_API EditorView::onSize(Steinberg::ViewRect* new_size) {
    if (!new_size) return Steinberg::kInvalidArgument;
    const auto result = CPluginView::onSize(new_size);
    if (impl_->hwnd) MoveWindow(impl_->hwnd, 0, 0, new_size->getWidth(), new_size->getHeight(), TRUE);
    return result;
}

Steinberg::tresult PLUGIN_API EditorView::checkSizeConstraint(Steinberg::ViewRect* proposed) {
    if (!proposed) return Steinberg::kInvalidArgument;
    proposed->right = std::max<Steinberg::int32>(proposed->right, proposed->left + kEditorMinWidth);
    proposed->bottom = std::max<Steinberg::int32>(proposed->bottom, proposed->top + kEditorMinHeight);
    return Steinberg::kResultTrue;
}

} // namespace slate_editor
