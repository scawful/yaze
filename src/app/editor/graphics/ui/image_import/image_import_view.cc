#include "app/editor/graphics/ui/image_import/image_import_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/art_stamp_slicer.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/palette_controls_panel_internal.h"
#include "app/editor/graphics/sheet_png_transfer.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/image_clipboard.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::editor {

namespace {

constexpr int kSheetWidth = 128;
constexpr int kSheetHeight = 32;
// Bound ImGui vertex work for large pasted references; every preview spans
// the full artwork, and normal sprite sheets fit at native resolution.
constexpr int kPreviewSamples = 4096;

float EmSize() {
  return std::max(ImGui::GetFontSize(), 1.0f);
}

float VisibleLabelReserve(const char* label) {
  const float label_w = ImGui::CalcTextSize(label, nullptr, true).x;
  return label_w > 0.0f ? ImGui::GetStyle().ItemInnerSpacing.x + label_w : 0.0f;
}

float ResponsiveLabeledItemWidth(const char* label, float width_em) {
  const float avail = std::max(
      1.0f, ImGui::GetContentRegionAvail().x - VisibleLabelReserve(label));
  return std::min(avail, EmSize() * width_em);
}

float LabeledControlWidth(const char* label, float box_w) {
  return box_w + VisibleLabelReserve(label);
}

float ButtonWidth(const char* label) {
  return ImGui::CalcTextSize(label, nullptr, true).x +
         ImGui::GetStyle().FramePadding.x * 2.0f;
}

float CheckboxWidth(const char* label) {
  return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
         ImGui::CalcTextSize(label, nullptr, true).x;
}

const char* ResponsiveButtonLabel(const char* full, const char* compact) {
  const float avail = ImGui::GetContentRegionAvail().x;
  return (avail > 1.0f && ButtonWidth(full) > avail) ? compact : full;
}

bool CanFitSameLine(float next_width, float spacing = -1.0f) {
  const float sp = spacing >= 0.0f ? spacing : ImGui::GetStyle().ItemSpacing.x;
  const float line_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  return ImGui::GetItemRectMax().x + sp + next_width <= line_right;
}

void SameLineIfFits(float next_width, float spacing = -1.0f) {
  if (!CanFitSameLine(next_width, spacing)) {
    return;
  }
  if (spacing >= 0.0f) {
    ImGui::SameLine(0.0f, spacing);
  } else {
    ImGui::SameLine();
  }
}

ImU32 ToImU32(const std::array<uint8_t, 4>& color) {
  return (static_cast<ImU32>(color[3]) << IM_COL32_A_SHIFT) |
         (static_cast<ImU32>(color[2]) << IM_COL32_B_SHIFT) |
         (static_cast<ImU32>(color[1]) << IM_COL32_G_SHIFT) |
         (static_cast<ImU32>(color[0]) << IM_COL32_R_SHIFT);
}

ImVec4 ToImVec4(const gfx::SnesColor& color) {
  const auto rgb = color.rgb();
  return gui::ConvertColorToImVec4(
      gui::Color{rgb.x / 255.0f, rgb.y / 255.0f, rgb.z / 255.0f, 1.0f});
}

void DrawSwatch(const char* id, const ImVec4& color, const std::string& tip) {
  ImGui::ColorButton(id, color, ImGuiColorEditFlags_NoTooltip,
                     ImVec2(18.0f, 18.0f));
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tip.c_str());
  }
}

template <typename ReadPixel>
std::optional<std::array<int, 2>> DrawPreview(int width, int height,
                                              bool pick_source,
                                              ReadPixel read) {
  const float avail = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
  const float scale = std::min({avail / width, 180.0f / height, 5.0f});
  const ImVec2 size(std::max(1.0f, width * scale),
                    std::max(1.0f, height * scale));
  const double stride = std::max(
      1.0, std::sqrt(static_cast<double>(width) * height / kPreviewSamples));
  const int nx =
      std::clamp(static_cast<int>(std::ceil(width / stride)), 1, 256);
  const int ny =
      std::clamp(static_cast<int>(std::ceil(height / stride)), 1, 256);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  auto* draw = ImGui::GetWindowDrawList();
  const float cell_x = size.x / nx;
  const float cell_y = size.y / ny;
  for (int y = 0; y < ny; ++y) {
    for (int x = 0; x < nx; ++x) {
      auto color = read(static_cast<int64_t>(x) * width / nx,
                        static_cast<int64_t>(y) * height / ny);
      const int background = ((x / 4 + y / 4) % 2) ? 94 : 66;
      const int alpha = color[3];
      if (alpha != 255) {
        for (int c = 0; c < 3; ++c) {
          color[c] = (color[c] * alpha + background * (255 - alpha)) / 255;
        }
        color[3] = 255;
      }
      draw->AddRectFilled(
          {origin.x + x * cell_x, origin.y + y * cell_y},
          {origin.x + (x + 1) * cell_x, origin.y + (y + 1) * cell_y},
          ToImU32(color));
    }
  }
  if (pick_source) {
    if (ImGui::InvisibleButton("##PickSourceColor", size)) {
      const auto mouse = ImGui::GetMousePos();
      const int cell_x = std::clamp(
          static_cast<int>((mouse.x - origin.x) / size.x * nx), 0, nx - 1);
      const int cell_y = std::clamp(
          static_cast<int>((mouse.y - origin.y) / size.y * ny), 0, ny - 1);
      return std::array<int, 2>{
          static_cast<int>(static_cast<int64_t>(cell_x) * width / nx),
          static_cast<int>(static_cast<int64_t>(cell_y) * height / ny)};
    }
    HOVER_HINT("Click a source color to assign it to a result index.");
  } else {
    ImGui::Dummy(size);
  }
  return std::nullopt;
}

}  // namespace

void ImageImportView::SetStatus(std::string message, bool is_error) {
  status_ = std::move(message);
  status_is_error_ = is_error;
}

void ImageImportView::LoadFromFile(const std::string& path) {
  path_ = path;
  Load(util::ReadBinaryFile(path), path);
}

void ImageImportView::LoadFromPngImage(util::PngImage png,
                                       const std::string& source,
                                       int target_bpp) {
  mode_ = SheetImageColorMode::kAutomatic;
  bpp_ = (target_bpp >= 2 && target_bpp <= 4) ? target_bpp : 3;
  write_src_x_ = 0;
  write_src_y_ = 0;
  write_crop_w_ = 0;
  write_crop_h_ = 0;
  original_ = std::move(png);
  source_ = source;
  Prepare();
}

