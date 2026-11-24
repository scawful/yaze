#include "app/editor/graphics/ui/image_import/image_import_view.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/sheet_png_transfer.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/image_clipboard.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/game_data.h"

namespace yaze::editor {

namespace {

constexpr int kSheetWidth = 128;
constexpr int kSheetHeight = 32;
// Bound ImGui vertex work for large pasted references; every preview spans
// the full artwork, and normal sprite sheets fit at native resolution.
constexpr int kPreviewSamples = 4096;

ImU32 ToImU32(const std::array<uint8_t, 4>& color) {
  return IM_COL32(color[0], color[1], color[2], color[3]);
}

ImVec4 ToImVec4(const gfx::SnesColor& color) {
  const auto rgb = color.rgb();
  return ImVec4(rgb.x / 255.0f, rgb.y / 255.0f, rgb.z / 255.0f, 1.0f);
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
  Prepare();
}

void ImageImportView::Prepare() {
  if (!original_)
    return;
  picked_x_ = picked_y_ = -1;
  auto result = PrepareImportedSheetImage(*original_, mode_, bpp_);
  if (!result.ok()) {
    image_.reset();
    SetStatus(std::string(result.status().message()), true);
    return;
  }
  image_ = std::move(*result);
  SetStatus("Loaded " + source_, false);
}

absl::Status ImageImportView::Update() {
  const char* modes[] = {"Automatic", "Keep exact indices",
                         "Reduce to SNES colors"};
  int choice = static_cast<int>(mode_);
  ImGui::SetNextItemWidth(172);
  if (ImGui::Combo("Color mode", &choice, modes, IM_ARRAYSIZE(modes))) {
    mode_ = static_cast<SheetImageColorMode>(choice);
    Prepare();
  }
  HOVER_HINT(
      "Automatic keeps indexed PNGs and exact swatch strips. Other artwork "
      "is converted to the selected depth.");
  ImGui::SameLine();
  const char* depths[] = {"2bpp (4 colors)", "3bpp (8 colors)",
                          "4bpp (16 colors)"};
  int depth = bpp_ - 2;
  ImGui::SetNextItemWidth(150);
  if (ImGui::Combo("Depth", &depth, depths, IM_ARRAYSIZE(depths))) {
    bpp_ = depth + 2;
    // Exact source indices and manual palette changes are independent of depth.
    if (image_ && image_->source == ImportedImageSource::kReduced)
      Prepare();
  }

  util::FileDialogOptions png_filter;
  png_filter.filters.push_back({"PNG image", "png"});
  ImGui::SetNextItemWidth(320.0f);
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
  ImGui::SameLine();
  const bool clipboard = util::ImageClipboardSupported();
  {
    gui::DisabledScope disabled_paste(!clipboard);
    if (ImGui::Button(ICON_MD_CONTENT_PASTE " Paste from clipboard")) {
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
  auto& image = *image_;
  const auto& source = *original_;
  const int art_height = source.height - (image.strip_removed ? 8 : 0);
  ImGui::TextUnformatted(DescribeImportedSheetImage(image).c_str());
  if (image.max_index >= (1 << bpp_)) {
    ImGui::Text("Source index %d exceeds %dbpp.", image.max_index, bpp_);
    ImGui::SameLine();
    if (ImGui::SmallButton(absl::StrFormat("Reduce to %dbpp", bpp_).c_str())) {
      mode_ = SheetImageColorMode::kReduce;
      Prepare();
      return;
    }
  }
  ImGui::TextWrapped(
      "Click a source pixel to reassign its index, or a result "
      "swatch to edit its color.");
  if (ImGui::BeginTable("##ImportComparison", 2)) {
    ImGui::TableNextColumn();
    ImGui::Text("Original  %d x %d", source.width, art_height);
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
      picked_x_ = (*picked)[0];
      picked_y_ = (*picked)[1];
    }
    ImGui::TableNextColumn();
    ImGui::Text("Result  %d x %d", image.width, image.height);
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
    ImGui::TextDisabled("Transparent padding completes the edge tiles.");
  }
  if (image.source == ImportedImageSource::kReduced) {
    ImGui::TextDisabled("Alpha below 128 uses transparent index 0.");
  }

  if (picked_x_ >= 0) {
    const size_t at = static_cast<size_t>(picked_y_) * source.width + picked_x_;
    const auto* picked = source.indexed
                             ? source.palette[source.indices[at]].data()
                             : &source.rgba[4 * at];
    const int current =
        image.indices[static_cast<size_t>(picked_y_) * image.width + picked_x_];
    ImGui::Text("Source #%02X%02X%02X at (%d, %d)", picked[0], picked[1],
                picked[2], picked_x_, picked_y_);
    if (picked[3] < 128) {
      ImGui::TextDisabled("Pick an opaque source color to remap.");
    } else {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(150);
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
  for (size_t i = 0; i < image.palette.size(); ++i) {
    const auto& c = image.palette[i];
    if (i % 16 != 0)
      ImGui::SameLine(0.0f, 2.0f);
    ImGui::PushID(static_cast<int>(i));
    const ImVec4 color(c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f,
                       c[3] / 255.0f);
    if (ImGui::ColorButton("##Color", color, ImGuiColorEditFlags_NoTooltip,
                           ImVec2(18.0f, 18.0f)) &&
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
    if (ImGui::Button(ICON_MD_CONTENT_COPY " Use as donor sheet")) {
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
  {
    gui::DisabledScope disabled(!fits || !aligned);
    if (ImGui::Button(
            absl::StrFormat(ICON_MD_SAVE " Save %dbpp .bin", bpp_).c_str())) {
      save(EncodeImportedSheetTiles(image, bpp_),
           absl::StrFormat("import_%dbpp", bpp_), "bin");
    }
  }
  HOVER_HINT(!fits || !aligned ? "Choose Reduce to SNES colors to fit the "
                                 "depth and pad to 8x8 tiles."
                               : "Save SNES planar tiles in row-major order.");
  ImGui::SameLine();
  {
    gui::DisabledScope disabled(!fits);
    if (ImGui::Button(ICON_MD_PALETTE " Save SNES .pal")) {
      save(EncodeImportedSheetPalette(image, bpp_), "import_palette", "pal");
    }
  }
  HOVER_HINT(
      "Save the edited SNES palette row as little-endian 15-bit colors.");
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_SAVE " Save indexed PNG")) {
    save(EncodeImportedSheetPng(image), "import_indexed", "png");
  }
  HOVER_HINT("The art without the strip, as an indexed PNG in index order.");
}

void ImageImportView::DrawWriteIntoSheet() {
  const auto& image = *image_;
  const uint16_t sheet_id = state_->current_sheet_id;
  const bool arena_is_ours =
      state_->game_data != nullptr &&
      gfx::Arena::Get().gfx_sheets_owner() == state_->game_data;
  const bool fits = image.width == kSheetWidth &&
                    image.height == kSheetHeight && image.max_index <= 7;
  {
    gui::DisabledScope disabled_write(!arena_is_ours || !fits);
    const std::string label = absl::StrFormat(
        ICON_MD_FILE_UPLOAD " Write into sheet 0x%02X###ImageImportWrite",
        sheet_id);
    if (ImGui::Button(label.c_str())) {
      zelda3::SheetPalette palette{};
      for (size_t i = 0; i < palette.size() && i < image.palette.size(); ++i) {
        palette[i] = {image.palette[i][0], image.palette[i][1],
                      image.palette[i][2]};
      }
      const auto& sheets = gfx::Arena::Get().gfx_sheets();
      const std::vector<uint8_t> pixels = sheet_id < sheets.size()
                                              ? sheets[sheet_id].vector()
                                              : std::vector<uint8_t>{};
      auto png = EncodeImportedSheetPng(image);
      auto preview =
          png.ok() ? PreviewSheetPngImport(sheet_id, pixels, *png, palette)
                   : absl::StatusOr<SheetPngImportPreview>(png.status());
      const absl::Status status =
          preview.ok() ? ApplySheetPngImport(*preview, *state_, undo_manager_)
                       : preview.status();
      SetStatus(status.ok() ? "Wrote " + DescribeSheetPngImport(*preview) +
                                  "; undo reverts it, Save writes the ROM"
                            : std::string(status.message()),
                !status.ok());
    }
  }
  HOVER_HINT(
      !arena_is_ours
          ? "The sheets in memory belong to another open ROM."
          : (!fits ? "Only 128x32 art with indices 0-7 fits a 3bpp sheet."
                   : "Writes the indices as they are, as one undoable step. "
                     "The palette is not changed."));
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
  const std::string label =
      absl::StrFormat(ICON_MD_PALETTE
                      " Import colors 1-%d into %s palette %d row "
                      "%d...###ImageImportPalette",
                      count, chosen.group, chosen.palette, chosen.row);
  {
    gui::DisabledScope disabled_import(!slots.ok() || count < 1);
    if (ImGui::Button(label.c_str())) {
      ImGui::OpenPopup("Import palette colors?###ImageImportPaletteConfirm");
    }
  }
  if (!slots.ok()) {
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
