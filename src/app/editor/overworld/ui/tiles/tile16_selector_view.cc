#include "app/editor/overworld/ui/tiles/tile16_selector_view.h"

#include "app/editor/overworld/ui/shared/overworld_window_context.h"
#include "app/editor/overworld/ui/tiles/tile16_selector_toolbar.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/registry/panel_registration.h"
#include "app/gui/app/editor_layout.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "util/i18n/tr.h"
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
  if (!ctx || !ctx.editor->IsRomLoaded()) {
    gui::DrawEmptyState(gui::EmptyNoRom());
    return;
  }

  OverworldEditor* editor = ctx.editor;
  const auto action = DrawTile16SelectorToolbar(editor->tile16_usage_snapshot(),
                                                editor->tile16_usage_filter(),
                                                editor->current_tile16_id());
  if (action.filter) {
    action_error_.clear();
    editor->SetTile16UsageFilter(*action.filter);
  }
  if (action.select_tile) {
    action_error_.clear();
    editor->RequestTile16Selection(*action.select_tile);
  }
  if (action.clone_selected) {
    const auto clone_status = editor->CloneTile16ToFirstUnused();
    if (!clone_status.ok()) {
      action_error_ = std::string(clone_status.message());
    } else {
      action_error_.clear();
    }
  }

  if (!action_error_.empty()) {
    {
      gui::StyleColorGuard err_color(ImGuiCol_Text, gui::GetErrorVec4());
      gui::TextWrapScope wrap(0.0f);
      ImGui::Text("%s %s", ICON_MD_ERROR_OUTLINE, action_error_.c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Dismiss##Tile16ActionErr"))) {
      action_error_.clear();
    }
  }

  // Log a failure once per distinct message and show actionable inline feedback.
  if (auto status = editor->DrawTile16Selector(); !status.ok()) {
    const std::string detail(status.message());
    if (detail != last_error_) {
      last_error_ = detail;
      LOG_ERROR("Tile16SelectorView", "Failed to draw: %s",
                status.ToString().c_str());
    }
    gui::StyleColorGuard err_color(ImGuiCol_Text, gui::GetErrorVec4());
    gui::TextWrapScope wrap(0.0f);
    ImGui::Text("%s %s", ICON_MD_ERROR_OUTLINE,
                detail.empty() ? tr("Could not render Tile16 selector.")
                               : detail.c_str());
  } else {
    last_error_.clear();
  }
}

REGISTER_PANEL(Tile16SelectorView);

}  // namespace yaze::editor