std::string ImageImportView::RefreshActiveTargetPalette() {
  reduce_options_.target_palette_bgr555.clear();
  active_palette_label_.clear();
  if (!state_) {
    return {};
  }
  if (state_->active_scratch_asset_id.has_value() && scratch_view_ != nullptr) {
    if (const auto* asset =
            scratch_view_->AssetById(*state_->active_scratch_asset_id);
        asset != nullptr) {
      const size_t limit =
          std::min(asset->palette.size(), static_cast<size_t>(1 << bpp_));
      reduce_options_.target_palette_bgr555.reserve(limit);
      for (size_t i = 0; i < limit; ++i) {
        reduce_options_.target_palette_bgr555.push_back(
            i == 0 ? 0 : static_cast<uint16_t>(asset->palette[i] & 0x7FFF));
      }
      active_palette_label_ =
          absl::StrFormat("Active asset: %s (%dbpp)", asset->name, asset->bpp);
      return active_palette_label_;
    }
  }
  if (const auto* src = state_->SourceTarget();
      src != nullptr && !src->palette.empty()) {
    const size_t limit =
        std::min(src->palette.size(), static_cast<size_t>(1 << bpp_));
    reduce_options_.target_palette_bgr555.reserve(limit);
    for (size_t i = 0; i < limit; ++i) {
      reduce_options_.target_palette_bgr555.push_back(
          i == 0 ? 0 : static_cast<uint16_t>(src->palette[i].snes() & 0x7FFF));
    }
    active_palette_label_ = src->FormatBadge();
    return active_palette_label_;
  }
  const GraphicsPaletteSelection* sel =
      state_->PreviewPalette(state_->current_sheet_id);
  if (sel != nullptr && state_->game_data != nullptr) {
    if (bpp_ == 4) {
      if (const auto* group =
              state_->game_data->palette_groups.get_group(sel->group);
          group != nullptr && sel->palette >= 0 &&
          sel->palette < static_cast<int>(group->size())) {
        const auto& pal = group->palette_ref(sel->palette);
        const size_t base = static_cast<size_t>(std::max(0, sel->row)) * 16;
        if (pal.size() >= base + 16) {
          reduce_options_.target_palette_bgr555.reserve(16);
          for (size_t i = 0; i < 16; ++i) {
            reduce_options_.target_palette_bgr555.push_back(
                i == 0 ? 0
                       : static_cast<uint16_t>(pal[base + i].snes() & 0x7FFF));
          }
          active_palette_label_ = absl::StrFormat(
              "%s[%d] row %d (16 colors)", sel->group, sel->palette, sel->row);
          return active_palette_label_;
        }
      }
    }
    auto resolved = ResolveGraphicsPreviewPalette(*state_->game_data, *sel);
    if (resolved.ok() && !resolved->colors.empty()) {
      const size_t limit =
          std::min(resolved->colors.size(), static_cast<size_t>(1 << bpp_));
      reduce_options_.target_palette_bgr555.reserve(limit);
      for (size_t i = 0; i < limit; ++i) {
        reduce_options_.target_palette_bgr555.push_back(
            i == 0
                ? 0
                : static_cast<uint16_t>(resolved->colors[i].snes() & 0x7FFF));
      }
      active_palette_label_ =
          absl::StrFormat("%s[%d] row %d", sel->group, sel->palette, sel->row);
      return active_palette_label_;
    }
  }
  return {};
}

void ImageImportView::Load(absl::StatusOr<std::vector<uint8_t>> png_bytes,
                           const std::string& source) {
  auto decoded = png_bytes.ok()
                     ? DecodeSheetImagePng(*png_bytes)
                     : absl::StatusOr<util::PngImage>(png_bytes.status());
  if (!decoded.ok()) {
    const auto previous = image_ ? " Previous artwork: " + source_ : "";
    SetStatus(absl::StrFormat("Could not load %s. %s%s", source,
                              decoded.status().message(), previous),
              true);
    return;
  }
  original_ = std::move(*decoded);
  source_ = source;
  write_src_x_ = 0;
  write_src_y_ = 0;
  write_crop_w_ = 0;
  write_crop_h_ = 0;
  Prepare();
}

void ImageImportView::Prepare() {
  if (!original_)
    return;
  picked_x_ = picked_y_ = -1;
  if (mode_ == SheetImageColorMode::kTargetPalette) {
    RefreshActiveTargetPalette();
    last_prepared_target_palette_ = reduce_options_.target_palette_bgr555;
  } else {
    last_prepared_target_palette_.clear();
  }
  auto result =
      PrepareImportedSheetImage(*original_, mode_, bpp_, reduce_options_);
  if (!result.ok()) {
    image_.reset();
    SetStatus(std::string(result.status().message()), true);
    return;
  }
  image_ = std::move(*result);
  SetStatus("Loaded " + source_, false);
}

