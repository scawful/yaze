#ifndef YAZE_APP_EDITOR_OVERWORLD_PANELS_OVERWORLD_ITEM_LIST_PANEL_H
#define YAZE_APP_EDITOR_OVERWORLD_PANELS_OVERWORLD_ITEM_LIST_PANEL_H

#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

/**
 * @class OverworldItemListPanel
 * @brief Filterable list view for overworld items with quick selection/actions.
 */
class OverworldItemListPanel : public EditorPanel {
 public:
  OverworldItemListPanel() = default;

  std::string GetId() const override { return "overworld.item_list"; }
  std::string GetDisplayName() const override { return "Item List"; }
  std::string GetIcon() const override { return ICON_MD_LIST; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::EmbeddedTool().WithHost(
        "Overworld canvas entity context menu");
  }
  std::string GetShortcutHint() const override { return "Ctrl+Shift+I"; }
  int GetPriority() const override { return 26; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  float GetPreferredWidth() const override { return 420.0f; }

  void Draw(bool* p_open) override;

 private:
  bool was_focused_ = false;
  char filter_buffer_[64] = "";
  bool current_world_only_ = true;
  bool current_map_only_ = false;
  int sort_mode_ = 0;  // 0=Map+Pos, 1=ID, 2=Name
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_PANELS_OVERWORLD_ITEM_LIST_PANEL_H
