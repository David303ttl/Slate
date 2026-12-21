/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_EDITOR_EDITOR_VIEW_H
#define SLATE_EDITOR_EDITOR_VIEW_H

#include "editor_ui.h"

#include "public.sdk/source/common/pluginview.h"

#include <memory>

namespace slate_editor {

/* VST3 view hosting a Win32 child window, a Direct3D 11 swap chain and an isolated Dear ImGui context. */
class EditorView final : public Steinberg::CPluginView {
public:
    EditorView(ConnectionOwner& owner, const CatalogModel& catalog, DawRestoreSource daw_source);
    ~EditorView() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) override;
    Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) override;
    Steinberg::tresult PLUGIN_API removed() override;
    Steinberg::tresult PLUGIN_API onSize(Steinberg::ViewRect* new_size) override;
    Steinberg::tresult PLUGIN_API canResize() override { return Steinberg::kResultTrue; }
    Steinberg::tresult PLUGIN_API checkSizeConstraint(Steinberg::ViewRect* proposed) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace slate_editor
#endif
