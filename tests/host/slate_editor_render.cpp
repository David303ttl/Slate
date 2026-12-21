/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Writes representative editor views as PNG files into an existing directory. */
#include "slate_editor_ui_fixture.h"

#include "imgui_impl_dx11.h"

#include <windows.h>
#include <d3d11.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <string>

namespace {
using namespace slate_editor;
using namespace slate_editor::ui_fixture;
using Microsoft::WRL::ComPtr;

void write_png(const std::wstring& path, const D3D11_MAPPED_SUBRESOURCE& pixels, UINT width, UINT height) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    SLATE_REQUIRE(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))));
    SLATE_REQUIRE(SUCCEEDED(factory->CreateStream(&stream)));
    SLATE_REQUIRE(SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)));
    SLATE_REQUIRE(SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)));
    SLATE_REQUIRE(SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
    SLATE_REQUIRE(SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)));
    SLATE_REQUIRE(SUCCEEDED(frame->Initialize(nullptr)));
    SLATE_REQUIRE(SUCCEEDED(frame->SetSize(width, height)));
    SLATE_REQUIRE(SUCCEEDED(frame->SetPixelFormat(&format)));
    SLATE_REQUIRE(SUCCEEDED(frame->WritePixels(height, pixels.RowPitch, pixels.RowPitch * height,
                                       static_cast<BYTE*>(pixels.pData))));
    SLATE_REQUIRE(SUCCEEDED(frame->Commit()));
    SLATE_REQUIRE(SUCCEEDED(encoder->Commit()));
}

/* Rasterizes the last frame with the software rasterizer. */
void save_frame(ID3D11Device* device, ID3D11DeviceContext* context, const std::wstring& path) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(ImGui::GetDrawData()->DisplaySize.x);
    desc.Height = static_cast<UINT>(ImGui::GetDrawData()->DisplaySize.y);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> color, staging;
    ComPtr<ID3D11RenderTargetView> target;
    SLATE_REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &color)));
    SLATE_REQUIRE(SUCCEEDED(device->CreateRenderTargetView(color.Get(), nullptr, &target)));
    const float clear[4] = {static_cast<float>((kEditorBackgroundRgb >> 16) & 0xFFu) / 255.0f,
                            static_cast<float>((kEditorBackgroundRgb >> 8) & 0xFFu) / 255.0f,
                            static_cast<float>(kEditorBackgroundRgb & 0xFFu) / 255.0f, 1.0f};
    context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
    context->ClearRenderTargetView(target.Get(), clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    SLATE_REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
    context->CopyResource(staging.Get(), color.Get());
    D3D11_MAPPED_SUBRESOURCE pixels{};
    SLATE_REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &pixels)));
    write_png(path, pixels, desc.Width, desc.Height);
    context->Unmap(staging.Get(), 0);
}

