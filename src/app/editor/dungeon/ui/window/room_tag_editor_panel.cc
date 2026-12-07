// Related header
#include "room_tag_editor_panel.h"
#include "util/i18n/tr.h"

// C++ standard library headers
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

// Third-party library headers
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "imgui/imgui.h"

// Project headers
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "core/hack_manifest.h"
#include "core/project.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/resource_labels.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::editor {

void RoomTagEditorPanel::Draw(bool* p_open) {
  if (!rooms_) {
    ImGui::TextDisabled(tr("No room data available."));
    return;
  }

  if (cache_dirty_) {
    RebuildRoomCountCache();
  }

  DrawTagTable();

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  DrawQuickAssign();
}

void RoomTagEditorPanel::DrawTagTable() {
  const auto& vanilla_tags = zelda3::Zelda3Labels::GetRoomTagNames();
  const int num_tags = static_cast<int>(vanilla_tags.size());
  const bool has_manifest = project_ && project_->hack_manifest.loaded();

  // Filter input with inline clear button
  const bool has_filter = filter_text_[0] != '\0';
  const float clear_w =
      has_filter
          ? (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x)
          : 0.0f;
  ImGui::SetNextItemWidth(
      std::max(1.0f, ImGui::GetContentRegionAvail().x - clear_w));
  ImGui::InputTextWithHint(
      "##TagFilter", ICON_MD_SEARCH " Filter tags by name, flag, or hex...",
      filter_text_, sizeof(filter_text_));
  gui::AutoRegisterLastItem("input_text", "room_tag_filter",
                            "Filter dungeon room tags");
  if (has_filter) {
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (gui::SmallIconButton(ICON_MD_CLEAR "##ClearTagFilter")) {
      filter_text_[0] = '\0';
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Clear tag filter"));
    }
  }

  std::string filter_lower;
  if (filter_text_[0] != '\0') {
    filter_lower = filter_text_;
    std::transform(
        filter_lower.begin(), filter_lower.end(), filter_lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  }

  struct MatchingTag {
    int index;
    std::optional<core::RoomTagEntry> manifest_tag;
  };
  std::vector<MatchingTag> matching_tags;
  matching_tags.reserve(num_tags);
  for (int i = 0; i < num_tags; ++i) {
    std::optional<core::RoomTagEntry> manifest_tag;
    if (has_manifest) {
      manifest_tag =
          project_->hack_manifest.GetRoomTag(static_cast<uint8_t>(i));
    }
    if (!filter_lower.empty()) {
      std::string searchable = vanilla_tags[i];
      if (manifest_tag.has_value()) {
        searchable += " " + manifest_tag->name;
        searchable += " " + manifest_tag->feature_flag;
      }
      searchable += " " + absl::StrFormat("$%02X %02X", i, i);
      std::transform(
          searchable.begin(), searchable.end(), searchable.begin(),
          [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (searchable.find(filter_lower) == std::string::npos) {
        continue;
      }
    }
    matching_tags.push_back({i, std::move(manifest_tag)});
  }

  if (!filter_lower.empty()) {
    gui::ScopedTabularFont tabular_font;
    ImGui::TextDisabled(tr("Showing %zu of %d tags"), matching_tags.size(),
                        num_tags);
  }

  ImGui::Spacing();

  const float quick_assign_h = ImGui::GetFrameHeightWithSpacing() * 4.5f;
  const float available_height =
      std::max(ImGui::GetFrameHeight() * 6.0f,
               ImGui::GetContentRegionAvail().y - quick_assign_h);

  if (matching_tags.empty()) {
    ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No room tags match \"%s\"",
                        filter_text_);
    if (filter_text_[0] != '\0') {
      if (ImGui::SmallButton(ICON_MD_CLEAR
                             " Clear filter##ClearTagFilterEmpty")) {
        filter_text_[0] = '\0';
      }
      gui::AutoRegisterLastItem("button", "clear_room_tag_filter",
                                "Clear active room tag filter");
    }
    return;
  }

  const ImGuiTableFlags table_flags =
      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
      ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
      ImGuiTableFlags_SizingFixedFit;

  if (!ImGui::BeginTable("##RoomTagTable", 6, table_flags,
                         ImVec2(0, available_height))) {
    return;
  }

  const float cell_pad = ImGui::GetStyle().CellPadding.x * 2.0f;
  const float font_size = ImGui::GetFontSize();
  float slot_col_w = 0.0f;
  float rooms_col_w = 0.0f;
  {
    gui::ScopedTabularFont tabular_font;
    slot_col_w =
        std::max(ImGui::CalcTextSize("$FF").x, ImGui::CalcTextSize("Slot").x) +
        cell_pad;
    rooms_col_w =
        std::max(ImGui::CalcTextSize("999").x, ImGui::CalcTextSize("Rooms").x) +
        cell_pad * 1.5f;
  }
  const float status_col_w = std::max(ImGui::CalcTextSize("Available").x,
                                      ImGui::CalcTextSize("Status").x) +
                             cell_pad * 1.5f;

  ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed, slot_col_w);
  ImGui::TableSetupColumn("Vanilla Name", ImGuiTableColumnFlags_WidthFixed,
                          font_size * 10.5f);
  ImGui::TableSetupColumn("ASM Label", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("Feature Flag", ImGuiTableColumnFlags_WidthFixed,
                          font_size * 11.5f);
  ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed,
                          status_col_w);
  ImGui::TableSetupColumn("Rooms", ImGuiTableColumnFlags_WidthFixed,
                          rooms_col_w);
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableHeadersRow();

  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(matching_tags.size()));
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      const int i = matching_tags[row].index;
      const auto& manifest_tag = matching_tags[row].manifest_tag;
      const std::string& vanilla_name = vanilla_tags[i];

      ImGui::TableNextRow();

      // Column: Slot
      ImGui::TableNextColumn();
      {
        gui::ScopedTabularFont tabular_font;
        ImGui::Text("$%02X", i);
      }

      // Column: Vanilla Name
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(vanilla_name.c_str());

      // Column: ASM Label
      ImGui::TableNextColumn();
      if (manifest_tag.has_value() && !manifest_tag->name.empty()) {
        ImGui::TextUnformatted(manifest_tag->name.c_str());
      } else {
        ImGui::TextDisabled("--");
      }

      // Column: Feature Flag (non-color-only status icon + label)
      ImGui::TableNextColumn();
      if (manifest_tag.has_value() && !manifest_tag->feature_flag.empty()) {
        if (manifest_tag->enabled) {
          ImGui::TextColored(gui::GetSuccessColor(), ICON_MD_CHECK_CIRCLE);
        } else {
          ImGui::TextColored(gui::GetErrorColor(), ICON_MD_CANCEL);
        }
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::TextUnformatted(manifest_tag->feature_flag.c_str());
      } else {
        ImGui::TextDisabled("--");
      }

      // Column: Status
      ImGui::TableNextColumn();
      if (manifest_tag.has_value() && manifest_tag->enabled) {
        ImGui::TextColored(gui::GetSuccessColor(), tr("Active"));
      } else if (manifest_tag.has_value() && !manifest_tag->enabled) {
        ImGui::TextColored(gui::GetErrorColor(), tr("Disabled"));
      } else if (vanilla_name == "Nothing") {
        ImGui::TextColored(gui::GetDisabledColor(), tr("Available"));
      } else {
        ImGui::TextColored(gui::GetInfoColor(), tr("Vanilla"));
      }

      // Column: Rooms
      ImGui::TableNextColumn();
      {
        gui::ScopedTabularFont tabular_font;
        auto it = tag_usage_count_.find(i);
        int count = (it != tag_usage_count_.end()) ? it->second : 0;
        if (count > 0) {
          ImGui::Text("%d", count);
        } else {
          ImGui::TextDisabled("0");
        }
      }
    }
  }

  ImGui::EndTable();
}

