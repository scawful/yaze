#include "app/editor/overworld/panels/overworld_item_list_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld_item.h"

namespace yaze::editor {
namespace {

bool ItemIdentityMatches(const zelda3::OverworldItem& lhs,
                         const zelda3::OverworldItem& rhs) {
  return lhs.id_ == rhs.id_ && lhs.room_map_id_ == rhs.room_map_id_ &&
         lhs.x_ == rhs.x_ && lhs.y_ == rhs.y_ && lhs.game_x_ == rhs.game_x_ &&
         lhs.game_y_ == rhs.game_y_ && lhs.bg2_ == rhs.bg2_;
}

std::string ToLower(std::string value) {
  std::transform(
      value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string ItemName(const zelda3::OverworldItem& item) {
  if (item.id_ < zelda3::kSecretItemNames.size()) {
    return zelda3::kSecretItemNames[item.id_];
  }
  return absl::StrFormat("Item 0x%02X", static_cast<int>(item.id_));
}

bool MatchesItemFilter(const zelda3::OverworldItem& item,
                       const std::string& lowered_filter) {
  if (lowered_filter.empty()) {
    return true;
  }

  const std::string name = ToLower(ItemName(item));
  const std::string id_hex =
      absl::StrFormat("%02x", static_cast<int>(item.id_));
  const std::string map_hex =
      absl::StrFormat("%02x", static_cast<int>(item.room_map_id_));
  const std::string pos = absl::StrFormat("%d,%d", item.x_, item.y_);

  return name.find(lowered_filter) != std::string::npos ||
         id_hex.find(lowered_filter) != std::string::npos ||
         map_hex.find(lowered_filter) != std::string::npos ||
         pos.find(lowered_filter) != std::string::npos;
}

}  // namespace

void OverworldItemListPanel::Draw(bool* p_open) {
  (void)p_open;
  auto* ow_editor = CurrentOverworldEditor();
  if (!ow_editor) {
    return;
  }
  if (ow_editor->is_lyra_preview()) {
    ImGui::TextDisabled("Lyra preview: item and sprite lists unavailable");
    return;
  }
  // Selecting this right-hand window starts item placement. Insert Item uses
  // the catalog popup instead.
  const bool focused =
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  if (focused && !was_focused_) {
    ow_editor->SetEntityEditMode(EntityEditMode::ITEMS);
  }
  was_focused_ = focused;

  auto* items = ow_editor->overworld().mutable_all_items();
  if (!items) {
    ImGui::TextDisabled(tr("No item list available."));
    return;
  }

  ImGui::InputTextWithHint("##ItemFilter", ICON_MD_FILTER_ALT " Filter items",
                           filter_buffer_, sizeof(filter_buffer_));
  ImGui::SameLine();
  ImGui::Checkbox(tr("World"), &current_world_only_);
  ImGui::SameLine();
  ImGui::Checkbox(tr("Map"), &current_map_only_);

  const ImGuiStyle& style = ImGui::GetStyle();
  const float avail = ImGui::GetContentRegionAvail().x;
  const char* sort_modes[] = {"Map + Position", "Item ID", "Name"};
  float sort_w = gui::ScaledPx(180.0f);
  for (const char* mode : sort_modes) {
    sort_w = std::max(sort_w, ImGui::CalcTextSize(mode).x +
                                  style.FramePadding.x * 2.0f +
                                  ImGui::GetFrameHeight());
  }
  ImGui::SetNextItemWidth(std::min(sort_w, avail));
  ImGui::Combo(tr("Sort"), &sort_mode_, sort_modes, IM_ARRAYSIZE(sort_modes));

  const std::string lowered_filter = ToLower(std::string(filter_buffer_));
  std::vector<size_t> filtered_indices;
  filtered_indices.reserve(items->size());

  const int current_map = ow_editor->current_map_id();
  const int current_world = ow_editor->current_world_id();

  for (size_t i = 0; i < items->size(); ++i) {
    const auto& item = items->at(i);
    if (item.deleted) {
      continue;
    }
    if (current_world_only_ && (item.room_map_id_ / 0x40) != current_world) {
      continue;
    }
    if (current_map_only_ && item.room_map_id_ != current_map) {
      continue;
    }
    if (!MatchesItemFilter(item, lowered_filter)) {
      continue;
    }
    filtered_indices.push_back(i);
  }

  auto sort_by_map_pos = [&](size_t lhs, size_t rhs) {
    const auto& a = items->at(lhs);
    const auto& b = items->at(rhs);
    if (a.room_map_id_ != b.room_map_id_) {
      return a.room_map_id_ < b.room_map_id_;
    }
    if (a.y_ != b.y_) {
      return a.y_ < b.y_;
    }
    if (a.x_ != b.x_) {
      return a.x_ < b.x_;
    }
    return a.id_ < b.id_;
  };
  auto sort_by_id = [&](size_t lhs, size_t rhs) {
    const auto& a = items->at(lhs);
    const auto& b = items->at(rhs);
    if (a.id_ != b.id_) {
      return a.id_ < b.id_;
    }
    return sort_by_map_pos(lhs, rhs);
  };
  auto sort_by_name = [&](size_t lhs, size_t rhs) {
    const auto& a = items->at(lhs);
    const auto& b = items->at(rhs);
    const std::string name_a = ItemName(a);
    const std::string name_b = ItemName(b);
    if (name_a != name_b) {
      return name_a < name_b;
    }
    return sort_by_map_pos(lhs, rhs);
  };

  switch (sort_mode_) {
    case 1:
      std::sort(filtered_indices.begin(), filtered_indices.end(), sort_by_id);
      break;
    case 2:
      std::sort(filtered_indices.begin(), filtered_indices.end(), sort_by_name);
      break;
    case 0:
    default:
      std::sort(filtered_indices.begin(), filtered_indices.end(),
                sort_by_map_pos);
      break;
  }

  const zelda3::OverworldItem* selected_item = ow_editor->GetSelectedItem();
  const bool has_selection = selected_item != nullptr;

  {
    gui::DisabledScope disabled(!has_selection);
    const char* dup_lbl = ICON_MD_CONTENT_COPY " Duplicate";
    const float dup_w =
        std::max(gui::ScaledPx(120.0f),
                 ImGui::CalcTextSize(dup_lbl).x + style.FramePadding.x * 2.0f);
    if (ImGui::Button(dup_lbl, ImVec2(dup_w, 0.0f))) {
      ow_editor->DuplicateSelectedItem();
      selected_item = ow_editor->GetSelectedItem();
    }
    ImGui::SameLine();
    const char* del_lbl = ICON_MD_DELETE " Delete";
    const float del_w =
        std::max(gui::ScaledPx(96.0f),
                 ImGui::CalcTextSize(del_lbl).x + style.FramePadding.x * 2.0f);
    if (ImGui::Button(del_lbl, ImVec2(del_w, 0.0f))) {
      ow_editor->DeleteSelectedItem();
      selected_item = ow_editor->GetSelectedItem();
    }
  }

  ImGui::SameLine();
  if (ImGui::GetContentRegionAvail().x < gui::ScaledPx(120.0f)) {
    ImGui::NewLine();
  }
  if (selected_item) {
    ImGui::TextDisabled(tr("Selected: 0x%02X @ (%d,%d)"),
                        static_cast<int>(selected_item->id_), selected_item->x_,
                        selected_item->y_);
  } else {
    ImGui::TextDisabled(tr("No item selected"));
  }

  ImGui::TextDisabled(tr("Total: %zu | Visible: %zu"), items->size(),
                      filtered_indices.size());
  ImGui::SameLine();
  ImGui::TextDisabled("(?)");
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s", tr("Shortcuts: Ctrl+D duplicate, arrows nudge, Shift+arrows "
                 "nudge by 16px"));
  }