absl::Status ImageImportView::Update() {
  const float em = EmSize();
  const char* modes[] = {"Automatic", "Keep exact indices",
                         "Reduce to SNES colors", "Match Active Palette"};
  int choice = static_cast<int>(mode_);
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Color mode", 10.5f));
  if (ImGui::Combo("Color mode", &choice, modes, IM_ARRAYSIZE(modes))) {
    mode_ = static_cast<SheetImageColorMode>(choice);
    Prepare();
  }
  HOVER_HINT(
      "Automatic keeps indexed PNGs and exact swatch strips. Reduce builds an "
      "SNES palette; Match Active Palette quantizes directly to the active "
      "preview palette row.");
  SameLineIfFits(LabeledControlWidth("Depth", em * 9.0f));
  const char* depths[] = {"2bpp (4 colors)", "3bpp (8 colors)",
                          "4bpp (16 colors)"};
  int depth = bpp_ - 2;
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Depth", 9.0f));
  if (ImGui::Combo("Depth", &depth, depths, IM_ARRAYSIZE(depths))) {
    bpp_ = depth + 2;
    if (mode_ == SheetImageColorMode::kTargetPalette ||
        (image_ && image_->source == ImportedImageSource::kReduced)) {
      Prepare();
    }
  }

  if (mode_ == SheetImageColorMode::kReduce ||
      mode_ == SheetImageColorMode::kTargetPalette) {
    const char* dithers[] = {"None", "Ordered Bayer 4x4", "Floyd-Steinberg"};
    int dither_choice = static_cast<int>(reduce_options_.dither);
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Dithering", 10.5f));
    if (ImGui::Combo("Dithering", &dither_choice, dithers,
                     IM_ARRAYSIZE(dithers))) {
      reduce_options_.dither = static_cast<SheetImageDither>(dither_choice);
      Prepare();
    }
    HOVER_HINT(
        "Dithering trades smooth gradients across limited SNES palette slots.");
    if (reduce_options_.dither != SheetImageDither::kNone) {
      SameLineIfFits(
          LabeledControlWidth("Strength##DitherStrength", em * 7.5f));
      float strength_pct = reduce_options_.dither_strength * 100.0f;
      ImGui::SetNextItemWidth(
          ResponsiveLabeledItemWidth("Strength##DitherStrength", 7.5f));
      if (ImGui::SliderFloat("Strength##DitherStrength", &strength_pct, 0.0f,
                             100.0f, "%.0f%%")) {
        reduce_options_.dither_strength =
            std::clamp(strength_pct / 100.0f, 0.0f, 1.0f);
        Prepare();
      }
    }
    SameLineIfFits(LabeledControlWidth("Alpha##AlphaCutoff", em * 7.0f));
    int alpha_cutoff = reduce_options_.alpha_threshold;
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("Alpha##AlphaCutoff", 7.0f));
    if (ImGui::SliderInt("Alpha##AlphaCutoff", &alpha_cutoff, 1, 255)) {
      reduce_options_.alpha_threshold =
          static_cast<uint8_t>(std::clamp(alpha_cutoff, 1, 255));
      Prepare();
    }
    HOVER_HINT(
        "Pixels with alpha below this value map to transparent index 0.");
  }

  if (mode_ == SheetImageColorMode::kTargetPalette) {
    RefreshActiveTargetPalette();
    if (original_.has_value() &&
        !reduce_options_.target_palette_bgr555.empty() &&
        reduce_options_.target_palette_bgr555 !=
            last_prepared_target_palette_) {
      Prepare();
    }
    if (reduce_options_.target_palette_bgr555.empty()) {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextColored(
          gui::GetWarningColor(),
          "Pick a preview palette in Palette Controls or open Edit Graphics.");
    } else {
      {
        gui::TextWrapScope wrap_scope(0.0f);
        ImGui::TextDisabled("Target: %s", active_palette_label_.c_str());
      }
      SameLineIfFits(ButtonWidth("Sync Active"));
      if (ImGui::SmallButton("Sync Active")) {
        Prepare();
      }
      if (reduce_options_.excluded_slot_mask != 0) {
        SameLineIfFits(ButtonWidth("Unlock all##TargetSlots"));
        if (ImGui::SmallButton("Unlock all##TargetSlots")) {
          reduce_options_.excluded_slot_mask = 0;
          Prepare();
        }
      }
      const float swatch_px = std::max(16.0f, em * 1.15f);
      for (size_t i = 0; i < reduce_options_.target_palette_bgr555.size();
           ++i) {
        if (i > 0) {
          SameLineIfFits(swatch_px, 2.0f);
        }
        const auto c =
            gfx::ConvertSnesToRgb(reduce_options_.target_palette_bgr555[i]);
        const ImVec4 col(c.red / 255.0f, c.green / 255.0f, c.blue / 255.0f,
                         i == 0 ? 0.25f : 1.0f);
        const bool locked =
            i > 0 && ((reduce_options_.excluded_slot_mask & (1u << i)) != 0);
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::ColorButton(
                "##TargetPal", col,
                ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker,
                ImVec2(swatch_px, swatch_px)) &&
            i > 0) {
          reduce_options_.excluded_slot_mask ^= static_cast<uint16_t>(1u << i);
          Prepare();
        }
        if (locked) {
          const ImVec2 p0 = ImGui::GetItemRectMin();
          const ImVec2 p1 = ImGui::GetItemRectMax();
          ImGui::GetWindowDrawList()->AddLine(
              p0, p1, ImGui::GetColorU32(ImGuiCol_TextDisabled), 2.0f);
        }
        if (ImGui::IsItemHovered()) {
          if (i == 0) {
            ImGui::SetTooltip("Slot 0 (transparent)");
          } else {
            ImGui::SetTooltip("Target slot %zu%s (click to %s)", i,
                              locked ? " [LOCKED]" : "",
                              locked ? "unlock" : "skip");
          }
        }
        ImGui::PopID();
      }
    }
  }

  util::FileDialogOptions png_filter;
  png_filter.filters.push_back({"PNG image", "png"});
  ImGui::SetNextItemWidth(
      ResponsiveLabeledItemWidth("File##ImageImportPath", 20.0f));
  ImGui::InputTextWithHint("File##ImageImportPath",
                           "choose a file or enter its path", &path_);
  HOVER_HINT("PNG input path. Exports open their own save dialog.");
  if (ImGui::Button(ICON_MD_FILE_OPEN " Open PNG")) {
    const std::string path =
        path_.empty() ? util::FileDialogWrapper::ShowOpenFileDialog(png_filter)
                      : path_;
    if (!path.empty()) {
      Load(util::ReadBinaryFile(path), path);
    }
  }
  const char* paste_label = ResponsiveButtonLabel(
      ICON_MD_CONTENT_PASTE " Paste from clipboard###PasteClipboardBtn",
      ICON_MD_CONTENT_PASTE " Paste clipboard###PasteClipboardBtn");
  SameLineIfFits(ButtonWidth(paste_label));
  const bool clipboard = util::ImageClipboardSupported();
  {
    gui::DisabledScope disabled_paste(!clipboard);
    if (ImGui::Button(paste_label)) {
      Load(util::GetClipboardPng(), "clipboard");
    }
  }
  HOVER_HINT(clipboard ? "Use copied artwork with the selected color mode."
                       : "The image clipboard is only available on macOS.");

  if (!status_.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    if (status_is_error_) {
      ImGui::TextColored(gui::GetErrorColor(), "%s", status_.c_str());
    } else {
      ImGui::TextDisabled("%s", status_.c_str());
    }
  }
  if (!image_) {
    return absl::OkStatus();
  }

  ImGui::Separator();
  DrawImage();
  DrawSaveButtons();
  ImGui::Separator();
  DrawWriteIntoSheet();
  ImGui::Separator();
  DrawPaletteImport();
  return absl::OkStatus();
}

