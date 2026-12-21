#include "app/editor/graphics/pixel_editor_panel.h"

#include "absl/strings/str_format.h"

namespace yaze::editor {

std::string PixelEditorPanel::TabletSourceLabel() const {
  if (const auto* asset = ActiveScratchAsset()) {
    return absl::StrFormat("%s · %d bpp", asset->name, asset->bpp);
  }
  if (const auto* target = state_->SourceTarget()) {
    return target->label + " · " + target->FormatBadge();
  }
  if (const auto* preview = state_->PreviewPalette(state_->current_sheet_id)) {
    return absl::StrFormat(
        "%s · Palette %d · Row %d · %s",
        preview->label.empty() ? preview->group : preview->label,
        preview->palette, preview->row,
        preview->half_offset >= 8 ? "High" : "Low");
  }
  return "Loaded sheet colors";
}

void PixelEditorPanel::DrawTabletSurface() {
  if (state_->active_scratch_asset_id && !IsEditingScratch()) {
    ImGui::TextWrapped("This asset is no longer available. Choose a sheet.");
    return;
  }
  auto& sheet = DisplaySheet();
  if (!sheet.is_active() || sheet.width() <= 0 || sheet.height() <= 0) {
    ImGui::TextWrapped("Choose a loaded sheet in the inspector.");
    return;
  }
  if (pending_canvas_scroll_) {
    ImGui::SetNextWindowScroll(*pending_canvas_scroll_);
    pending_canvas_scroll_.reset();
  }
  // This canvas has its own pixel zoom. Consume touch wheel input here before
  // Canvas::DrawBackground can apply the generic canvas scale a second time.
  if (ImGui::BeginChild("##TabletPixels", ImVec2(0, 0), ImGuiChildFlags_None,
                        ImGuiWindowFlags_HorizontalScrollbar |
                            ImGuiWindowFlags_NoScrollWithMouse)) {
    auto& io = ImGui::GetIO();
    if (ImGui::IsWindowHovered() && !io.WantTextInput && !io.MouseDown[0] &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
      if (io.KeyCtrl && io.MouseWheel != 0.0f) {
        ApplyCenteredZoom(ActiveZoom() * (1.0f + io.MouseWheel), io.MousePos,
                          true);
      } else if (!io.KeyCtrl) {
        if (io.MouseWheelH != 0.0f)
          ImGui::SetScrollX(ImGui::GetScrollX() - 10.0f * io.MouseWheelH);
        if (io.MouseWheel != 0.0f)
          ImGui::SetScrollY(ImGui::GetScrollY() - 10.0f * io.MouseWheel);
      }
      io.MouseWheel = io.MouseWheelH = 0.0f;
    }
    DrawActiveCanvasSurface(sheet);
  }
  ImGui::EndChild();
  FinishReleasedGesture();
}

}  // namespace yaze::editor