  if (ImGui::BeginTable("##OverworldItemListTable", 6,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Resizable |
                            ImGuiTableFlags_SizingStretchProp |
                            ImGuiTableFlags_ScrollY,
                        ImVec2(0.0f, 0.0f))) {
    const float cell_pad = style.CellPadding.x * 2.0f;
    ImGui::TableSetupColumn(
        gui::ColumnLabel("", "select").c_str(),
        ImGuiTableColumnFlags_WidthFixed,
        std::max(gui::ScaledPx(30.0f), ImGui::GetFrameHeight() + cell_pad));
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("ID"), "id").c_str(),
                            ImGuiTableColumnFlags_WidthFixed,
                            std::max(gui::ScaledPx(42.0f),
                                     ImGui::CalcTextSize("0xFF").x + cell_pad));
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Name"), "name").c_str(),
                            ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Map"), "map").c_str(),
                            ImGuiTableColumnFlags_WidthFixed,
                            std::max(gui::ScaledPx(54.0f),
                                     ImGui::CalcTextSize("0xFF").x + cell_pad));
    ImGui::TableSetupColumn(
        gui::ColumnLabel(tr("World XY"), "world_xy").c_str(),
        ImGuiTableColumnFlags_WidthFixed,
        std::max(gui::ScaledPx(118.0f),
                 ImGui::CalcTextSize("4096, 4096").x + cell_pad));
    ImGui::TableSetupColumn(
        gui::ColumnLabel(tr("Game XY"), "game_xy").c_str(),
        ImGuiTableColumnFlags_WidthFixed,
        std::max(gui::ScaledPx(86.0f),
                 ImGui::CalcTextSize("63, 63").x + cell_pad));
    ImGui::TableHeadersRow();

    for (size_t visible_row = 0; visible_row < filtered_indices.size();
         ++visible_row) {
      const size_t index = filtered_indices[visible_row];
      const auto& item = items->at(index);
      const bool is_selected =
          selected_item && ItemIdentityMatches(item, *selected_item);

      ImGui::TableNextRow();

      ImGui::TableNextColumn();
      if (gui::CenteredIconButton(
              absl::StrFormat("%s##select_item_%zu",
                              is_selected ? ICON_MD_RADIO_BUTTON_CHECKED
                                          : ICON_MD_RADIO_BUTTON_UNCHECKED,
                              index)
                  .c_str(),
              ImGui::GetFrameHeight())) {
        ow_editor->SelectItemByIdentity(item);
        selected_item = ow_editor->GetSelectedItem();
      }

      ImGui::TableNextColumn();
      ImGui::Text(tr("0x%02X"), static_cast<int>(item.id_));

      ImGui::TableNextColumn();
      ImGui::TextUnformatted(ItemName(item).c_str());

      ImGui::TableNextColumn();
      if (item.room_map_id_ == current_map) {
        ImGui::TextColored(gui::GetSuccessColor(), "%02X",
                           static_cast<int>(item.room_map_id_));
      } else {
        ImGui::Text("%02X", static_cast<int>(item.room_map_id_));
      }

      ImGui::TableNextColumn();
      ImGui::Text("%4d, %4d", item.x_, item.y_);

      ImGui::TableNextColumn();
      ImGui::Text("%2d, %2d", item.game_x_, item.game_y_);
    }

    ImGui::EndTable();
  }
}

REGISTER_PANEL(OverworldItemListPanel);

}  // namespace yaze::editor
