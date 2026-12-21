#ifndef YAZE_APP_EDITOR_OVERWORLD_SURFACE_CANVAS_CONTROLS_H_
#define YAZE_APP_EDITOR_OVERWORLD_SURFACE_CANVAS_CONTROLS_H_

#include <cstdint>
#include <optional>

#include "app/gui/automation/widget_auto_register.h"
#include "imgui/imgui.h"

namespace yaze::editor::surface_canvas {

// Reserve identical space before and after the first painted cell. A new
// line above a held stroke would change the map row under a stationary mouse.
inline void DraftStatus(bool project, bool dirty) {
  const char* scope = project ? "Project only" : "Session only";
  ImGui::TextDisabled("%s%s", scope, dirty ? " *" : "");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", project ? "Project Save keeps terrain. Build excludes it."
                                    : "Overlay terrain is lost on close. Save and Build exclude it.");
}

inline void BrushStatus(std::optional<uint16_t> brush) {
  if (brush)
    ImGui::Text("Map32 $%04X", static_cast<unsigned>(*brush));
  else
    ImGui::TextDisabled("No block picked");
}

inline bool GraphicsPick(int block, int tile, int quadrant) {
  const bool selected = quadrant >= 0 && quadrant < 4;
  constexpr const char* corners[] = {"top left", "top right", "bottom left",
                                     "bottom right"};
  if (selected)
    ImGui::Text("Tile16 $%03X · %s", static_cast<unsigned>(tile),
                corners[quadrant]);
  else
    ImGui::TextDisabled("Pick a square first");
  if (selected && block >= 0 && ImGui::IsItemHovered())
    ImGui::SetTooltip("Map32 $%04X", static_cast<unsigned>(block));
  if (!selected && ImGui::IsItemHovered())
    ImGui::SetTooltip("Click an 8x8 square. Overlay alone reveals hidden art.");
  // Budget for the longest quadrant even before a square is selected.
  const auto& style = ImGui::GetStyle();
  if (ImGui::CalcTextSize("Tile16 $FFF · bottom right").x +
          ImGui::CalcTextSize("Open in Graphics").x + style.ItemSpacing.x +
          2 * style.FramePadding.x <= ImGui::GetContentRegionAvail().x)
    ImGui::SameLine();
  ImGui::BeginDisabled(!selected);
  const bool open = ImGui::Button("Open in Graphics");
  gui::AutoRegisterLastItem("button", "Open in Graphics");
  ImGui::EndDisabled();
  return selected && open;
}

// Keep the draft's original screen transform until mouse-up, including
// when its scroll child is clipped for a frame.
struct StrokeView {
  ImVec2 origin{};
  float width = 0;
  int frame = -1;

  bool Continue(ImVec2 top, float size, int now) {
    if (now != frame + 1 || top.x != origin.x || top.y != origin.y ||
        size != width)
      return false;
    frame = now;
    return true;
  }
};

}  // namespace yaze::editor::surface_canvas
#endif
