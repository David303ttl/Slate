/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_EDITOR_EDITOR_UI_H
#define SLATE_EDITOR_EDITOR_UI_H

#include "catalog_model.h"
#include "connection_owner.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

struct ImGuiStyle;

namespace slate_editor {

inline constexpr int kEditorDefaultWidth = 1040;
inline constexpr int kEditorDefaultHeight = 720;
inline constexpr int kEditorMinWidth = 480;
inline constexpr int kEditorMinHeight = 360;
inline constexpr uint32_t kEditorBackgroundRgb = 0x16181Cu;

struct DawRestoreSource {
    std::function<bool()> has_saved_programs;
    std::function<std::array<std::vector<uint8_t>, 2>()> saved_programs;
    std::function<void()> on_sync_vst_params;
};

enum class EditorTab : uint8_t { timbre_a = 0, timbre_b, sequencer, library, system };

/* A parameter control submitted to a frame; field_width is zero for a check box. */
struct DrawnControl {
    ParamKey key;
    float field_width;
    bool enabled;
};

/* The editor's only style: dark. */
void apply_editor_theme(ImGuiStyle& style);

/* Parameter edit carrying the target and guard of the parameter's scope. */
UiCommand parameter_write(const DeviceSnapshot& snapshot, const CatalogParam& param, uint8_t timbre,
                          const ScalarWireValue& value);

/* Choices a selector offers. Mod route selectors follow the panel: the timbre's engine, its FM algorithm
 * and the row's other field. */
std::vector<CatalogChoice> offered_choices(const CatalogModel& catalog, const DeviceSnapshot& snapshot,
                                           const CatalogParam& param, uint8_t timbre);

/* Dear ImGui presentation of one editor window, filling io.DisplaySize. No platform or VST3 dependencies. */
class EditorUi {
public:
    using CommandSink = std::function<void(UiCommand)>;

    EditorUi(const CatalogModel& catalog, CommandSink sink, DawRestoreSource daw);
    ~EditorUi();

    void draw(const DeviceSnapshot& snapshot);
    /* Selects a view for the following frames; expand opens every collapsed section. */
    void show(EditorTab tab, uint8_t timbre = 0u, uint8_t library_page = 0u, bool expand = false);
    /* Parameter controls submitted by the last frame. */
    const std::vector<DrawnControl>& drawn() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace slate_editor
#endif
