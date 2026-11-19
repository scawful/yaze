#include "app/editor/overworld/panels/area_graphics_panel.h"

#include <string>

#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"

#include "util/log.h"

namespace yaze::editor {

void AreaGraphicsPanel::Draw(bool* p_open) {
  (void)p_open;
  auto* ow_editor = CurrentOverworldEditor();
  if (!ow_editor)
    return;

  // Log a failure once per distinct message; this runs every frame.
  if (auto status = ow_editor->DrawAreaGraphics(); !status.ok()) {
    if (status.ToString() != last_error_) {
      last_error_ = status.ToString();
      LOG_ERROR("AreaGraphicsPanel", "Failed to draw: %s", last_error_.c_str());
    }
  } else {
    last_error_.clear();
  }
}

REGISTER_PANEL(AreaGraphicsPanel);

}  // namespace yaze::editor
