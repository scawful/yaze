#ifndef YAZE_APP_EDITOR_OVERWORLD_PANELS_SHAPE_PRESETS_PANEL_H
#define YAZE_APP_EDITOR_OVERWORLD_PANELS_SHAPE_PRESETS_PANEL_H

#include <string>

#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::editor {

/**
 * @class ShapePresetsPanel
 * @brief Palette of reusable overworld WxH Tile16 shape presets.
 *
 * Lets users save multi-tile map selections or scratch regions as named,
 * tagged presets (with optional transparent cells) and click any preset to
 * load it into the active multi-tile brush. Thumbnails render using the
 * currently selected overworld map's Tile16 blockset and palette.
 */
class ShapePresetsPanel : public EditorPanel {
 public:
  ShapePresetsPanel() = default;

  std::string GetId() const override { return "overworld.shape_presets"; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override { return "Shape Presets"; }
  std::string GetIcon() const override { return ICON_MD_WIDGETS; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  float GetPreferredWidth() const override { return 300.0f; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  void Draw(bool* p_open) override;

 private:
  std::string last_error_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_PANELS_SHAPE_PRESETS_PANEL_H
