#ifndef YAZE_APP_EDITOR_OVERWORLD_MINISH_CANVAS_CONTROLS_H_
#define YAZE_APP_EDITOR_OVERWORLD_MINISH_CANVAS_CONTROLS_H_

#include <algorithm>
#include <optional>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/minish_terrain.h"
#include "imgui/imgui.h"

namespace yaze::editor::minish {

// The editor owns the world, atlas and project. These controls need only
// the open document, the current ImGui frame and read-only source data.
inline void DrawPagePicker(MinishTerrain& d, bool& painting,
                           std::string& copy_error) {
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
  const auto name = absl::StrFormat("$%02X  %s", d.map_id(),
                                    !d.page()             ? "Unused"
                                    : d.page()->look.dark ? "Dark"
                                                          : "Light");
  if (ImGui::BeginCombo("##Page", name.c_str())) {
    for (int i = 0; i < MinishTerrain::kCount; ++i) {
      const auto label =
          absl::StrFormat("$%02X  %s", zelda3::kMinishFirstArea + i,
                          d.has(i) ? "Draft" : "Unused");
      if (ImGui::Selectable(label.c_str(), i == d.index())) {
        d.Select(i);
        copy_error.clear();
        painting = false;
      }
      if (i == d.index())
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
}

inline void DrawHistory(MinishTerrain& d) {
  ImGui::BeginDisabled(!d.CanUndo());
  if (ImGui::Button("Undo"))
    (void)d.Undo();
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(!d.CanRedo());
  if (ImGui::Button("Redo"))
    (void)d.Redo();
  ImGui::EndDisabled();
}

// The overworld accessor copies the full Map32 dictionary. Fetch it only
// on an explicit import, never on every frame of an unused slot.
template <typename Definitions>
inline void DrawEmptyPage(MinishTerrain& d, const Rom& rom,
                          const zelda3::MinishArea* native,
                          Definitions definitions, std::string& copy_error) {
  ImGui::TextWrapped(
      "Create a 32 × 32 Tile16 page. Its terrain and appearance are "
      "independent of every other page.");
  if (ImGui::Button(d.index() == 0 ? "New Shrine of Wisdom floor ($C82)"
                                   : "New blank page"))
    d.CreateBlank();
  if (native) {
    ImGui::SameLine();
    if (ImGui::Button("Copy native page")) {
      auto page = MinishTerrain::ReadNative(rom, *native, definitions());
      if (page.ok())
        d.Create(*page);
      else
        copy_error = page.status().ToString();
    }
  }
  if (!copy_error.empty())
    ImGui::TextWrapped("%s", copy_error.c_str());
}

struct TileView {
  ImDrawList* draw_list;
  ImTextureID texture;
  int atlas_height;
  int tile_count;
  ImVec2 origin;
  float scale;
  bool hovered;
  bool grid;
  float opacity = 1.f;
};

// Return a picked Tile16 so the owner can clear its multi-tile selection.
inline std::optional<int> DrawTiles(MinishTerrain& d, const TileView& view,
                                    bool& painting, int tile_id,
                                    const zelda3::TileBrush* selection) {
  std::optional<int> picked;
  const auto origin = view.origin;
  const float step = 16 * view.scale;
  auto point = [&](int x, int y) {
    return ImVec2(origin.x + x * step, origin.y + y * step);
  };
  auto tile = [&](int x, int y, int id, ImU32 tint) {
    if (id < 0 || id >= view.tile_count)
      return;
    const float h = 16.f / view.atlas_height;
    const ImVec2 uv((id % 8) / 8.f, (id / 8) * h);
    view.draw_list->AddImage(view.texture, point(x, y), point(x + 1, y + 1), uv,
                             ImVec2(uv.x + 0.125f, uv.y + h), tint);
  };
  const auto mouse = ImGui::GetMousePos();
  // Canvas::Begin already checks IsItemHovered on its invisible button.
  // IsWindowHovered would reject that very button while it owns the press.
  const bool hover = view.hovered && mouse.x >= origin.x &&
                     mouse.y >= origin.y && mouse.x < origin.x + 32 * step &&
                     mouse.y < origin.y + 32 * step;
  const int x = hover ? int((mouse.x - origin.x) / step) : 0;
  const int y = hover ? int((mouse.y - origin.y) / step) : 0;
  if (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    picked = d.page()->tiles[y * 32 + x];
    selection = nullptr;
  }
  if (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    painting = true;
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    painting = false;
    d.Finish();
  }
  const zelda3::TileBrush single{1, 1, {picked.value_or(tile_id)}};
  const auto& brush = selection ? *selection : single;
  if (painting)
    d.Drag(hover ? x : -1, hover ? y : -1, brush);
  if (view.opacity > 0.f)
    for (int j = 0; j < 32; ++j)
      for (int i = 0; i < 32; ++i)
        tile(i, j, d.page()->tiles[j * 32 + i],
             ImGui::GetColorU32(IM_COL32_WHITE, view.opacity));
  if (view.grid) {
    const auto line = ImGui::GetColorU32(ImGuiCol_Border);
    for (int i = 0; i <= 32; ++i) {
      view.draw_list->AddLine(point(i, 0), point(i, 32), line);
      view.draw_list->AddLine(point(0, i), point(32, i), line);
    }
  }
  if (hover && brush.valid()) {
    const auto preview = ImGui::GetColorU32(IM_COL32_WHITE, 0.6f);
    const int w = std::min(32 - x, brush.width),
              h = std::min(32 - y, brush.height);
    for (int j = 0; j < h; ++j)
      for (int i = 0; i < w; ++i)
        tile(x + i, y + j, brush.at(i, j), preview);
    view.draw_list->AddRect(point(x, y), point(x + w, y + h),
                            ImGui::GetColorU32(ImGuiCol_CheckMark), 0.f, 2.f);
  }
  return picked;
}

}  // namespace yaze::editor::minish
#endif
