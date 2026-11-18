#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_CANVAS_OVERWORLD_CANVAS_VIEW_H
#define YAZE_APP_EDITOR_OVERWORLD_UI_CANVAS_OVERWORLD_CANVAS_VIEW_H

#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

/**
 * @class OverworldCanvasView
 * @brief WindowContent wrapper for the main overworld canvas.
 *
 * Handles the display of the overworld map and associated tools.
 *
 * Uses ContentRegistry::Context to access the current OverworldEditor.
 * Self-registers via REGISTER_PANEL macro.
 */
class OverworldCanvasView : public WindowContent {
 public:
  OverworldCanvasView() = default;

  // WindowContent interface
  std::string GetId() const override { return "overworld.canvas"; }
  std::string GetDisplayName() const override { return "Overworld Canvas"; }
  std::string GetIcon() const override { return ICON_MD_MAP; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }
  std::string GetShortcutHint() const override { return "Ctrl+Shift+O"; }
  int GetPriority() const override { return 5; }
  std::string GetWorkflowGroup() const override {
    return "Core";
  }  // Show first
  bool PreferAutoHideTabBar() const override { return true; }
  bool IsVisibleByDefault() const override { return true; }

  void Draw(bool* p_open) override;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_CANVAS_OVERWORLD_CANVAS_VIEW_H