void ImageImportView::DrawImage() {
  const float em = EmSize();
  auto& image = *image_;
  const auto& source = *original_;
  const int art_height = source.height - (image.strip_removed ? 8 : 0);
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextUnformatted(DescribeImportedSheetImage(image).c_str());
  }
  if (image.max_index >= (1 << bpp_)) {
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::Text("Source index %d exceeds %dbpp.", image.max_index, bpp_);
    }
    const std::string reduce_label = absl::StrFormat("Reduce to %dbpp", bpp_);
    SameLineIfFits(ButtonWidth(reduce_label.c_str()));
    if (ImGui::SmallButton(reduce_label.c_str())) {
      mode_ = SheetImageColorMode::kReduce;
      Prepare();
      return;
    }
  }
  ImGui::TextWrapped(
      "Click a source pixel to reassign its index, or use Pick Color Key to "
      "map a background color to transparent index 0.");
  {
    std::optional<gui::StyleColorGuard> active_pick;
    if (picking_color_key_) {
      active_pick.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    const char* pick_label =
        picking_color_key_
            ? ResponsiveButtonLabel(
                  ICON_MD_COLORIZE " Click source pixel...###PickColorKeyBtn",
                  ICON_MD_COLORIZE " Click pixel...###PickColorKeyBtn")
            : ResponsiveButtonLabel(
                  ICON_MD_COLORIZE " Pick Color Key -> 0###PickColorKeyBtn",
                  ICON_MD_COLORIZE " Pick Key -> 0###PickColorKeyBtn");
    if (ImGui::SmallButton(pick_label)) {
      picking_color_key_ = !picking_color_key_;
    }
  }
  if (reduce_options_.transparent_color_key.has_value()) {
    const auto& key = *reduce_options_.transparent_color_key;
    const float key_swatch_px = std::max(16.0f, em * 1.15f);
    SameLineIfFits(key_swatch_px);
    ImGui::ColorButton(
        "##ColorKeySwatch",
        gui::ConvertColorToImVec4(gui::Color{key[0] / 255.0f, key[1] / 255.0f,
                                             key[2] / 255.0f, 1.0f}),
        ImGuiColorEditFlags_NoTooltip, ImVec2(key_swatch_px, key_swatch_px));
    const std::string key_hex =
        absl::StrFormat("#%02X%02X%02X", key[0], key[1], key[2]);
    SameLineIfFits(ImGui::CalcTextSize(key_hex.c_str()).x);
    ImGui::TextDisabled("%s", key_hex.c_str());
    SameLineIfFits(LabeledControlWidth("Tolerance##ColorKeyTol", em * 7.0f));
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("Tolerance##ColorKeyTol", 7.0f));
    if (ImGui::SliderInt("Tolerance##ColorKeyTol",
                         &reduce_options_.color_key_tolerance, 0, 64)) {
      Prepare();
      return;
    }
    SameLineIfFits(ButtonWidth("Clear Key"));
    if (ImGui::SmallButton("Clear Key")) {
      reduce_options_.transparent_color_key.reset();
      picking_color_key_ = false;
      Prepare();
      return;
    }
  }
  if (ImGui::BeginTable("##ImportComparison", 2,
                        ImGuiTableFlags_SizingStretchSame)) {
    ImGui::TableNextColumn();
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::Text("Original  %d x %d", source.width, art_height);
    }
    auto picked =
        DrawPreview(source.width, art_height, true, [&](int x, int y) {
          const size_t at = static_cast<size_t>(y) * source.width + x;
          if (source.indexed)
            return source.palette[source.indices[at]];
          return std::array<uint8_t, 4>{
              source.rgba[4 * at], source.rgba[4 * at + 1],
              source.rgba[4 * at + 2], source.rgba[4 * at + 3]};
        });
    if (picked) {
      if (picking_color_key_) {
        const size_t at =
            static_cast<size_t>((*picked)[1]) * source.width + (*picked)[0];
        const auto* px = source.indexed
                             ? source.palette[source.indices[at]].data()
                             : &source.rgba[4 * at];
        reduce_options_.transparent_color_key =
            std::array<uint8_t, 3>{px[0], px[1], px[2]};
        picking_color_key_ = false;
        ImGui::EndTable();
        Prepare();
        return;
      }
      picked_x_ = (*picked)[0];
      picked_y_ = (*picked)[1];
    }
    ImGui::TableNextColumn();
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::Text("Result  %d x %d", image.width, image.height);
    }
    DrawPreview(image.width, image.height, false, [&](int x, int y) {
      const auto index =
          image.indices[static_cast<size_t>(y) * image.width + x];
      auto color = image.palette[index];
      if (index == 0)
        color[3] = 0;
      return color;
    });
    ImGui::EndTable();
  }
  if (image.width != source.width || image.height != art_height) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("Transparent padding completes the edge tiles.");
  }
  if (image.source == ImportedImageSource::kReduced) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("Alpha below 128 uses transparent index 0.");
  }
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled(
        "Mapped %zu opaque (%zu approximated/clipped), %zu transparent · "
        "%zu/%d indices",
        image.mapped_opaque_pixels, image.clipped_color_pixels,
        image.transparent_pixels, image.unique_target_indices_used, 1 << bpp_);
  }

  if (picked_x_ >= 0) {
    const size_t at = static_cast<size_t>(picked_y_) * source.width + picked_x_;
    const auto* picked = source.indexed
                             ? source.palette[source.indices[at]].data()
                             : &source.rgba[4 * at];
    const int current =
        image.indices[static_cast<size_t>(picked_y_) * image.width + picked_x_];
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::Text("Source #%02X%02X%02X at (%d, %d)", picked[0], picked[1],
                  picked[2], picked_x_, picked_y_);
    }
    if (picked[3] < 128) {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextDisabled("Pick an opaque source color to remap.");
    } else {
      SameLineIfFits(LabeledControlWidth("Assign to", em * 9.0f));
      ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Assign to", 9.0f));
      if (ImGui::BeginCombo("Assign to",
                            absl::StrFormat("Index %d", current).c_str())) {
        for (int i = 0; i < static_cast<int>(image.palette.size()); ++i) {
          const auto& swatch = image.palette[i];
          const auto label = absl::StrFormat("%d    #%02X%02X%02X", i,
                                             swatch[0], swatch[1], swatch[2]);
          if (ImGui::Selectable(label.c_str(), i == current)) {
            const auto status =
                RemapImportedSheetColor(image, source, picked_x_, picked_y_, i);
            if (!status.ok())
              SetStatus(std::string(status.message()), true);
          }
        }
        ImGui::EndCombo();
      }
    }
  }
  ImGui::TextUnformatted("Result palette");
  const float swatch_px = std::max(18.0f, em * 1.25f);
  for (size_t i = 0; i < image.palette.size(); ++i) {
    const auto& c = image.palette[i];
    if (i % 16 != 0 && CanFitSameLine(swatch_px, 2.0f)) {
      ImGui::SameLine(0.0f, 2.0f);
    }
    ImGui::PushID(static_cast<int>(i));
    const ImVec4 color(c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f,
                       c[3] / 255.0f);
    if (ImGui::ColorButton("##Color", color, ImGuiColorEditFlags_NoTooltip,
                           ImVec2(swatch_px, swatch_px)) &&
        i > 0) {
      ImGui::OpenPopup("Edit color");
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Index %zu  #%02X%02X%02X%s", i, c[0], c[1], c[2],
                        i == 0 ? " (reserved on SNES)" : " (click to edit)");
    }
    if (ImGui::BeginPopup("Edit color")) {
      ImGui::Text("Index %zu", i);
      float rgb[3] = {color.x, color.y, color.z};
      if (ImGui::ColorPicker3("##Picker", rgb)) {
        const auto status = SetImportedSheetColor(
            image, static_cast<int>(i),
            {static_cast<uint8_t>(std::lround(rgb[0] * 255)),
             static_cast<uint8_t>(std::lround(rgb[1] * 255)),
             static_cast<uint8_t>(std::lround(rgb[2] * 255))});
        if (!status.ok())
          SetStatus(std::string(status.message()), true);
      }
      ImGui::EndPopup();
    }
    ImGui::PopID();
  }

  if (use_as_donor_) {
    gui::DisabledScope disabled(image.max_index > 15);
    const char* donor_label = ResponsiveButtonLabel(
        ICON_MD_CONTENT_COPY " Use as donor sheet###UseAsDonorSheet",
        ICON_MD_CONTENT_COPY " Use as donor###UseAsDonorSheet");
    if (ImGui::Button(donor_label)) {
      use_as_donor_(image);
    }
  }
  HOVER_HINT(image.max_index > 15
                 ? "Choose Reduce to SNES colors to fit indices 0-15."
                 : "Select a rectangle in the Donor Sheet. Stamping uses these "
                   "color indices with the destination palette.");
  if (ImGui::SmallButton("Reset result"))
    Prepare();
  HOVER_HINT("Restore the original color mapping and palette for this mode.");
}

