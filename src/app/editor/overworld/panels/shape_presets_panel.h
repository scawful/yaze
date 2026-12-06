#ifndef YAZE_APP_EDITOR_OVERWORLD_PANELS_SHAPE_PRESETS_PANEL_H
#define YAZE_APP_EDITOR_OVERWORLD_PANELS_SHAPE_PRESETS_PANEL_H

#include <string>

#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

/**
 * @class ShapePresetsPanel
 * @brief Named Pattern / Stamp Brush browser for reusable WxH Tile16 brushes.
 *
 * Lets users save multi-tile map selections or scratch regions as named,
 * categorized pattern brushes (`Cliff`, `Stair`, `Bridge`, `Corner`, `Custom`)
 * persisted to `overworld_shape_presets` JSON, browse curated Crenel & Kalyxo
 * pattern helpers with nearest-neighbor aspect-preserved thumbnails, and arm
 * any brush for 1-click stamping or horizontal/vertical drag-repeat placement.
 */
class ShapePresetsPanel : public EditorPanel {
 public:
  ShapePresetsPanel() = default;

  std::string GetId() const override { return "overworld.shape_presets"; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override { return "Shape Presets"; }
  std::string GetIcon() const override { return ICON_MD_WIDGETS; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  float GetPreferredWidth() const override { return 320.0f; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  void Draw(bool* p_open) override;

 private:
  std::string last_error_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_PANELS_SHAPE_PRESETS_PANEL_H
