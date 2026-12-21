#include "app/editor/overworld/ui/tiles/tile16_selector_toolbar.h"

#include "absl/strings/str_format.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/platform_keys.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

std::optional<Tile16UsageFilter> DrawTile16UsagePicker(
    const char* id, const char* automation_id, const Tile16UsageSnapshot* usage,
    Tile16UsageFilter filter) {
  std::optional<Tile16UsageFilter> choice;
  if (ImGui::BeginCombo(id, tr(Tile16UsageFilterLabel(filter)))) {
    for (auto candidate : AllTile16UsageFilters()) {
      if (candidate == Tile16UsageFilter::kAbyssCandidates &&
          (!usage || !usage->allocation_gate.restricted))
        continue;
      const bool selected = candidate == filter;
      std::string label = tr(Tile16UsageFilterLabel(candidate));
      if (usage && usage->ready()) {
        label += absl::StrFormat(" (%d)",
                                 CountMatchingTile16Slots(*usage, candidate));
      }
      {
        gui::ScopedTabularFont tabular_font;
        if (ImGui::Selectable(label.c_str(), selected))
          choice = candidate;
        if (candidate == Tile16UsageFilter::kAbyssCandidates)
          gui::AutoRegisterLastItem("selectable", "tile16_abyss_candidates");
      }
      if (selected)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  gui::AutoRegisterLastItem("combo", automation_id);
  if (usage && ImGui::IsItemHovered()) {
    if (filter == Tile16UsageFilter::kAbyssCandidates) {
      ImGui::SetTooltip("%s", tr("Untouched copies of Light World tiles with "
                                 "no known references. Reselect to refresh."));
    } else if (filter == Tile16UsageFilter::kDuplicates) {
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
    const bool candidates = filter == Tile16UsageFilter::kAbyssCandidates;
    const auto next =
        candidates ? FindNextMatchingTile16(usage, filter, selected_tile, 1)
                   : FindNextUnusedTile16(usage, selected_tile);
    if (ImGui::MenuItem(candidates ? tr("Pick next candidate")
                                   : tr("Inspect next unplaced tile"),
                        nullptr, false, next.has_value())) {
      action.select_tile = next;
    }
    gui::AutoRegisterLastItem("menu_item", "tile16_next_unused");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (candidates && next)
        ImGui::SetTooltip(tr("Review candidate 0x%03X."), *next);
      else if (candidates)
        ImGui::SetTooltip("%s", tr("No Abyss candidates found."));
      else if (next)
        ImGui::SetTooltip(tr("Inspect unplaced slot 0x%03X."), *next);
      else
        ImGui::SetTooltip("%s", usage.ready()
                                    ? tr("No unused Tile16 slot available.")
                                    : tr("Usage index is not ready."));
    }
    const auto dest = FindFirstUnusedTile16(usage, selected_tile);
    const char* clone_shortcut =
        gui::IsMacPlatform() ? "Cmd+Shift+D" : "Ctrl+Shift+D";
    if (ImGui::MenuItem(tr("Clone to unused tile"), clone_shortcut, false,
                        dest.has_value())) {
      action.clone_selected = true;
    }
    gui::AutoRegisterLastItem("menu_item", "tile16_clone_unused");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (dest)
        ImGui::SetTooltip(tr("Clone into 0x%03X. Undo restores that slot."),
                          *dest);
      else if (const auto gap = Tile16AllocationGateText(usage); !gap.empty())
        ImGui::SetTooltip("%s", gap.c_str());
      else
        ImGui::SetTooltip("%s", usage.ready()
                                    ? tr("No unused Tile16 slot available.")
                                    : tr("Usage index is not ready."));
    }
    ImGui::EndPopup();
  }

  if (filter == Tile16UsageFilter::kAbyssCandidates &&
      !usage.allocation_gate.AllProven()) {
    ImGui::TextWrapped("%s", tr("Review only. Clone is unavailable."));
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", Tile16AllocationGateText(usage).c_str());
  }

  // Actionable 1-click empty-filter recovery when usage filter yields 0 tiles.
  if (filter != Tile16UsageFilter::kAll && usage.ready() &&
      CountMatchingTile16Slots(usage, filter) == 0) {
    ImGui::TextDisabled(ICON_MD_SEARCH_OFF " %s \"%s\"", tr("No tiles match"),
                        tr(Tile16UsageFilterLabel(filter)));
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CLEAR " Clear filter##Tile16ClearFilter")) {
      action.filter = Tile16UsageFilter::kAll;
    }
    gui::AutoRegisterLastItem("button", "tile16_clear_filter",
                              "Clear active Tile16 usage filter");
  }

  const ImGuiIO& io = ImGui::GetIO();
  const bool primary = io.KeyCtrl || io.KeySuper;
  const bool any_popup =
      ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
  if (ShouldTriggerTile16CloneShortcut(
          ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows),
          primary, io.KeyShift, io.KeyAlt, io.WantTextInput, any_popup,
          ImGui::IsKeyPressed(ImGuiKey_D))) {
    action.clone_selected =
        FindFirstUnusedTile16(usage, selected_tile).has_value();
  }
  return action;
}

}  // namespace yaze::editor
