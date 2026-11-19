#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_EDITOR_VIEW_H
#define YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_EDITOR_VIEW_H

#include <string>

#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

/**
 * @class Tile16EditorView
 * @brief WindowContent wrapper for Tile16Editor
 *
 * Provides a dockable panel interface for the Tile16 editor.
 * Menu items from the original MenuBar are available through a context menu.
 *
 * Uses ContentRegistry::Context to access the current OverworldEditor,
 * then accesses its tile16_editor() member.
 * Self-registers via REGISTER_PANEL macro.
 */
class Tile16EditorView : public WindowContent {
 public:
  Tile16EditorView() = default;

  // WindowContent interface
  std::string GetId() const override { return "overworld.tile16_editor"; }
  std::string GetDisplayName() const override { return "Tile16 Editor"; }
  std::string GetIcon() const override { return ICON_MD_EDIT; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::EmbeddedTool().WithHost(
        "Overworld canvas context menu");
  }
  int GetPriority() const override { return 15; }  // After selector (10)
  std::string GetWorkflowGroup() const override { return "Editors"; }
  float GetPreferredWidth() const override { return 1180.0f; }
  float GetPreferredHeight() const override { return 760.0f; }
  bool PrefersFloating() const override { return true; }

  void Draw(bool* p_open) override;

 private:
  std::string last_error_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_EDITOR_VIEW_H
