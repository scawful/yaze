#ifndef YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_ROOM_PROPERTIES_PANEL_H
#define YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_ROOM_PROPERTIES_PANEL_H

#include <functional>
#include <string>

#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_room_property_controls.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/inspectors/dungeon_destination_editor.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

/**
 * @brief Modular standalone/dockable panel exposing the active room's header
 *        metadata, graphics/palette/kit controls, and warps/stairs.
 *
 * Uses OptionalPopOut() so users can show, dock, or pop out Room Properties
 * independently from the left WindowSidebar while preserving the Workbench's
 * compact default layout.
 */
class DungeonRoomPropertiesPanel : public WindowContent {
 public:
  DungeonRoomPropertiesPanel(
      int* current_room_id, DungeonRoomStore* rooms,
      std::function<DungeonCanvasViewer*()> viewer_provider,
      std::function<bool()> rom_loaded_check)
      : current_room_id_(current_room_id),
        rooms_(rooms),
        viewer_provider_(std::move(viewer_provider)),
        rom_loaded_check_(std::move(rom_loaded_check)) {}

  std::string GetId() const override { return "dungeon.room_properties"; }
  std::string GetDisplayName() const override { return "Room Properties"; }
  std::string GetIcon() const override { return ICON_MD_TUNE; }
  std::string GetEditorCategory() const override { return "Dungeon"; }
  std::string GetWorkflowGroup() const override { return "Core"; }
  int GetPriority() const override { return 15; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  bool IsEnabled() const override {
    return !rom_loaded_check_ || rom_loaded_check_();
  }
  std::string GetDisabledTooltip() const override {
    return "Load a ROM to inspect and edit dungeon room properties";
  }

  void Draw(bool* /*p_open*/) override {
    DungeonCanvasViewer* viewer =
        viewer_provider_ ? viewer_provider_() : nullptr;
    if (!viewer || !rooms_ || !current_room_id_ || *current_room_id_ < 0 ||
        *current_room_id_ >= static_cast<int>(rooms_->size())) {
      ImGui::TextDisabled(tr("Open a dungeon room to edit properties."));
      return;
    }

    const int room_id = *current_room_id_;
    auto& room = (*rooms_)[room_id];
    DrawDungeonRoomPropertyFields(*viewer, room, room_id,
                                  RoomPropertyLayout::kFull);
    ImGui::Spacing();
    ImGui::SeparatorText(tr("Warps & stairs"));
    DrawDungeonDestinationEditor(*viewer);
  }

 private:
  int* current_room_id_ = nullptr;
  DungeonRoomStore* rooms_ = nullptr;
  std::function<DungeonCanvasViewer*()> viewer_provider_;
  std::function<bool()> rom_loaded_check_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_DUNGEON_ROOM_PROPERTIES_PANEL_H