void ImageImportView::DrawSaveButtons() {
  const auto& image = *image_;
  auto save = [&](absl::StatusOr<std::vector<uint8_t>> bytes,
                  const std::string& default_name,
                  const std::string& extension) {
    if (!bytes.ok()) {
      SetStatus(std::string(bytes.status().message()), true);
      return;
    }
    const std::string path =
        util::FileDialogWrapper::ShowSaveFileDialog(default_name, extension);
    if (path.empty()) {
      return;
    }
    const absl::Status status = util::WriteBinaryFile(path, *bytes);
    SetStatus(status.ok() ? absl::StrFormat("Saved %zu bytes to %s",
                                            bytes->size(), path)
                          : std::string(status.message()),
              !status.ok());
  };

  const bool fits = image.max_index < (1 << bpp_);
  const bool aligned = image.width % 8 == 0 && image.height % 8 == 0;
  const std::string bin_label =
      absl::StrFormat(ICON_MD_SAVE " Save %dbpp .bin", bpp_);
  {
    gui::DisabledScope disabled(!fits || !aligned);
    if (ImGui::Button(bin_label.c_str())) {
      save(EncodeImportedSheetTiles(image, bpp_),
           absl::StrFormat("import_%dbpp", bpp_), "bin");
    }
  }
  HOVER_HINT(!fits || !aligned ? "Choose Reduce to SNES colors to fit the "
                                 "depth and pad to 8x8 tiles."
                               : "Save SNES planar tiles in row-major order.");
  SameLineIfFits(ButtonWidth(ICON_MD_PALETTE " Save SNES .pal"));
  {
    gui::DisabledScope disabled(!fits);
    if (ImGui::Button(ICON_MD_PALETTE " Save SNES .pal")) {
      save(EncodeImportedSheetPalette(image, bpp_), "import_palette", "pal");
    }
  }
  HOVER_HINT(
      "Save the edited SNES palette row as little-endian 15-bit colors.");
  const char* png_label = ResponsiveButtonLabel(
      ICON_MD_SAVE " Save indexed PNG###SaveIndexedPngBtn",
      ICON_MD_SAVE " Save PNG###SaveIndexedPngBtn");
  SameLineIfFits(ButtonWidth(png_label));
  if (ImGui::Button(png_label)) {
    save(EncodeImportedSheetPng(image), "import_indexed", "png");
  }
  HOVER_HINT("The art without the strip, as an indexed PNG in index order.");
  const char* slice_full = ICON_MD_GRID_ON " Slice to Stamp / Object...";
  const char* slice_mid =
      ICON_MD_GRID_ON " Slice to Stamp...###SliceToStampBtn";
  const char* slice_compact = ICON_MD_GRID_ON " Slice...###SliceToStampBtn";
  const char* slice_label =
      ButtonWidth(slice_full) <= ImGui::GetContentRegionAvail().x
          ? slice_full
          : (ButtonWidth(slice_mid) <= ImGui::GetContentRegionAvail().x
                 ? slice_mid
                 : slice_compact);
  SameLineIfFits(ButtonWidth(slice_label));
  {
    gui::DisabledScope disabled(!fits || !aligned);
    if (ImGui::Button(slice_label)) {
      slicer_options_.bpp = bpp_;
      const std::string stem =
          !source_.empty() && source_ != "clipboard"
              ? std::filesystem::path(source_).stem().string()
              : "custom_stamp";
      if (!stem.empty()) {
        slicer_options_.resource_id = stem;
      }
      if (const auto* proj = project_provider_ ? project_provider_() : nullptr;
          proj != nullptr && !proj->filepath.empty()) {
        const auto root = std::filesystem::path(proj->filepath).parent_path();
        if (slicer_output_dir_.empty()) {
          slicer_output_dir_ =
              (root / "Data" / "graphics" / slicer_options_.resource_id)
                  .string();
        }
        if (slicer_object_bin_path_.empty()) {
          slicer_object_bin_path_ =
              (root / "Dungeons" / "Objects" / "Data" / (stem + ".bin"))
                  .string();
        }
        if (slicer_sheet_bin_path_.empty()) {
          slicer_sheet_bin_path_ =
              (root / "Data" / "graphics" / (stem + "_sheet.bin")).string();
        }
      }
      slicer_status_.clear();
      slicer_status_is_error_ = false;
      open_slicer_modal_ = true;
      ImGui::OpenPopup("Slice to Stamp / Object##ArtStampSlicerModal");
    }
  }
  HOVER_HINT(
      "Deduplicate 8x8 tiles (H/V/HV flips) and export as an Overworld V2 "
      "formation pack or Dungeon Custom Object 0x6E (.bin + sheet).");

  DrawStampSlicerModal();
}

