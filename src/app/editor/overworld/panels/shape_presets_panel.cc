#include "app/editor/overworld/panels/shape_presets_panel.h"

#include <string>

#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "util/log.h"

namespace yaze::editor {

void ShapePresetsPanel::Draw(bool* p_open) {
  (void)p_open;
  auto* ow_editor = CurrentOverworldEditor();
  if (!ow_editor)
    return;

  // Log a failure once per distinct message; this runs every frame.
  if (auto status = ow_editor->DrawShapePresetsPanel(); !status.ok()) {
    if (status.ToString() != last_error_) {
      last_error_ = status.ToString();
      LOG_ERROR("ShapePresetsPanel", "Failed to draw: %s", last_error_.c_str());
    }
    ImGui::TextColored(gui::GetErrorVec4(), "%s", last_error_.c_str());
  } else {
    last_error_.clear();
  }
}

REGISTER_PANEL(ShapePresetsPanel);

}  // namespace yaze::editor
