#ifndef YAZE_APP_EDITOR_OVERWORLD_PANELS_PLAN_ART_PANEL_H
#define YAZE_APP_EDITOR_OVERWORLD_PANELS_PLAN_ART_PANEL_H

#include <string>

#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

/**
 * @class PlanArtPanel
 * @brief Independent Overworld Plan Art window for visual sketching and art
 * catalog crops.
 *
 * Separate from Scratch: opening this window activates Plan Art on the active
 * Overworld canvas, and closing it (or choosing Return to Terrain) hands
 * canvas input back to terrain while preserving saved plans, drafts and sketch
 * history.
 *
 * Uses ContentRegistry::Context to access the current OverworldEditor.
 * Self-registers via REGISTER_PANEL macro.
 */
class PlanArtPanel : public EditorPanel {
 public:
  PlanArtPanel() = default;

  // EditorPanel interface
  std::string GetId() const override { return "overworld.plan_art"; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override { return "Plan Art"; }
  std::string GetIcon() const override { return ICON_MD_BRUSH; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  float GetPreferredWidth() const override { return 560.0f; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  void OnOpen() override;
  void OnClose() override;
  void Draw(bool* p_open) override;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_PANELS_PLAN_ART_PANEL_H