void ImageImportView::DrawStampSlicerModal() {
  if (!image_) {
    return;
  }
  if (!ImGui::BeginPopupModal("Slice to Stamp / Object##ArtStampSlicerModal",
                              &open_slicer_modal_,
                              ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }
  const float em = EmSize();
  slicer_options_.bpp = bpp_;
  ImGui::Checkbox("H-Flip##SliceH", &slicer_options_.allow_h_flip);
  SameLineIfFits(CheckboxWidth("V-Flip##SliceV"));
  ImGui::Checkbox("V-Flip##SliceV", &slicer_options_.allow_v_flip);
  SameLineIfFits(CheckboxWidth("HV-Flip##SliceHV"));
  ImGui::Checkbox("HV-Flip##SliceHV", &slicer_options_.allow_hv_flip);
  SameLineIfFits(CheckboxWidth("Skip Empty##SliceEmpty"));
  ImGui::Checkbox("Skip Empty##SliceEmpty", &slicer_options_.skip_empty_tiles);
  ImGui::SetNextItemWidth(
      ResponsiveLabeledItemWidth("Tile Budget##SliceBudget", 9.0f));
  if (ImGui::InputInt("Tile Budget##SliceBudget",
                      &slicer_options_.max_tile_budget)) {
    slicer_options_.max_tile_budget =
        std::clamp(slicer_options_.max_tile_budget, 1, 1024);
  }

  const auto slice = SliceImportedSheet(*image_, slicer_options_);
  if (!slice.ok()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s",
                       std::string(slice.status().message()).c_str());
  } else {
    ImGui::TextColored(
        slice->exceeds_budget ? gui::GetWarningColor() : gui::GetSuccessColor(),
        "Unique Tile8: %d / %d budget  (%d duplicates saved, %d empty skipped)",
        slice->unique_tile_count, slicer_options_.max_tile_budget,
        slice->duplicates_eliminated, slice->empty_tile_count);
    ImGui::TextDisabled("Grid: %dx%d Tile8 (%dx%d px)", slice->tile_width,
                        slice->tile_height, image_->width, image_->height);
  }

  ImGui::Separator();
  ImGui::RadioButton("Overworld V2 Pack", &slicer_export_mode_, 0);
  SameLineIfFits(CheckboxWidth("Dungeon Object 0x6E (.bin)"));
  ImGui::RadioButton("Dungeon Object 0x6E (.bin)", &slicer_export_mode_, 1);

  if (slicer_export_mode_ == 0) {
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("Resource ID##OwResId", 16.0f));
    ImGui::InputText("Resource ID##OwResId", &slicer_options_.resource_id);
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("Logical Palette##OwPalName", 16.0f));
    ImGui::InputText("Logical Palette##OwPalName",
                     &slicer_options_.logical_palette_name);
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("Output Folder##OwOutDir", 16.0f));
    ImGui::InputText("Output Folder##OwOutDir", &slicer_output_dir_);
    SameLineIfFits(ButtonWidth("Browse...##OwDirBrowse"));
    if (ImGui::SmallButton("Browse...##OwDirBrowse")) {
      const auto dir = util::FileDialogWrapper::ShowOpenFolderDialog();
      if (!dir.empty()) {
        slicer_output_dir_ = dir;
      }
    }
    const bool can_export =
        slice.ok() && !slice->exceeds_budget && !slicer_output_dir_.empty();
    gui::DisabledScope disabled_ow(!can_export);
    if (ImGui::Button(ICON_MD_DOWNLOAD " Export Overworld V2 Pack")) {
      auto res = ExportOverworldProjectPack(*image_, slicer_output_dir_,
                                            slicer_options_);
      if (!res.ok()) {
        slicer_status_ = std::string(res.status().message());
        slicer_status_is_error_ = true;
      } else {
        slicer_status_ = absl::StrFormat(
            "Exported %d Tile8 (%dx%d Tile16) to %s", res->unique_tile_count,
            res->tile16_width, res->tile16_height,
            res->formation_json_path.string());
        slicer_status_is_error_ = false;
      }
    }
  } else {
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("Base Tile8 (dec)##DunBaseTile", 7.5f));
    if (ImGui::InputInt("Base Tile8 (dec)##DunBaseTile",
                        &slicer_options_.base_tile_id)) {
      slicer_options_.base_tile_id =
          std::clamp(slicer_options_.base_tile_id, 0, 1023);
    }
    SameLineIfFits(
        LabeledControlWidth("Palette Row (0-7)##DunPalRow", em * 7.5f));
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("Palette Row (0-7)##DunPalRow", 7.5f));
    if (ImGui::InputInt("Palette Row (0-7)##DunPalRow",
                        &slicer_options_.palette_row)) {
      slicer_options_.palette_row =
          std::clamp(slicer_options_.palette_row, 0, 7);
    }
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("Object .bin##DunObjBin", 16.0f));
    ImGui::InputText("Object .bin##DunObjBin", &slicer_object_bin_path_);
    SameLineIfFits(ButtonWidth("Save As...##DunObjBrowse"));
    if (ImGui::SmallButton("Save As...##DunObjBrowse")) {
      const auto p =
          util::FileDialogWrapper::ShowSaveFileDialog("custom_object", "bin");
      if (!p.empty()) {
        slicer_object_bin_path_ = p;
      }
    }
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth("Sheet .bin##DunSheetBin", 16.0f));
    ImGui::InputText("Sheet .bin##DunSheetBin", &slicer_sheet_bin_path_);
    SameLineIfFits(ButtonWidth("Save As...##DunSheetBrowse"));
    if (ImGui::SmallButton("Save As...##DunSheetBrowse")) {
      const auto p =
          util::FileDialogWrapper::ShowSaveFileDialog("custom_sheet", "bin");
      if (!p.empty()) {
        slicer_sheet_bin_path_ = p;
      }
    }
    const bool can_export = slice.ok() && !slice->exceeds_budget &&
                            !slicer_object_bin_path_.empty() &&
                            !slicer_sheet_bin_path_.empty();
    gui::DisabledScope disabled_dun(!can_export);
    if (ImGui::Button(ICON_MD_DOWNLOAD " Export Object 0x6E (.bin + sheet)")) {
      auto res =
          ExportDungeonCustomObject(*image_, slicer_object_bin_path_,
                                    slicer_sheet_bin_path_, slicer_options_);
      if (!res.ok()) {
        slicer_status_ = std::string(res.status().message());
        slicer_status_is_error_ = true;
      } else {
        slicer_status_ = absl::StrFormat(
            "Exported %d entries (%zuB .bin) + %d Tile8 (%zuB sheet)",
            res->tile_entry_count, res->object_bytes, res->unique_tile_count,
            res->sheet_bytes);
        slicer_status_is_error_ = false;
      }
    }
  }

  if (!slicer_status_.empty()) {
    ImGui::TextColored(
        slicer_status_is_error_ ? gui::GetErrorColor() : gui::GetSuccessColor(),
        "%s", slicer_status_.c_str());
  }
  ImGui::Separator();
  if (ImGui::Button("Close##CloseSlicerModal")) {
    open_slicer_modal_ = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void ImageImportView::DrawWriteIntoSheet() {
  const auto& image = *image_;
  const uint16_t sheet_id = state_->current_sheet_id;
  GraphicsScratchAsset* active_asset =
      (state_->active_scratch_asset_id.has_value() && scratch_view_ != nullptr)
          ? scratch_view_->AssetById(*state_->active_scratch_asset_id)
          : nullptr;

  int target_bpp = 3;
  int max_tile_count = 64;
  uint16_t allowed_mask = 0x00FF;
  std::string target_label;
  std::string unavailable_reason;
  absl::Span<const uint8_t> base_pixels;
  const auto* rom_store = ActiveSheetStore(*state_);

  if (active_asset != nullptr) {
    target_bpp = active_asset->bpp;
    max_tile_count = active_asset->TileCount();
    allowed_mask = static_cast<uint16_t>((1u << target_bpp) - 1u);
    if (const auto* binding = scratch_view_->BindingFor(active_asset->id);
        binding != nullptr) {
      allowed_mask &= binding->allowed_index_mask;
    }
    target_label =
        absl::StrFormat("asset \"%s\" (%dbpp, %d tiles)", active_asset->name,
                        target_bpp, max_tile_count);
    base_pixels = active_asset->pixels;
  } else {
    target_label = absl::StrFormat("sheet 0x%02X (3bpp)", sheet_id);
    const bool arena_is_ours =
        state_->game_data != nullptr &&
        gfx::Arena::Get().gfx_sheets_owner() == state_->game_data;
    if (!arena_is_ours || rom_store == nullptr ||
        !rom_store->HasSheet(sheet_id)) {
      unavailable_reason =
          "The sheets in memory do not belong to the active editable ROM.";
    } else if (zelda3::GetGfxSheetStorageKind(sheet_id) ==
               zelda3::GfxSheetStorageKind::kCompressed2bpp) {
      unavailable_reason = absl::StrFormat(
          "Sheet 0x%02X is 2bpp; switch to a 3bpp ROM sheet or a 2/3/4bpp "
          "custom asset.",
          sheet_id);
    } else {
      base_pixels = rom_store->Sheet(sheet_id);
    }
  }

  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("Target: %s", target_label.c_str());
  }
  if (image.max_index >= (1 << target_bpp)) {
    const std::string match_label =
        absl::StrFormat("Match target (%dbpp)##MatchTargetDepth", target_bpp);
    SameLineIfFits(ButtonWidth(match_label.c_str()));
    if (ImGui::SmallButton(match_label.c_str())) {
      bpp_ = target_bpp;
      RefreshActiveTargetPalette();
      mode_ = !reduce_options_.target_palette_bgr555.empty()
                  ? SheetImageColorMode::kTargetPalette
                  : SheetImageColorMode::kReduce;
      Prepare();
      return;
    }
  }

  ImGui::Checkbox("Snap 8x8 tiles##WriteSnapTile8", &write_snap_tile8_);
  const char* skip_label =
      (ImGui::GetContentRegionAvail().x > 1.0f &&
       CheckboxWidth("Skip transparent (0)###WriteSkipZero") >
           ImGui::GetContentRegionAvail().x)
          ? "Skip index 0###WriteSkipZero"
          : "Skip transparent (0)###WriteSkipZero";
  SameLineIfFits(CheckboxWidth(skip_label));
  ImGui::Checkbox(skip_label, &write_skip_transparent_);

  const float em = EmSize();
  if (write_snap_tile8_) {
    int tile_x = write_dst_tile_x_ / 8;
    int tile_y = write_dst_tile_y_ / 8;
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Dst tile X", 5.5f));
    if (ImGui::InputInt("Dst tile X", &tile_x)) {
      write_dst_tile_x_ = std::clamp(tile_x, 0, 15) * 8;
    }
    SameLineIfFits(LabeledControlWidth("Dst tile Y", em * 5.5f));
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Dst tile Y", 5.5f));
    if (ImGui::InputInt("Dst tile Y", &tile_y)) {
      write_dst_tile_y_ = std::clamp(tile_y, 0, 3) * 8;
    }
  } else {
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Dst X", 5.5f));
    if (ImGui::InputInt("Dst X", &write_dst_tile_x_)) {
      write_dst_tile_x_ = std::clamp(write_dst_tile_x_, 0, kSheetWidth - 1);
    }
    SameLineIfFits(LabeledControlWidth("Dst Y", em * 5.5f));
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Dst Y", 5.5f));
    if (ImGui::InputInt("Dst Y", &write_dst_tile_y_)) {
      write_dst_tile_y_ = std::clamp(write_dst_tile_y_, 0, kSheetHeight - 1);
    }
  }

  write_src_x_ = std::clamp(write_src_x_, 0, std::max(0, image.width - 1));
  write_src_y_ = std::clamp(write_src_y_, 0, std::max(0, image.height - 1));
  if (image.width != kSheetWidth || image.height != kSheetHeight ||
      write_src_x_ != 0 || write_src_y_ != 0 || write_crop_w_ != 0 ||
      write_crop_h_ != 0) {
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Src X", 4.5f));
    if (ImGui::InputInt("Src X", &write_src_x_)) {
      write_src_x_ = std::clamp(write_src_x_, 0, std::max(0, image.width - 1));
    }
    SameLineIfFits(LabeledControlWidth("Src Y", em * 4.5f));
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Src Y", 4.5f));
    if (ImGui::InputInt("Src Y", &write_src_y_)) {
      write_src_y_ = std::clamp(write_src_y_, 0, std::max(0, image.height - 1));
    }
    SameLineIfFits(LabeledControlWidth("W (0=fit)", em * 4.5f));
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("W (0=fit)", 4.5f));
    if (ImGui::InputInt("W (0=fit)", &write_crop_w_)) {
      write_crop_w_ = std::clamp(write_crop_w_, 0, kSheetWidth);
    }
    SameLineIfFits(LabeledControlWidth("H (0=fit)", em * 4.5f));
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("H (0=fit)", 4.5f));
    if (ImGui::InputInt("H (0=fit)", &write_crop_h_)) {
      write_crop_h_ = std::clamp(write_crop_h_, 0, kSheetHeight);
    }
  }

  SheetPartialWriteOptions write_opts;
  write_opts.dst_x = write_dst_tile_x_;
  write_opts.dst_y = write_dst_tile_y_;
  write_opts.src_x = write_src_x_;
  write_opts.src_y = write_src_y_;
  write_opts.width = write_crop_w_;
  write_opts.height = write_crop_h_;
  write_opts.max_bpp = target_bpp;
  write_opts.skip_transparent = write_skip_transparent_;
  write_opts.max_tile_count = max_tile_count;
  write_opts.allowed_index_mask = allowed_mask;

  std::optional<SheetPartialWriteResult> preview_write;
  if (unavailable_reason.empty() && !base_pixels.empty()) {
    auto planned = ApplyImportedSheetRegion(base_pixels, image, write_opts);
    if (!planned.ok()) {
      unavailable_reason = std::string(planned.status().message());
    } else {
      preview_write = std::move(*planned);
    }
  }

  {
    gui::DisabledScope disabled_write(!preview_write.has_value());
    std::string label =
        active_asset != nullptr
            ? absl::StrFormat(ICON_MD_FILE_UPLOAD
                              " Write into asset \"%s\"###ImageImportWrite",
                              active_asset->name)
            : absl::StrFormat(ICON_MD_FILE_UPLOAD
                              " Write into sheet 0x%02X###ImageImportWrite",
                              sheet_id);
    if (ButtonWidth(label.c_str()) > ImGui::GetContentRegionAvail().x) {
      label = active_asset != nullptr
                  ? std::string(ICON_MD_FILE_UPLOAD
                                " Write into asset###ImageImportWrite")
                  : absl::StrFormat(ICON_MD_FILE_UPLOAD
                                    " Write sheet 0x%02X###ImageImportWrite",
                                    sheet_id);
      if (ButtonWidth(label.c_str()) > ImGui::GetContentRegionAvail().x) {
        label = active_asset != nullptr
                    ? std::string(ICON_MD_FILE_UPLOAD
                                  " Write asset###ImageImportWrite")
                    : absl::StrFormat(ICON_MD_FILE_UPLOAD
                                      " Write 0x%02X###ImageImportWrite",
                                      sheet_id);
      }
    }
    if (ImGui::Button(label.c_str()) && preview_write.has_value()) {
      if (active_asset != nullptr) {
        absl::Status status =
            scratch_view_->BeginExternalStroke(active_asset->id);
        if (status.ok()) {
          active_asset->pixels = preview_write->pixels;
          scratch_view_->NotifyAssetPixelsMutated(active_asset->id);
          scratch_view_->EndExternalStroke();
          SetStatus(
              absl::StrFormat("Wrote %zu tile(s) (%d px changed) into %s; undo "
                              "reverts it",
                              preview_write->changed_tiles.size(),
                              preview_write->changed_pixels, target_label),
              false);
        } else {
          SetStatus(std::string(status.message()), true);
        }
      } else {
        const std::string desc =
            absl::StrFormat("Import PNG region into sheet 0x%02X", sheet_id);
        const absl::Status status = ApplyImportedPixelsToRomSheet(
            sheet_id, preview_write->pixels, *state_, undo_manager_, desc);
        SetStatus(
            status.ok()
                ? absl::StrFormat("Wrote %zu tile(s) (%d px changed) into %s; "
                                  "undo reverts it, Save writes the ROM",
                                  preview_write->changed_tiles.size(),
                                  preview_write->changed_pixels, target_label)
                : std::string(status.message()),
            !status.ok());
      }
    }
  }
  if (!unavailable_reason.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       unavailable_reason.c_str());
  } else if (preview_write.has_value()) {
    const int eff_w = write_crop_w_ > 0
                          ? write_crop_w_
                          : std::min(image.width - write_src_x_,
                                     kSheetWidth - write_dst_tile_x_);
    const int eff_h = write_crop_h_ > 0
                          ? write_crop_h_
                          : std::min(image.height - write_src_y_,
                                     kSheetHeight - write_dst_tile_y_);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled(
        "Region: %dx%d px at (%d, %d) · updates %zu tile(s), %d px. Palette "
        "unchanged.",
        eff_w, eff_h, write_dst_tile_x_, write_dst_tile_y_,
        preview_write->changed_tiles.size(), preview_write->changed_pixels);
  }
}

