#pragma once
#include <algorithm>
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_plane_check.h"
#include "app/gui/automation/widget_auto_register.h"
#include "imgui/imgui.h"

namespace yaze::editor {

inline void DrawSurfaceUsers(GraphicsEditorState& state) {
  const auto* target = state.SourceTarget();
  if (!target || !state.source_context->query_tile_users ||
      state.active_scratch_asset_id)
    return;
  auto& context = *state.source_context;
  const auto scan = [&] {
    const auto status = CheckGraphicsPlane(state, target->sheet_id,
                                           context.bound_world, true);
    if (!status.ok()) {
      context.tile_users = status.ToString();
      return;
    }
    const auto result = context.query_tile_users(context.bound_world);
    context.tile_users = result.ok() ? *result : result.status().ToString();
  };
  if (ImGui::SmallButton("Check shared tile")) {
    scan();
    ImGui::OpenPopup("Shared tile placements");
  }
  gui::AutoRegisterLastItem("button", "Check shared tile");
  if (ImGui::BeginPopup("Shared tile placements")) {
    ImGui::TextUnformatted("Last check");
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh"))
      scan();
    ImGui::SameLine();
    if (ImGui::SmallButton("Close"))
      ImGui::CloseCurrentPopup();
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::BeginChild("##TileUsers",
                      {std::min(28.f * ImGui::GetFontSize(), size.x * .8f),
                       std::min(16.f * ImGui::GetFontSize(), size.y * .6f)});
    ImGui::TextWrapped("%s", context.tile_users.c_str());
    ImGui::EndChild();
    ImGui::EndPopup();
  }
}

}  // namespace yaze::editor
