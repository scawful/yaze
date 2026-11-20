#include "app/editor/overworld/ui/tiles/tile16_selector_view.h"

#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/tile16/tile16_slot_index.h"
#include "app/editor/overworld/ui/shared/overworld_window_context.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/registry/panel_registration.h"
#include "app/gui/app/editor_layout.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "util/log.h"

namespace yaze::editor {
namespace {

void DisabledTooltip(const char* text) {
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", text);
  }
}

}  // namespace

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
  const Tile16UsageSnapshot& snapshot = editor->tile16_usage_snapshot();
  const Tile16UsageFilter filter = editor->tile16_usage_filter();
  const auto select_filter = [&](const char* label, Tile16UsageFilter value) {
    if (ImGui::RadioButton(label, filter == value)) {
      editor->SetTile16UsageFilter(value);
    }
  };
  select_filter(tr("All##Tile16UsageFilter"), Tile16UsageFilter::kAll);
  ImGui::SameLine();
  select_filter(tr("Used##Tile16UsageFilter"), Tile16UsageFilter::kUsed);
  ImGui::SameLine();
  select_filter(tr("Unused##Tile16UsageFilter"), Tile16UsageFilter::kUnused);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", Tile16UnusedSourceText(snapshot).c_str());
  }

  ImGui::SameLine();
  if (snapshot.ready()) {
    ImGui::TextDisabled(
        "%s", absl::StrFormat("%d unused", snapshot.unused_count).c_str());
  } else {
    ImGui::TextDisabled("%s", tr("usage index pending"));
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", Tile16UnusedSourceText(snapshot).c_str());
  }

  const auto next_unused =
      FindNextUnusedTile16(snapshot, editor->current_tile16_id());
  ImGui::SameLine();
  {
    gui::DisabledScope jump_disabled(!next_unused.has_value());
    if (ImGui::Button(tr("Next unused##Tile16"))) {
      editor->RequestTile16Selection(*next_unused);
    }
  }
  if (!next_unused.has_value()) {
    DisabledTooltip(snapshot.ready() ? tr("Every Tile16 is used or referenced.")
                                     : tr("Usage index is not ready."));
  } else if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Select the next unused Tile16, wrapping from "
                               "the end of the list."));
  }

  const auto clone_dest =
      FindFirstUnusedTile16(snapshot, editor->current_tile16_id());
  ImGui::SameLine();
  {
    gui::DisabledScope clone_disabled(!clone_dest.has_value());
    if (ImGui::Button(tr("Clone##Tile16Unused"))) {
      (void)editor->CloneTile16ToFirstUnused();
    }
  }
  if (!clone_dest.has_value()) {
    DisabledTooltip(snapshot.ready() ? tr("No unused slot to clone into.")
                                     : tr("Usage index is not ready."));
  } else if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s",
                      tr("Clone the selected Tile16 into the first unused slot "
                         "(Ctrl+Shift+D). One Undo restores that slot."));
  }

  const bool selector_focused =
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  const ImGuiIO& io = ImGui::GetIO();
#if defined(__APPLE__)
  const bool primary = io.KeyCtrl || io.KeySuper;
#else
  const bool primary = io.KeyCtrl;
#endif
  if (selector_focused && primary && io.KeyShift && !io.WantTextInput &&
      ImGui::IsKeyPressed(ImGuiKey_D)) {
    (void)editor->CloneTile16ToFirstUnused();
  }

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
