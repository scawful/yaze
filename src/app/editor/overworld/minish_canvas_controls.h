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

// Each independently stored subscreen layout appears once. Aliases retain
// their original numbers in the label and share one undo history.
struct OverlayBoard {
  static constexpr float kPage = 512.f;
  static constexpr float kGap = 8.f;
  std::array<int, MinishTerrain::kCount> slots{};
  int count = 0, columns = 1, rows = 1;
  float header;

  explicit OverlayBoard(const MinishTerrain& doc, float font_height)
      : header(font_height + 6.f) {
    for (int i = 0; i < MinishTerrain::kCount; ++i)
      if (doc.has(i) && doc.Canonical(i) == i)
        slots[count++] = i;
    while (columns * columns < count)
      ++columns;
    rows = std::max(1, (count + columns - 1) / columns);
  }

  ImVec2 Size(float scale) const {
    return {kGap + columns * (kGap + kPage * scale),
            kGap + rows * (header + kGap + kPage * scale)};
  }

  float Fit(ImVec2 space) const {
    const auto margins = Size(0.f);
    return std::clamp(std::min((space.x - margins.x) / (kPage * columns),
                               (space.y - margins.y) / (kPage * rows)),
                      0.0625f, 2.f);
  }

  ImVec2 Origin(int position, ImVec2 start, float scale) const {
    return {start.x + kGap + (position % columns) * (kPage * scale + kGap),
            start.y + kGap + header +
                (position / columns) * (kPage * scale + kGap + header)};
  }

  int At(ImVec2 mouse, ImVec2 start, float scale) const {
    for (int i = 0; i < count; ++i) {
      const auto p = Origin(i, start, scale);
      if (mouse.x >= p.x && mouse.y >= p.y - header &&
          mouse.x < p.x + kPage * scale && mouse.y < p.y + kPage * scale)
        return slots[i];
    }
    return -1;
  }
};

inline std::string OverlayLabel(const MinishTerrain& doc, int slot) {
  std::string label;
  for (int i = 0; i < MinishTerrain::kCount; ++i)
    if (doc.Canonical(i) == slot)
      label += absl::StrFormat("%s$%02X", label.empty() ? "" : " / ", i + 0x90);
  return label;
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

  ImVec2 Point(int x, int y) const {
    const float step = 16 * scale;
    return ImVec2(origin.x + x * step, origin.y + y * step);
  }
  void Tile(int x, int y, int id, ImU32 tint) const {
    if (id < 0 || id >= tile_count)
      return;
    const float h = 16.f / atlas_height;
    const ImVec2 uv((id % 8) / 8.f, (id / 8) * h);
    draw_list->AddImage(texture, Point(x, y), Point(x + 1, y + 1), uv,
                        ImVec2(uv.x + 0.125f, uv.y + h), tint);
  }
  void Draw(const MinishTerrain::Page& page) const {
    if (opacity > 0.f)
      for (int j = 0; j < 32; ++j)
        for (int i = 0; i < 32; ++i)
          Tile(i, j, page.tiles[j * 32 + i],
               ImGui::GetColorU32(IM_COL32_WHITE, opacity));
    if (grid) {
      const auto line = ImGui::GetColorU32(ImGuiCol_Border);
      for (int i = 0; i <= 32; ++i) {
        draw_list->AddLine(Point(i, 0), Point(i, 32), line);
        draw_list->AddLine(Point(0, i), Point(32, i), line);
      }
    }
  }
};

// Return a picked Tile16 so the owner can clear its multi-tile selection.
inline std::optional<int> DrawTiles(MinishTerrain& d, const TileView& view,
                                    bool& painting, int tile_id,
                                    const zelda3::TileBrush* selection) {
  std::optional<int> picked;
  const auto origin = view.origin;
  const float step = 16 * view.scale;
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
  view.Draw(*d.page());
  if (hover && brush.valid()) {
    const auto preview = ImGui::GetColorU32(IM_COL32_WHITE, 0.6f);
    const int w = std::min(32 - x, brush.width),
              h = std::min(32 - y, brush.height);
    for (int j = 0; j < h; ++j)
      for (int i = 0; i < w; ++i)
        view.Tile(x + i, y + j, brush.at(i, j), preview);
    view.draw_list->AddRect(view.Point(x, y), view.Point(x + w, y + h),
                            ImGui::GetColorU32(ImGuiCol_CheckMark), 0.f, 2.f);
  }
  return picked;
}

}  // namespace yaze::editor::minish
#endif