void render_views(const CatalogModel& catalog, const std::string& directory) {
    struct Picture {
        const char* name;
        uint8_t engine;
        EditorTab tab;
        uint8_t library_page;
        bool expand;
        ImVec2 size;
    };
    constexpr Picture pictures[] = {
        {"sub_timbre_480x360", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, EditorTab::timbre_a, 0, false, {480, 360}},
        {"sub_timbre_540x780", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, EditorTab::timbre_a, 0, false, {540, 780}},
        {"sub_timbre_1040x720", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, EditorTab::timbre_a, 0, false, {1040, 720}},
        {"sub_timbre_1400x2000", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, EditorTab::timbre_a, 0, false, {1400, 2000}},
        {"acid_timbre_1040x1400", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID, EditorTab::timbre_a, 0, false, {1040, 1400}},
        {"wt_timbre_540x2400", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_WAVETABLE, EditorTab::timbre_a, 0, false, {540, 2400}},
        {"fm_timbre_1400x2400", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM, EditorTab::timbre_a, 0, false, {1400, 2400}},
        {"kick_timbre_1040x1400", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_KICK, EditorTab::timbre_a, 0, false, {1040, 1400}},
        {"sequencer_540x1800", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID, EditorTab::sequencer, 0, true, {540, 1800}},
        {"sequencer_1400x1400", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_ACID, EditorTab::sequencer, 0, true, {1400, 1400}},
        {"projects_540x780", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, EditorTab::library, 0, false, {540, 780}},
        {"programs_480x600", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, EditorTab::library, 1, false, {480, 600}},
        {"patterns_1040x720", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, EditorTab::library, 2, false, {1040, 720}},
        {"system_540x2000", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, EditorTab::system, 0, true, {540, 2000}},
        {"system_1400x1100", SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_SUB, EditorTab::system, 0, true, {1400, 1100}},
    };
    SLATE_REQUIRE(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> device_context;
    SLATE_REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                      &device, nullptr, &device_context)));
    {
        const Context context;
        SLATE_REQUIRE(ImGui_ImplDX11_Init(device.Get(), device_context.Get()));
        ImGui_ImplDX11_NewFrame();
        const std::wstring prefix(directory.begin(), directory.end());
        const auto save = [&](const char* name, EditorUi& ui, const DeviceSnapshot& snapshot, ImVec2 size) {
            settle(ui, snapshot, size);
            const std::string file(name);
            save_frame(device.Get(), device_context.Get(),
                       prefix + L"/" + std::wstring(file.begin(), file.end()) + L".png");
        };
        for (const Picture& picture : pictures) {
            EditorUi ui(catalog, [](UiCommand) {}, {});
            DeviceSnapshot snapshot = full_snapshot(catalog, picture.engine, 0.5);
            snapshot.last_status_message = "Program saved to slot 12.";
            for (auto& timbre : snapshot.live.timbre) {
                timbre.state_flags = 0u;
                timbre.sound_name = "Resonant Bass";
            }
            ui.show(picture.tab, 0u, picture.library_page, picture.expand);
            save(picture.name, ui, snapshot, picture.size);
        }
        EditorUi ui(catalog, [](UiCommand) {}, {});
        ui.show(EditorTab::timbre_a);
        save("searching_480x360", ui, DeviceSnapshot{}, kWindowSizes[0]);
        save("audition_480x360", ui, full_snapshot(catalog, 0u), kWindowSizes[0]);
        DeviceSnapshot confirm = full_snapshot(catalog, 0u);
        confirm.has_pending_confirm = true;
        confirm.pending_confirm.reason = wire::ConfirmReason::overwrite_slot;
        save("confirm_480x360", ui, confirm, kWindowSizes[0]);
        // FM without routes, with a mod route left pointing at one.
        EditorUi stale_ui(catalog, [](UiCommand) {}, {});
        stale_ui.show(EditorTab::timbre_a);
        DeviceSnapshot stale = full_snapshot(catalog, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE_FM, 0.5);
        set_choice(catalog, stale, SLATE_PARAMETER_ENGINE_FM_ALGORITHM, 0u);
        const auto* destinations_end = slate_modulation_destination_parameters + SLATE_MODULATION_DESTINATION_COUNT;
        set_choice(catalog, stale, slate_modulation_route_destination_parameters[0],
                   static_cast<uint32_t>(std::find(slate_modulation_destination_parameters, destinations_end,
                                                   slate::fm_route_fields[0].parameter) -
                                         slate_modulation_destination_parameters));
        const CatalogParam* depth =
            catalog.find_by_name(slate_parameters[slate_modulation_route_depth_parameters[0]].name);
        stale.values[{wire::Target::a, depth->address}] = ScalarWireValue::from_float(0.5f);
        save("fm_invalid_route_1040x4800", stale_ui, stale, ImVec2(1040.0f, 4800.0f));
        ImGui_ImplDX11_Shutdown();
    }
    CoUninitialize();
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fputs("usage: slate_editor_render <existing directory>\n", stderr);
        return 1;
    }
    render_views(fixture::catalog(), argv[1]);
    return 0;
}
