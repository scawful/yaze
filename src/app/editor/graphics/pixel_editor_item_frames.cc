#define IMGUI_DEFINE_MATH_OPERATORS
#include "app/editor/graphics/pixel_editor_panel.h"

#include <algorithm>
#include <filesystem>
#include <string_view>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/planar_item_frame.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/style_guard.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze::editor {

void PixelEditorPanel::DrawItemFrames(const GraphicsScratchAsset& asset) {
  gui::IdScope scope(absl::StrFormat("source-%d", asset.id).c_str());
  if (ImGui::SmallButton("Frames"))
    ImGui::OpenPopup("Item frames");
  gui::AutoRegisterLastItem("button", "Item frames");
  if (!ImGui::BeginPopup("Item frames"))
    return;

  const auto file =
      std::filesystem::path(asset.source_path).filename().string();
  ImGui::TextUnformatted(file.c_str());
  const int tiles = asset.TileCount();
  auto* storage = ImGui::GetStateStorage();
  // Include the source ID in the popup's state. A reopened draft keeps its
  // selected frame even when other items have been edited in between.
  {
    gui::IdScope file_scope(file.c_str());
    gui::IdScope offset_scope(static_cast<int>(asset.source_offset));
    int mode = storage->GetInt(ImGui::GetID("layout"), tiles % 4 ? 0 : 3);
    int frame = storage->GetInt(ImGui::GetID("index"), 0);
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x,
                                     ImGui::GetFontSize() * 8.0f));
    if (ImGui::Combo("Layout", &mode,
                     "8 x 8\0"
                     "16 x 8\0"
                     "8 x 16\0"
                     "16 x 16\0")) {
      storage->SetInt(ImGui::GetID("layout"), mode);
      frame = 0;
    }
    PlanarItemFrame view{1 + (mode & 1), 1 + (mode >> 1), 0};
    const int count = tiles / (view.columns * view.rows);
    if (tiles % (view.columns * view.rows))
      ImGui::TextDisabled("Use 8 x 8 for the remaining tiles.");
    if (count) {
      frame = std::clamp(frame, 0, count - 1);
      if (ImGui::ArrowButton("Previous", ImGuiDir_Left))
        frame = (frame + count - 1) % count;
      ImGui::SameLine();
      if (ImGui::ArrowButton("Next", ImGuiDir_Right))
        frame = (frame + 1) % count;
      ImGui::SameLine();
      const auto label =
          mode == 3 ? PlanarItemFrame::Label(file, frame) : std::string_view{};
      ImGui::Text("%d / %d  %s", frame + 1, count,
                  label.empty() ? "" : label.data());
      storage->SetInt(ImGui::GetID("index"), frame);
      view.index = frame;
      if (file == "gust_jar_world.4bpp" && mode == 3 &&
          (frame == 5 || frame == 7))
        ImGui::TextDisabled("Also used during the Gyorg fight.");
      if (!label.empty() && frame >= 5 && frame <= 8) {
        // Preview the two blast poses at the loader's four-tick cadence.
        // Never redirect paint or change the selected source frame.
        ImGui::SmallButton("Hold to preview blast");
        if (ImGui::IsItemActive())
          view.index = (frame < 7 ? 5 : 7) + (int(ImGui::GetTime() * 15) & 1);
      }
      const auto palette = scratch_view_->EffectivePaletteForAsset(asset);
      const auto ink = [&](int index) {
        const auto c = palette[index];
        return ImGui::ColorConvertFloat4ToU32(
            ImVec4((c & 31) / 31.0f, ((c >> 5) & 31) / 31.0f,
                   ((c >> 10) & 31) / 31.0f, 1.0f));
      };
      const float cell = ImGui::GetFontSize();
      auto* dl = ImGui::GetWindowDrawList();
      const ImVec2 origin = ImGui::GetCursorScreenPos();
      ImGui::InvisibleButton(
          "Frame pixels", ImVec2(view.columns * 8 * cell, view.rows * 8 * cell),
          ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
      if (ImGui::IsItemActivated())
        BeginStroke();
      if (ImGui::IsItemActive() && ImGui::IsItemHovered()) {
        const ImVec2 local = ImGui::GetMousePos() - origin;
        const int pos = view.Pixel(static_cast<int>(local.x / cell),
                                   static_cast<int>(local.y / cell), tiles);
        if (pos >= 0) {
          WriteActivePixel(pos % 128, pos / 128,
                           ImGui::IsMouseDown(ImGuiMouseButton_Right)
                               ? 0
                               : state_->current_color_index);
        }
      }
      if (ImGui::IsItemDeactivated())
        EndStroke();
      for (int y = 0; y < 8 * view.rows; ++y) {
        for (int x = 0; x < 8 * view.columns; ++x) {
          const int pixel = asset.pixels[view.Pixel(x, y, tiles)];
          const auto a = origin + ImVec2(x * cell, y * cell);
          const auto bg = (x + y) % 2 ? ImGuiCol_FrameBg : ImGuiCol_Border;
          dl->AddRectFilled(a, a + ImVec2(cell - 1, cell - 1),
                            pixel ? ink(pixel) : ImGui::GetColorU32(bg));
        }
      }
      for (int i = 0; i < (1 << asset.bpp); ++i) {
        if (i % 8)
          ImGui::SameLine();
        gui::IdScope ink_scope(i);
        if (ImGui::ColorButton(
                "Ink", ImGui::ColorConvertU32ToFloat4(ink(i)),
                ImGuiColorEditFlags_NoDragDrop | ImGuiColorEditFlags_NoTooltip,
                ImVec2(cell, cell)))
          state_->current_color_index = i;
        if (i == state_->current_color_index)
          dl->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                      ImGui::GetColorU32(ImGuiCol_Text), 0.0f, 2.0f);
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("Index %d", i);
      }
      ImGui::TextDisabled(
          "Left paints, right clears. Save Source writes the page.");
      if (scratch_action_is_error_)
        ImGui::TextUnformatted(scratch_action_status_.c_str());
    }
  }
  ImGui::EndPopup();
}

}  // namespace yaze::editor
