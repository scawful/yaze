#include "app/editor/overworld/panels/usage_statistics_panel.h"

#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/editor/overworld/ui/debug/usage_statistics_card.h"

namespace yaze::editor {

void UsageStatisticsPanel::Draw(bool* p_open) {
  auto* ow_editor = CurrentOverworldEditor();
  if (!ow_editor)
    return;
  if (ow_editor->is_lyra_preview()) {
    ImGui::TextDisabled("Read-only preview: usage statistics unavailable");
    return;
  }

  // Delegate to the existing UsageStatisticsCard
  if (auto* card = ow_editor->usage_stats_card()) {
    UsageStatisticsActions actions{ow_editor->current_map_id(),
                                   ow_editor->current_tile16_id(),
                                   [ow_editor](int tile_id) {
                                     ow_editor->RequestTile16Selection(tile_id);
                                   }};
    card->Draw(p_open, &actions);
  }
}

REGISTER_PANEL(UsageStatisticsPanel);

}  // namespace yaze::editor
