#include "app/editor/overworld/ui/tiles/tile16_selector_toolbar.h"

#include "absl/strings/str_format.h"
#include "app/gui/automation/widget_auto_register.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

std::optional<Tile16UsageFilter> DrawTile16UsagePicker(
    const char* id, const char* automation_id, const Tile16UsageSnapshot* usage,
    Tile16UsageFilter filter) {
  std::optional<Tile16UsageFilter> choice;
  if (ImGui::BeginCombo(id, tr(Tile16UsageFilterLabel(filter)))) {
    for (auto candidate : AllTile16UsageFilters()) {
      const bool selected = candidate == filter;
      std::string label = tr(Tile16UsageFilterLabel(candidate));
      if (usage && usage->ready()) {
        label += absl::StrFormat(" (%d)",
                                 CountMatchingTile16Slots(*usage, candidate));
      }
      if (ImGui::Selectable(label.c_str(), selected))
        choice = candidate;
      if (selected)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  gui::AutoRegisterLastItem("combo", automation_id);
  if (usage && ImGui::IsItemHovered()) {
    if (filter == Tile16UsageFilter::kDuplicates) {
      ImGui::SetTooltip("%s", tr("Tiles with identical pixels in the current "
                                 "graphics and palette."));
    } else if (filter == Tile16UsageFilter::kUnusedInMap) {
      ImGui::SetTooltip(
          "%s", tr("Tiles not yet placed on the current map (useful for "
                   "picking new terrain tiles to add)."));
    } else if (filter == Tile16UsageFilter::kUnusedInArea) {
      ImGui::SetTooltip(
          "%s", tr("Tiles not yet placed in the current area (useful for "
                   "picking new terrain tiles to add)."));
    } else {
      ImGui::SetTooltip("%s", Tile16UnusedSourceText(*usage).c_str());
    }
  }

  return choice;
}

Tile16ToolbarAction DrawTile16SelectorToolbar(const Tile16UsageSnapshot& usage,
                                              Tile16UsageFilter filter,
                                              int selected_tile) {
  Tile16ToolbarAction action;
  const char* more = tr("Actions");
  const float button_width =
      ImGui::CalcTextSize(more).x + 2 * ImGui::GetStyle().FramePadding.x;
  const float combo_width = ImGui::GetContentRegionAvail().x - button_width -
                            ImGui::GetStyle().ItemSpacing.x;
  const bool same_line = combo_width >= 3 * ImGui::GetFrameHeight();
  ImGui::SetNextItemWidth(same_line ? combo_width : -1.0f);
  action.filter = DrawTile16UsagePicker("##Tile16UsageFilter",
                                        "tile16_usage_filter", &usage, filter);
  if (same_line)
    ImGui::SameLine();
  if (ImGui::Button(more))
    ImGui::OpenPopup("Tile16Actions");
  if (ImGui::BeginPopup("Tile16Actions")) {
    const auto next = FindNextUnusedTile16(usage, selected_tile);
    if (ImGui::MenuItem(tr("Pick next unused tile"), nullptr, false,
                        next.has_value())) {
      action.select_tile = next;
    }
    gui::AutoRegisterLastItem("menu_item", "tile16_next_unused");
    const auto dest = FindFirstUnusedTile16(usage, selected_tile);
    if (ImGui::MenuItem(tr("Clone to unused tile"), "Ctrl+Shift+D", false,
                        dest.has_value())) {
      action.clone_selected = true;
    }
    gui::AutoRegisterLastItem("menu_item", "tile16_clone_unused");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (dest)
        ImGui::SetTooltip(tr("Clone into 0x%03X. Undo restores that slot."),
                          *dest);
      else
        ImGui::SetTooltip("%s", usage.ready()
                                    ? tr("No unused slot available.")
                                    : tr("Usage index is not ready."));
    }
    ImGui::EndPopup();
  }
  const ImGuiIO& io = ImGui::GetIO();
  bool primary = io.KeyCtrl;
#ifdef __APPLE__
  primary = primary || io.KeySuper;
#endif
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      primary && io.KeyShift && !io.WantTextInput &&
      ImGui::IsKeyPressed(ImGuiKey_D)) {
    action.clone_selected =
        FindFirstUnusedTile16(usage, selected_tile).has_value();
  }
  return action;
}

}  // namespace yaze::editor
