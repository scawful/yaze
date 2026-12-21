#ifndef YAZE_APP_EDITOR_DUNGEON_INSPECTORS_DUNGEON_SPRITE_VARIANT_PICKER_H_
#define YAZE_APP_EDITOR_DUNGEON_INSPECTORS_DUNGEON_SPRITE_VARIANT_PICKER_H_

#include <array>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>

#include "absl/strings/str_format.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "zelda3/sprite/sprite_directory.h"

namespace yaze::editor {

// Evaluates a catalog variant's `room_scope` against a dungeon room ID.
// Returns true when explicitly unrestricted/matching, false when definitively
// scoped to other rooms or overworld-only, and std::nullopt when free-form or
// ambiguous (so callers never invent false warnings).
inline std::optional<bool> RoomScopeMatchesDungeonRoom(std::string_view scope,
                                                       int room_id) {
  auto is_space = [](unsigned char c) {
    return std::isspace(c) != 0;
  };
  while (!scope.empty() && is_space(static_cast<unsigned char>(scope.front())))
    scope.remove_prefix(1);
  while (!scope.empty() && is_space(static_cast<unsigned char>(scope.back())))
    scope.remove_suffix(1);
  if (scope.empty() || scope == "Any" || scope == "Default" ||
      scope == "Indoors") {
    return true;
  }

  std::string lower;
  lower.reserve(scope.size());
  for (unsigned char c : scope) {
    lower.push_back(static_cast<char>(std::tolower(c)));
  }
  if (lower.rfind("any /", 0) == 0 || lower.rfind("any/", 0) == 0) {
    return true;
  }

  auto parse_hex = [&](size_t& pos) -> std::optional<int> {
    if (pos >= lower.size() || lower[pos] != '$')
      return std::nullopt;
    size_t cur = pos + 1;
    int value = 0;
    size_t digits = 0;
    while (cur < lower.size()) {
      const char ch = lower[cur];
      int d = -1;
      if (ch >= '0' && ch <= '9')
        d = ch - '0';
      else if (ch >= 'a' && ch <= 'f')
        d = 10 + (ch - 'a');
      else
        break;
      value = (value << 4) | d;
      ++digits;
      ++cur;
      if (digits > 4)
        return std::nullopt;
    }
    if (digits == 0)
      return std::nullopt;
    pos = cur;
    return value;
  };

  size_t room_pos = lower.find("rooms");
  size_t token_len = 5;
  if (room_pos == std::string::npos) {
    room_pos = lower.find("room");
    token_len = 4;
  }
  if (room_pos != std::string::npos) {
    size_t pos = room_pos + token_len;
    bool parsed_any = false;
    bool matched = false;
    while (pos < lower.size()) {
      while (pos < lower.size() &&
             (is_space(static_cast<unsigned char>(lower[pos])) ||
              lower[pos] == '/' || lower[pos] == ',')) {
        ++pos;
      }
      if (pos >= lower.size() || lower[pos] != '$')
        break;
      const auto start = parse_hex(pos);
      if (!start.has_value())
        break;
      parsed_any = true;
      int end = *start;
      if (pos < lower.size() && lower[pos] == '-') {
        size_t range_pos = pos + 1;
        if (const auto rhs = parse_hex(range_pos); rhs.has_value()) {
          end = *rhs;
          pos = range_pos;
        }
      }
      if (room_id >= *start && room_id <= end) {
        matched = true;
      }
    }
    if (parsed_any)
      return matched;
    return std::nullopt;
  }

  if (lower == "overworld" || lower.rfind("ow ", 0) == 0 ||
      lower.rfind("sw ", 0) == 0) {
    return false;
  }
  return std::nullopt;
}

// Only the five-bit subtype is written to a dungeon sprite. Some projects
// reuse one value for unrelated NPCs based on room or outdoor world. Never
// claim a role that can't be selected by that field alone.
class DungeonSpriteVariants {
 public:
  explicit DungeonSpriteVariants(const zelda3::SpriteDirectoryEntry* entry) {
    if (!entry)
      return;
    std::array<bool, 32> seen{};
    for (const auto& option : entry->variants) {
      const int type = option.subtype;
      if (type < 0 || type >= 32 ||
          !(option.world_scope.empty() || option.world_scope == "Any" ||
            option.world_scope == "UW"))
        continue;
      rows_[type] = seen[type] || option.label.empty() ? nullptr : &option;
      seen[type] = true;
    }
  }

