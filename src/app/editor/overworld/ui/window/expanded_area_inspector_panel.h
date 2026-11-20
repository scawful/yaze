#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_WINDOW_EXPANDED_AREA_INSPECTOR_PANEL_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_WINDOW_EXPANDED_AREA_INSPECTOR_PANEL_H_

#include <array>
#include <string>

#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

class OverworldEditor;

// Standalone Overworld Area & Collision Studio panel (Track Y2).
// Provides:
//   1. Unified Expanded Area ($00-$BF) property inspector & undoable editors
//      (Main Palette incl. extended >= $06, Area Palette, Area GFX, Animated
//      GFX, Area Size, Parent Map, Subscreen Overlay, native OOSOW192 flags).
//   2. Live 4-quadrant Collision, $22 Stairs, record413 semantic override,
//      4-edge neighbor seam mismatch, and entrance/exit landing audit dashboard
//      bound to OverworldCollisionOverlay.
class ExpandedAreaInspectorPanel : public EditorPanel {
 public:
  ExpandedAreaInspectorPanel() = default;

  std::string GetId() const override {
    return "overworld.expanded_area_studio";
  }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override {
    return "Area & Collision Studio";
  }
  std::string GetIcon() const override { return ICON_MD_GRID_VIEW; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  float GetPreferredWidth() const override { return 400.0f; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }

  void Draw(bool* p_open) override;

 private:
  void DrawAreaPropertiesSection(OverworldEditor& editor, int map_id);
  void DrawCollisionAuditSection(OverworldEditor& editor, int map_id);
  void DrawCollisionRulesSection(OverworldEditor& editor);

  int selected_tile_type_byte_ = 0x22;
  std::array<char, 512> rules_path_buf_{};
  std::string synced_rules_path_;
  std::string last_status_;
  bool last_status_is_error_ = false;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_WINDOW_EXPANDED_AREA_INSPECTOR_PANEL_H_
