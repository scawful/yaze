#include "app/editor/overworld/ui/tiles/tile16_editor_view.h"

#include <string>

#include "app/editor/overworld/tile16_editor.h"
#include "app/editor/overworld/ui/shared/overworld_window_context.h"
#include "app/editor/registry/panel_registration.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/widgets/empty_state.h"
#include "util/i18n/tr.h"
#include "util/log.h"

namespace yaze::editor {

void Tile16EditorView::Draw(bool* p_open) {
  (void)p_open;
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx || !ctx.editor->IsRomLoaded()) {
    gui::DrawEmptyState(gui::EmptyNoRom());
    return;
  }
  if (ctx.editor->is_lyra_preview()) {
    gui::EmptyStateOptions opts;
    opts.icon = ICON_MD_EDIT_OFF;
    opts.title = tr("Tile16 editing unavailable in read-only preview");
    opts.detail =
        tr("Switch to a standard ROM overworld map to edit Tile16 "
           "definitions.");
    opts.compact = true;
    gui::DrawEmptyState(opts);
    return;
  }

  // Log a failure once per distinct message and surface an actionable banner.
  if (auto status = ctx.editor->tile16_editor().UpdateAsPanel(); !status.ok()) {
    const std::string detail(status.message());
    if (detail != last_error_) {
      last_error_ = detail;
      LOG_ERROR("Tile16EditorView", "Failed to draw: %s",
                status.ToString().c_str());
    }
    {
      gui::StyleColorGuard err_color(ImGuiCol_Text, gui::GetErrorVec4());
      gui::TextWrapScope wrap(0.0f);
      ImGui::Text(
          "%s %s", ICON_MD_ERROR_OUTLINE,
          detail.empty() ? tr("Tile16 editor is not ready.") : detail.c_str());
    }
  } else {
    last_error_.clear();
  }
}

REGISTER_PANEL(Tile16EditorView);

}  // namespace yaze::editor
