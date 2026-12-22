#ifndef YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_OWNERSHIP_MENU_H_
#define YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_OWNERSHIP_MENU_H_

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/canvas/item_context_menu.h"
#include "app/gui/core/icons.h"
#include "core/dungeon_registry_edit.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

// "Belongs to" for one room, shared by the room matrix and the room list.
// Projects without a dungeon list get no menu.
class RoomOwnershipMenu {
 public:
  using AssignCallback = std::function<absl::Status(
      int room_id, const std::string& dungeon_id,
      const std::optional<core::NewDungeon>& create)>;

  void SetCallback(AssignCallback callback) { assign_ = std::move(callback); }

  void Reset() {
    request_open_ = false;
    room_id_ = -1;
    error_.clear();
  }

  void Append(const project::YazeProject* project, int room_id,
              std::vector<gui::MenuItemSpec>& items) {
    if (!assign_ || !project || !project->hack_manifest.HasProjectRegistry())
      return;
    const auto* owner =
        dungeon_project_labels::FindDungeonForRoom(project, room_id);
    const std::string owner_id = owner ? owner->id : std::string();

    gui::MenuItemSpec menu;
    menu.label = tr("Belongs to");
    menu.icon = ICON_MD_ACCOUNT_TREE;
    const auto add = [&](std::string label, const std::string& id) {
      gui::MenuItemSpec item(std::move(label), [this, room_id, id]() {
        (void)assign_(room_id, id, std::nullopt);
      });
      const bool current = id == owner_id;
      item.checked_condition = [current]() {
        return current;
      };
      item.enabled_condition = [current]() {
        return !current;
      };
      menu.subitems.push_back(std::move(item));
    };
    for (const auto& dungeon :
         project->hack_manifest.project_registry().dungeons) {
      if (!dungeon.id.empty())
        add(dungeon_project_labels::FormatDungeonName(dungeon), dungeon.id);
    }
    if (!menu.subitems.empty())
      menu.subitems.back().separator_after = true;
    add(tr("No dungeon"), "");
    menu.subitems.emplace_back(tr("New Dungeon..."), [this, room_id]() {
      room_id_ = room_id;
      name_[0] = code_[0] = '\0';
      error_.clear();
      request_open_ = true;
    });
    items.push_back(std::move(menu));
  }

  // Call once per frame, outside any menu.
  void DrawNewDungeonPopup() {
    const char* title = tr("New dungeon##RoomOwnership");
    if (request_open_) {
      request_open_ = false;
      ImGui::OpenPopup(title);
    }
    if (!ImGui::BeginPopupModal(title, nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize))
      return;
    ImGui::Text(tr("Starts with room $%03X"), room_id_);
    if (ImGui::IsWindowAppearing())
      ImGui::SetKeyboardFocusHere();
    ImGui::InputText(tr("Name"), name_, sizeof(name_));
    gui::AutoRegisterLastItem("input", "NewDungeonName");
    const bool enter = ImGui::InputText(
        tr("Short code"), code_, sizeof(code_),
        ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_CharsNoBlank |
            ImGuiInputTextFlags_EnterReturnsTrue);
    gui::AutoRegisterLastItem("input", "NewDungeonCode");
    if (!error_.empty())
      ImGui::TextWrapped("%s", error_.c_str());
    const bool ready = assign_ && name_[0] != '\0' && code_[0] != '\0';
    ImGui::BeginDisabled(!ready);
    const bool create = ImGui::Button(tr("Create"));
    ImGui::EndDisabled();
    gui::AutoRegisterLastItem("button", "NewDungeonCreate");
    if (ready && (create || enter)) {
      const auto status = assign_(room_id_, "", core::NewDungeon{code_, name_});
      error_ = std::string(status.message());
      if (status.ok())
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape))
      ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

 private:
  AssignCallback assign_;
  bool request_open_ = false;
  int room_id_ = -1;
  char name_[64] = {};
  char code_[12] = {};
  std::string error_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_OWNERSHIP_MENU_H_
