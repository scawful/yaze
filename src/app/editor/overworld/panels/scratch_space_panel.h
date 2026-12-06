#ifndef YAZE_APP_EDITOR_OVERWORLD_PANELS_SCRATCH_SPACE_PANEL_H
#define YAZE_APP_EDITOR_OVERWORLD_PANELS_SCRATCH_SPACE_PANEL_H

#include <string>

#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

/**
 * @class ScratchSpacePanel
 * @brief Provides a scratch workspace for layout planning and clipboard operations
 *
 * Offers a resizable multi-page workspace and aspect-locked canvas for
 * experimenting with Tile16 arrangements before committing them to Overworld
 * maps or saving them as reusable brushes.
 *
 * Uses ContentRegistry::Context to access the current OverworldEditor.
 * Self-registers via REGISTER_PANEL macro.
 */
class ScratchSpacePanel : public EditorPanel {
 public:
  ScratchSpacePanel() = default;

  // EditorPanel interface
  std::string GetId() const override { return "overworld.scratch"; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override { return "Scratch"; }
  std::string GetIcon() const override { return ICON_MD_DRAW; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  float GetPreferredWidth() const override { return 620.0f; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  void Draw(bool* p_open) override;

 private:
  std::string last_error_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_PANELS_SCRATCH_SPACE_PANEL_H
