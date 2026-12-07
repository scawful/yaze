#include "app/editor/overworld/ui/tiles/tile8_selector_view.h"

#include "app/editor/overworld/ui/shared/overworld_window_context.h"
#include "app/editor/registry/panel_registration.h"
#include "app/gui/app/editor_layout.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/empty_state.h"

namespace yaze::editor {

float Tile8SelectorView::GetPreferredWidth() const {
  return gui::ScaledPx(256.0f) + 2.0f * gui::PanelWindow::kWindowPadding;
}

void Tile8SelectorView::Draw(bool* p_open) {
  (void)p_open;
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx || !ctx.editor->IsRomLoaded()) {
    gui::DrawEmptyState(gui::EmptyNoRom());
    return;
  }
  ctx.editor->DrawTile8Selector();
}

REGISTER_PANEL(Tile8SelectorView);

}  // namespace yaze::editor
