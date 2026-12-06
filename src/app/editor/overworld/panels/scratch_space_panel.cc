#include "app/editor/overworld/panels/scratch_space_panel.h"

#include <string>

#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "util/log.h"

namespace yaze::editor {

void ScratchSpacePanel::Draw(bool* p_open) {
  (void)p_open;
  auto* ow_editor = CurrentOverworldEditor();
  if (!ow_editor) {
    ImGui::TextDisabled("%s",
                        "Open an Overworld ROM or project to use Scratch.");
    return;
  }

  // Call the existing DrawScratchSpace implementation.
  // Log a failure once per distinct message; this runs every frame.
  if (auto status = ow_editor->DrawScratchSpace(); !status.ok()) {
    if (status.ToString() != last_error_) {
      last_error_ = status.ToString();
      LOG_ERROR("ScratchSpacePanel", "Failed to draw: %s", last_error_.c_str());
    }
    ImGui::TextColored(gui::GetErrorVec4(), "%s", last_error_.c_str());
  } else {
    last_error_.clear();
  }
}

REGISTER_PANEL(ScratchSpacePanel);

}  // namespace yaze::editor
