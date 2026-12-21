#include "app/editor/overworld/panels/plan_art_panel.h"

#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "imgui/imgui.h"

namespace yaze::editor {

void PlanArtPanel::OnOpen() {
  if (auto* ow_editor = CurrentOverworldEditor()) {
    ow_editor->OnPlanArtWindowOpened();
  }
}

void PlanArtPanel::OnClose() {
  if (auto* ow_editor = CurrentOverworldEditor()) {
    ow_editor->OnPlanArtWindowClosed();
  }
}

void PlanArtPanel::Draw(bool* p_open) {
  auto* ow_editor = CurrentOverworldEditor();
  if (!ow_editor) {
    ImGui::TextDisabled("%s",
                        "Open an Overworld ROM or project to use Plan Art.");
    return;
  }
  ow_editor->DrawPlanArtWindow(p_open);
}

REGISTER_PANEL(PlanArtPanel);

}  // namespace yaze::editor
