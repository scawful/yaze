#include "app/editor/overworld/ui/tiles/tile16_selector_view.h"

#include "app/editor/overworld/ui/shared/overworld_window_context.h"
#include "app/editor/overworld/ui/tiles/tile16_selector_toolbar.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/registry/panel_registration.h"
#include "app/gui/app/editor_layout.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "util/log.h"

namespace yaze::editor {

float Tile16SelectorView::GetPreferredWidth() const {
  gui::TileSelectorWidget::Config config;
  config.tile_size = 16;
  config.display_scale = kTile16SelectorScale;
  config.tiles_per_row = kTile16SelectorColumns;
  config.draw_offset = ImVec2(kTile16SelectorDrawOffsetX, 0.0f);
  return gui::TileSelectorWidget::PreferredViewportWidth(
             config, gui::TileSelectorWidget::CurrentScrollbarSize()) +
         2.0f * gui::PanelWindow::kWindowPadding;
}

void Tile16SelectorView::Draw(bool* p_open) {
  (void)p_open;
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx) {
    return;
  }

  OverworldEditor* editor = ctx.editor;
  const auto action = DrawTile16SelectorToolbar(editor->tile16_usage_snapshot(),
                                                editor->tile16_usage_filter(),
                                                editor->current_tile16_id());
  if (action.filter)
    editor->SetTile16UsageFilter(*action.filter);
  if (action.select_tile)
    editor->RequestTile16Selection(*action.select_tile);
  if (action.clone_selected)
    (void)editor->CloneTile16ToFirstUnused();

  // Log a failure once per distinct message; this runs every frame.
  if (auto status = editor->DrawTile16Selector(); !status.ok()) {
    if (status.ToString() != last_error_) {
      last_error_ = status.ToString();
      LOG_ERROR("Tile16SelectorView", "Failed to draw: %s",
                last_error_.c_str());
    }
  } else {
    last_error_.clear();
  }
}

REGISTER_PANEL(Tile16SelectorView);

}  // namespace yaze::editor