void ImageImportView::DrawPaletteImport() {
  const auto& image = *image_;
  const uint16_t sheet_id = state_->current_sheet_id;
  const GraphicsPaletteSelection* selection = state_->PreviewPalette(sheet_id);
  zelda3::GameData* data = state_->game_data;
  gfx::PaletteGroup* group =
      selection != nullptr && data != nullptr
          ? data->palette_groups.get_group(selection->group)
          : nullptr;
  if (selection == nullptr || group == nullptr || selection->palette < 0 ||
      selection->palette >= static_cast<int>(group->size())) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled(
        "To import the image's colors too, pick a preview palette for sheet "
        "0x%02X in Palette Controls. Colors are never imported "
        "automatically.",
        sheet_id);
    return;
  }

  // Copied: refreshing the previews below may rewrite the selection map.
  const GraphicsPaletteSelection chosen = *selection;
  const auto& target = group->palette_ref(chosen.palette);
  const int count =
      std::min<int>(7, static_cast<int>(image.palette.size()) - 1);
  auto slots =
      PreviewPaletteSlots(chosen.group, target.size(), chosen.row, count);
  std::string label =
      absl::StrFormat(ICON_MD_PALETTE
                      " Import colors 1-%d into %s palette %d row "
                      "%d...###ImageImportPalette",
                      count, chosen.group, chosen.palette, chosen.row);
  if (ButtonWidth(label.c_str()) > ImGui::GetContentRegionAvail().x) {
    label = std::string(ICON_MD_PALETTE " Import colors###ImageImportPalette");
  }
  {
    gui::DisabledScope disabled_import(!slots.ok() || count < 1);
    if (ImGui::Button(label.c_str())) {
      ImGui::OpenPopup("Import palette colors?###ImageImportPaletteConfirm");
    }
  }
  if (!slots.ok()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       std::string(slots.status().message()).c_str());
    return;
  }
  HOVER_HINT(
      "Writes the image's colors 1-7 into the sheet's preview palette row, "
      "after a confirmation. Undo reverts it. Index 0 stays transparent.");

  if (!ImGui::BeginPopupModal(
          "Import palette colors?###ImageImportPaletteConfirm", nullptr,
          ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }
  ImGui::Text(
      "%s palette %d, row %d (SNES colors are 15-bit; low bits "
      "are dropped):",
      chosen.group.c_str(), chosen.palette, chosen.row);
  std::vector<gfx::SnesColor> colors;
  for (int i = 0; i < count; ++i) {
    const auto& c = image.palette[i + 1];
    colors.emplace_back(c[0], c[1], c[2]);
    const int slot = (*slots)[i];
    DrawSwatch(absl::StrFormat("##Old%d", slot).c_str(), ToImVec4(target[slot]),
               absl::StrFormat("Slot %d now", slot));
    ImGui::SameLine();
    ImGui::TextUnformatted(ICON_MD_ARROW_FORWARD);
    ImGui::SameLine();
    DrawSwatch(absl::StrFormat("##New%d", slot).c_str(), ToImVec4(colors[i]),
               absl::StrFormat("Image color %d: #%02X%02X%02X", i + 1, c[0],
                               c[1], c[2]));
    ImGui::SameLine();
    ImGui::Text("slot %d <- image color %d", slot, i + 1);
  }
  if (ImGui::Button("Import colors")) {
    auto& manager = gfx::PaletteManager::Get();
    absl::Status status = absl::OkStatus();
    if (!manager.IsManaging(data)) {
      status = absl::FailedPreconditionError(
          "Palette editing is not active for this ROM");
    } else {
      manager.BeginBatch();
      for (int i = 0; i < count && status.ok(); ++i) {
        status = manager.SetColor(chosen.group, chosen.palette, (*slots)[i],
                                  colors[i]);
      }
      manager.EndBatch();
      RefreshGraphicsPreviewPalettes(*state_);
    }
    SetStatus(status.ok() ? absl::StrFormat("Imported %d colors into %s "
                                            "palette %d row %d",
                                            count, chosen.group, chosen.palette,
                                            chosen.row)
                          : std::string(status.message()),
              !status.ok());
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel")) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

}  // namespace yaze::editor
