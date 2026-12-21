#ifndef YAZE_APP_EDITOR_DUNGEON_INSPECTORS_DUNGEON_SPRITE_VARIANT_PICKER_H_
#define YAZE_APP_EDITOR_DUNGEON_INSPECTORS_DUNGEON_SPRITE_VARIANT_PICKER_H_

#include <array>
#include <string>

#include "absl/strings/str_format.h"
#include "app/gui/automation/widget_auto_register.h"
#include "imgui/imgui.h"
#include "zelda3/sprite/sprite_directory.h"

namespace yaze::editor {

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
  bool DrawPicker(int& subtype) const {
    int count = 0;
    for (const auto* row : rows_)
      count += row != nullptr;
    if (count == 0 || (count == 1 && Find(subtype)))
      return false;
    const auto* current = Find(subtype);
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
    if (!open)
      return false;
    bool changed = false;
    for (const auto* option : rows_) {
      if (!option)
        continue;
      const auto label =
          absl::StrFormat("$%02X  %s", option->subtype, option->label);
      const bool active = option->subtype == subtype;
      if (ImGui::Selectable(label.c_str(), active) && !active) {
        subtype = option->subtype;
        changed = true;
      }
      gui::AutoRegisterLastItem(
          "selectable", absl::StrFormat("SpriteVariant/%02X", option->subtype));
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
    return changed;
  }

 private:
  std::array<const zelda3::SpriteDirectoryVariant*, 32> rows_{};
};

}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_DUNGEON_INSPECTORS_DUNGEON_SPRITE_VARIANT_PICKER_H_
