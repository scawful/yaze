#ifndef YAZE_APP_EDITOR_DUNGEON_UI_WORKBENCH_DUNGEON_BROWSER_H_
#define YAZE_APP_EDITOR_DUNGEON_UI_WORKBENCH_DUNGEON_BROWSER_H_

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui/imgui.h"

namespace yaze::editor::workbench {

enum class DungeonBrowserView { kList, kIcons };

// Presentation state only. Each browser keeps its domain's existing placement
// callback, categories and asset identity.
struct DungeonBrowserState {
  char search[64] = {};
  int category = 0;
  int sort = 0;
  DungeonBrowserView view = DungeonBrowserView::kList;
};

inline void DrawDungeonBrowserControls(
    DungeonBrowserState& state, std::span<const char* const> categories) {
  const bool has_search = state.search[0] != '\0';
  const float clear_btn_w =
      has_search
          ? ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x
          : 0.0f;
  ImGui::SetNextItemWidth(
      std::max(1.0f, ImGui::GetContentRegionAvail().x - clear_btn_w));
  ImGui::InputTextWithHint("##Search", "Search name or ID", state.search,
                           sizeof(state.search));
  if (has_search && ImGui::IsItemActive() &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    state.search[0] = '\0';
  }
  gui::AutoRegisterLastItem("input_text", "search");
  if (has_search) {
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (gui::SmallIconButton(ICON_MD_CLEAR "##ClearBrowserSearch")) {
      state.search[0] = '\0';
    }
    gui::AutoRegisterLastItem("button", "clear_search");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear search");
    }
  }
  const float sort_width = ImGui::GetFontSize() * 5.0f;
  const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  ImGui::SetNextItemWidth(
      std::max(1.0f, width - sort_width - ImGui::GetStyle().ItemSpacing.x));
  if (!categories.empty())
    ImGui::Combo("##Category", &state.category, categories.data(),
                 static_cast<int>(categories.size()));
  gui::AutoRegisterLastItem("combo", "category");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(sort_width);
  constexpr const char* sorts[] = {"ID", "Name"};
  ImGui::Combo("##Sort", &state.sort, sorts, IM_ARRAYSIZE(sorts));
  gui::AutoRegisterLastItem("combo", "sort");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Sort by ID or name.");
}

inline void DrawDungeonBrowserViewControls(DungeonBrowserState& state,
                                           bool* show_hover_details = nullptr) {
  const ImGuiTableFlags table_flags =
      (show_hover_details != nullptr ? ImGuiTableFlags_SizingStretchProp
                                     : ImGuiTableFlags_SizingStretchSame) |
      ImGuiTableFlags_NoPadOuterX;
  if (ImGui::BeginTable("##BrowserView", show_hover_details != nullptr ? 3 : 2,
                        table_flags)) {
    if (show_hover_details != nullptr) {
      ImGui::TableSetupColumn("List", ImGuiTableColumnFlags_WidthStretch, 1.0f);
      ImGui::TableSetupColumn("Icons", ImGuiTableColumnFlags_WidthStretch,
                              1.0f);
      ImGui::TableSetupColumn("Hover", ImGuiTableColumnFlags_WidthFixed,
                              ImGui::GetFrameHeight());
    }
    ImGui::TableNextColumn();
    if (ImGui::Selectable("List", state.view == DungeonBrowserView::kList, 0,
                          ImVec2(ImGui::GetContentRegionAvail().x, 0)))
      state.view = DungeonBrowserView::kList;
    gui::AutoRegisterLastItem("selectable", "view_list");
    ImGui::TableNextColumn();
    if (ImGui::Selectable("Icons", state.view == DungeonBrowserView::kIcons, 0,
                          ImVec2(ImGui::GetContentRegionAvail().x, 0)))
      state.view = DungeonBrowserView::kIcons;
    gui::AutoRegisterLastItem("selectable", "view_icons");
    if (show_hover_details != nullptr) {
      ImGui::TableNextColumn();
      if (gui::SmallIconButton(*show_hover_details ? ICON_MD_VISIBILITY
                                   "##BrowserHoverDetails"
                                                   : ICON_MD_VISIBILITY_OFF
                                   "##BrowserHoverDetails")) {
        *show_hover_details = !*show_hover_details;
      }
      gui::AutoRegisterLastItem("button", "hover_details_toggle",
                                "Toggle hover details (hold Alt to peek)");
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "%s",
            *show_hover_details
                ? "Hover details: ON (click to hide; hold Alt to peek)"
                : "Hover details: OFF (click to enable, or hold Alt to peek)");
      }
    }
    ImGui::EndTable();
  }
}