  const zelda3::SpriteDirectoryVariant* Find(int subtype) const {
    return subtype >= 0 && subtype < 32 ? rows_[subtype] : nullptr;
  }

  // Selecting a brush changes no room data. Inspector edits go through
  // EditSpriteGuarded with the other properties in a single mutation.
  bool DrawPicker(int& subtype,
                  std::optional<int> room_id = std::nullopt) const {
    int count = 0;
    for (const auto* row : rows_)
      count += row != nullptr;
    const auto* current = Find(subtype);
    const bool current_outside =
        room_id.has_value() && current != nullptr &&
        RoomScopeMatchesDungeonRoom(current->room_scope, *room_id) == false;
    if (count == 0 || (count == 1 && current && !current_outside))
      return false;
    const auto preview = absl::StrFormat(
        "$%02X  %s", subtype,
        current ? current->label : std::string("Unlisted subtype"));
    ImGui::TextUnformatted("Variant");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    const bool open = ImGui::BeginCombo("##SpriteVariant", preview.c_str());
    gui::AutoRegisterLastItem("combo", "SpriteVariant");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s\nHold Alt over a variant for placement details.",
                        preview.c_str());
    bool changed = false;
    if (open) {
      for (const auto* option : rows_) {
        if (!option)
          continue;
        const bool outside =
            room_id.has_value() &&
            RoomScopeMatchesDungeonRoom(option->room_scope, *room_id) == false;
        const auto label =
            outside
                ? absl::StrFormat("$%02X  %s (outside room)", option->subtype,
                                  option->label)
                : absl::StrFormat("$%02X  %s", option->subtype, option->label);
        const bool active = option->subtype == subtype;
        if (outside) {
          gui::StyleColorGuard warn_color(ImGuiCol_Text, gui::GetWarningVec4());
          if (ImGui::Selectable(label.c_str(), active) && !active) {
            subtype = option->subtype;
            changed = true;
          }
        } else if (ImGui::Selectable(label.c_str(), active) && !active) {
          subtype = option->subtype;
          changed = true;
        }
        gui::AutoRegisterLastItem(
            "selectable",
            absl::StrFormat("SpriteVariant/%02X", option->subtype));
        if (active)
          ImGui::SetItemDefaultFocus();
        if (ImGui::GetIO().KeyAlt && ImGui::IsItemHovered()) {
          ImGui::BeginTooltip();
          ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26);
          ImGui::TextUnformatted(option->label.c_str());
          if (!option->room_scope.empty() && option->room_scope != "Any")
            ImGui::TextUnformatted(option->room_scope.c_str());
          const auto& help = option->placement_notes.empty()
                                 ? option->notes
                                 : option->placement_notes;
          if (!help.empty())
            ImGui::TextUnformatted(help.c_str());
          ImGui::PopTextWrapPos();
          ImGui::EndTooltip();
        }
      }
      ImGui::EndCombo();
    }
    const auto* selected = Find(subtype);
    if (room_id.has_value() && selected != nullptr &&
        RoomScopeMatchesDungeonRoom(selected->room_scope, *room_id) == false) {
      gui::StyleColorGuard warn_color(ImGuiCol_Text, gui::GetWarningVec4());
      ImGui::TextWrapped("Variant scope: %s (outside room $%03X)",
                         selected->room_scope.c_str(), *room_id);
    }
    return changed;
  }

 private:
  std::array<const zelda3::SpriteDirectoryVariant*, 32> rows_{};
};

}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_DUNGEON_INSPECTORS_DUNGEON_SPRITE_VARIANT_PICKER_H_