void RoomTagEditorPanel::DrawQuickAssign() {
  if (!rooms_ || current_room_id_ < 0 ||
      current_room_id_ >= static_cast<int>(rooms_->size())) {
    ImGui::TextDisabled(tr("No room selected."));
    return;
  }

  gui::AutoWidgetScope automation_scope("Dungeon/RoomTags");
  auto& room = (*rooms_)[current_room_id_];

  {
    gui::ScopedTabularFont tabular_font;
    ImGui::Text(ICON_MD_GRID_ON " Current Room: 0x%03X", current_room_id_);
  }
  ImGui::Spacing();

  const auto& vanilla_tags = zelda3::Zelda3Labels::GetRoomTagNames();
  const int num_tags = static_cast<int>(vanilla_tags.size());

  // Helper to build tag display name with manifest info
  auto get_tag_display_name = [&](int tag_idx) -> std::string {
    std::string label = zelda3::GetRoomTagLabel(tag_idx);
    if (project_ && project_->hack_manifest.loaded()) {
      auto tag =
          project_->hack_manifest.GetRoomTag(static_cast<uint8_t>(tag_idx));
      if (tag.has_value() && !tag->enabled) {
        return absl::StrCat(label, " (disabled",
                            tag->feature_flag.empty()
                                ? ")"
                                : absl::StrCat(" by ", tag->feature_flag, ")"));
      }
    }
    return label;
  };

  // Tag1 combo
  int tag1_val = static_cast<int>(room.tag1());
  int tag1_idx = tag1_val;
  auto tag1_display = get_tag_display_name(tag1_idx);

  ImGui::TextDisabled(ICON_MD_LABEL);
  ImGui::SameLine(0, 4);
  ImGui::Text(tr("Tag 1:"));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1);
  const bool tag1_open = ImGui::BeginCombo("##QuickTag1", tag1_display.c_str());
  gui::AutoRegisterLastItem("combo", "Tag1", "Room tag 1");
  if (tag1_open) {
    for (int i = 0; i < num_tags; i++) {
      auto item_label = get_tag_display_name(i);
      if (ImGui::Selectable(item_label.c_str(), tag1_idx == i)) {
        const auto status =
            on_metadata_edit_
                ? on_metadata_edit_(
                      current_room_id_,
                      {.field = RoomMetadataField::kTag1, .value = i})
                : absl::FailedPreconditionError(
                      "Room metadata editing is unavailable.");
        edit_error_ =
            status.ok() ? std::string() : std::string(status.message());
        cache_dirty_ |= status.ok();
      }
      gui::AutoRegisterLastItem("selectable", absl::StrFormat("Tag1/%d", i));
    }
    ImGui::EndCombo();
  }

  // Tag2 combo
  int tag2_val = static_cast<int>(room.tag2());
  int tag2_idx = tag2_val;
  auto tag2_display = get_tag_display_name(tag2_idx);

  ImGui::TextDisabled(ICON_MD_LABEL_OUTLINE);
  ImGui::SameLine(0, 4);
  ImGui::Text(tr("Tag 2:"));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1);
  const bool tag2_open = ImGui::BeginCombo("##QuickTag2", tag2_display.c_str());
  gui::AutoRegisterLastItem("combo", "Tag2", "Room tag 2");
  if (tag2_open) {
    for (int i = 0; i < num_tags; i++) {
      auto item_label = get_tag_display_name(i);
      if (ImGui::Selectable(item_label.c_str(), tag2_idx == i)) {
        const auto status =
            on_metadata_edit_
                ? on_metadata_edit_(
                      current_room_id_,
                      {.field = RoomMetadataField::kTag2, .value = i})
                : absl::FailedPreconditionError(
                      "Room metadata editing is unavailable.");
        edit_error_ =
            status.ok() ? std::string() : std::string(status.message());
        cache_dirty_ |= status.ok();
      }
      gui::AutoRegisterLastItem("selectable", absl::StrFormat("Tag2/%d", i));
    }
    ImGui::EndCombo();
  }
  if (!edit_error_.empty()) {
    ImGui::TextWrapped("Edit not applied: %s", edit_error_.c_str());
  }
}

void RoomTagEditorPanel::RebuildRoomCountCache() {
  tag_usage_count_.clear();

  if (!rooms_) {
    cache_dirty_ = false;
    return;
  }

  for (size_t i = 0; i < rooms_->size(); i++) {
    const auto& room = (*rooms_)[i];
    if (!room.IsLoaded()) {
      continue;
    }
    int t1 = static_cast<int>(room.tag1());
    int t2 = static_cast<int>(room.tag2());
    tag_usage_count_[t1]++;
    tag_usage_count_[t2]++;
  }

  cache_dirty_ = false;
}

}  // namespace yaze::editor