inline std::string DungeonBrowserFold(std::string_view value) {
  std::string folded(value);
  std::transform(
      folded.begin(), folded.end(), folded.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return folded;
}

inline std::string DungeonBrowserEllipsize(std::string_view text,
                                           float max_width) {
  if (text.empty() || max_width <= 4.0f) {
    return "";
  }
  const std::string full(text);
  if (ImGui::CalcTextSize(full.c_str()).x <= max_width) {
    return full;
  }
  static constexpr const char kEllipsis[] = "...";
  const float ell_w = ImGui::CalcTextSize(kEllipsis).x;
  if (ell_w >= max_width) {
    return "";
  }
  size_t lo = 0;
  size_t hi = text.size();
  while (lo < hi) {
    const size_t mid = (lo + hi + 1) / 2;
    std::string probe(text.substr(0, mid));
    probe += kEllipsis;
    if (ImGui::CalcTextSize(probe.c_str()).x <= max_width) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  return lo == 0 ? std::string(kEllipsis)
                 : std::string(text.substr(0, lo)) + kEllipsis;
}

inline bool DungeonBrowserMatches(std::string_view query, int id,
                                  std::string_view name) {
  if (query.empty())
    return true;
  const std::string folded = DungeonBrowserFold(query);
  if (DungeonBrowserFold(name).find(folded) != std::string::npos)
    return true;
  char hex[16];
  std::snprintf(hex, sizeof(hex), "%03X", id);
  std::string_view number = folded;
  if (number.starts_with("0x"))
    number.remove_prefix(2);
  if (number.starts_with("$"))
    number.remove_prefix(1);
  return !number.empty() &&
         DungeonBrowserFold(hex).find(number) != std::string::npos;
}

template <typename DrawPreview>
bool DrawDungeonBrowserRow(int id, const std::string& name, bool selected,
                           DrawPreview preview, std::string_view badge = {},
                           bool show_tooltip = true) {
  const ImGuiStyle& style = ImGui::GetStyle();
  const float line_h = ImGui::GetTextLineHeight();
  const float pad = std::max(2.0f, style.FramePadding.y * 0.5f);
  const float height =
      std::max(ImGui::GetFrameHeight() + 4.0f, line_h + pad * 2.0f + 4.0f);
  const float preview_dim = std::max(16.0f, height - pad * 2.0f);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const bool pressed =
      ImGui::Selectable("##row", selected, 0, ImVec2(0, height));
  const ImVec2 max = ImGui::GetItemRectMax();
  if (ImGui::IsItemVisible()) {
    const bool rendered = preview(ImVec2(pos.x + pad, pos.y + pad),
                                  ImVec2(preview_dim, preview_dim));
    char hex[16];
    std::snprintf(hex, sizeof(hex), "%03X", id);
    const std::string id_text =
        badge.empty() ? std::string(hex) : std::string(badge);
    const float id_width = ImGui::CalcTextSize(id_text.c_str()).x;
    const float gap = std::max(4.0f, style.ItemInnerSpacing.x);
    const float name_x =
        pos.x + (rendered ? (pad * 2.0f + preview_dim + gap) : (pad + 2.0f));
    const float right_pad = pad * 2.0f;
    const float avail_name_w =
        std::max(0.0f, max.x - id_width - right_pad - gap - name_x);
    const std::string display_name =
        DungeonBrowserEllipsize(name, avail_name_w);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddText(ImVec2(name_x, pos.y + (height - line_h) * 0.5f),
                  ImGui::GetColorU32(ImGuiCol_Text), display_name.c_str());
    draw->AddText(
        ImVec2(max.x - id_width - right_pad, pos.y + (height - line_h) * 0.5f),
        ImGui::GetColorU32(ImGuiCol_TextDisabled), id_text.c_str());
  }
  if (show_tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s ($%03X)", name.c_str(), id);
  ImGui::LogText("%03X  %s\n", id, name.c_str());
  return pressed;
}

template <typename DrawPreview>
bool DrawDungeonBrowserIcon(int id, const std::string& name, bool selected,
                            float width, DrawPreview preview,
                            std::string_view badge = {},
                            bool show_tooltip = true) {
  width = std::max(width, 1.0f);
  const ImGuiStyle& style = ImGui::GetStyle();
  const float line_height = ImGui::GetTextLineHeight();
  const float padding = std::clamp(style.FramePadding.x * 0.6f, 2.0f,
                                   std::max(2.0f, width * 0.08f));
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const ImVec2 size(width, width + line_height * 2.0f + padding * 1.5f);
  // Keep the entry ID stable when the browser changes presentation.
  const bool pressed = ImGui::Selectable("##row", selected, 0, size);
  if (ImGui::IsItemVisible()) {
    char hex[16];
    std::snprintf(hex, sizeof(hex), "%03X", id);
    const std::string id_text =
        badge.empty() ? std::string(hex) : std::string(badge);
    const ImVec2 preview_size(std::max(1.0f, width - padding * 2.0f),
                              std::max(1.0f, width - padding * 2.0f));
    const float text_max_w = std::max(4.0f, width - padding * 2.0f);
    const std::string el_name = DungeonBrowserEllipsize(name, text_max_w);
    const std::string el_id = DungeonBrowserEllipsize(id_text, text_max_w);
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), true);
    if (!preview(ImVec2(pos.x + padding, pos.y + padding), preview_size)) {
      const ImVec2 label_size = ImGui::CalcTextSize(el_id.c_str());
      draw->AddText(ImVec2(pos.x + (width - label_size.x) * 0.5f,
                           pos.y + (width - line_height) * 0.5f),
                    ImGui::GetColorU32(ImGuiCol_TextDisabled), el_id.c_str());
    }
    draw->AddText(ImVec2(pos.x + padding, pos.y + width),
                  ImGui::GetColorU32(ImGuiCol_Text), el_name.c_str());
    draw->AddText(ImVec2(pos.x + padding, pos.y + width + line_height),
                  ImGui::GetColorU32(ImGuiCol_TextDisabled), el_id.c_str());
    draw->PopClipRect();
  }
  if (show_tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s ($%03X)%s%s", name.c_str(), id,
                      badge.empty() ? "" : " - ",
                      badge.empty() ? "" : std::string(badge).c_str());
  ImGui::LogText("%03X  %s\n", id, name.c_str());
  return pressed;
}

}  // namespace yaze::editor::workbench

#endif  // YAZE_APP_EDITOR_DUNGEON_UI_WORKBENCH_DUNGEON_BROWSER_H_
