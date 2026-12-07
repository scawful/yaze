#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_SELECTOR_VIEW_H
#define YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_SELECTOR_VIEW_H

#include <string>

#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

/**
 * @class Tile16SelectorView
 * @brief Displays the Tile16 palette for painting tiles on the overworld
 *
 * Provides a visual tile selector showing all available 16x16 tiles
 * that can be placed on the current overworld map.
 *
 * Uses ContentRegistry::Context to access the current OverworldEditor.
 * Self-registers via REGISTER_PANEL macro.
 */
class Tile16SelectorView : public WindowContent {
 public:
  Tile16SelectorView() = default;

  // WindowContent interface
  std::string GetId() const override { return "overworld.tile16_selector"; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override { return "Tile16"; }
  std::string GetIcon() const override { return ICON_MD_GRID_ON; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  // Starting width for the right column. The grid scales with the dock
  // after that, so this is not an exact lock.
  float GetPreferredWidth() const override;
  bool HasExactPreferredWidth() const override { return false; }
  bool PreferAutoHideTabBar() const override { return true; }
  bool IsVisibleByDefault() const override { return true; }
  void Draw(bool* p_open) override;

 private:
  std::string last_error_;
  std::string action_error_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_SELECTOR_VIEW_H
