#include "app/editor/graphics/project_graphics_assets_panel.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/panel_registration.h"
#include "app/editor/registry/window_context.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/theme_manager.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "util/indexed_png.h"
#include "zelda3/game_data.h"

namespace yaze::editor {

REGISTER_PANEL(ProjectGraphicsAssetsPanel);

namespace {

constexpr size_t kMaxPreviewFileBytes = 4 * 1024 * 1024;
constexpr const char* kFormatFilterLabels[] = {"All",  "4bpp",       "3bpp",
                                               "2bpp", "Sheet JSON", "PNG"};
constexpr const char* kPaletteSourceLabels[] = {
    "Grayscale", "Dungeon Main", "Overworld Main", "Global Sprites", "HUD"};
constexpr const char* kZoomLabels[] = {"1x", "2x", "3x", "4x"};
constexpr float kZoomScales[] = {1.0f, 2.0f, 3.0f, 4.0f};

std::string ToLowerStr(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return s;
}

bool MatchesFormatFilter(zelda3::ProjectGraphicsAssetFormat format,
                         int filter_idx) {
  switch (filter_idx) {
    case 1:
      return format == zelda3::ProjectGraphicsAssetFormat::kRaw4bpp;
    case 2:
      return format == zelda3::ProjectGraphicsAssetFormat::kRaw3bpp;
    case 3:
      return format == zelda3::ProjectGraphicsAssetFormat::kRaw2bpp;
    case 4:
      return format == zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson;
    case 5:
      return format == zelda3::ProjectGraphicsAssetFormat::kPng;
    case 0:
    default:
      return true;
  }
}

gfx::SnesPalette BuildGrayscalePalette(int color_count) {
  gfx::SnesPalette pal;
  const int n = std::clamp(color_count, 2, 16);
  for (int i = 0; i < 16; ++i) {
    const int clamped = std::min(i, n - 1);
    const uint8_t shade =
        static_cast<uint8_t>((clamped * 255) / std::max(1, n - 1));
    pal.AddColor(gfx::SnesColor(shade, shade, shade));
  }
  return pal;
}

const gfx::PaletteGroup* PaletteGroupForSource(
    const zelda3::GameData* game_data, int source_idx) {
  if (game_data == nullptr) {
    return nullptr;
  }
  switch (source_idx) {
    case 1:
      return &game_data->palette_groups.dungeon_main;
    case 2:
      return &game_data->palette_groups.overworld_main;
    case 3:
      return &game_data->palette_groups.global_sprites;
    case 4:
      return &game_data->palette_groups.hud;
    default:
      return nullptr;
  }
}

}  // namespace

void ProjectGraphicsAssetsPanel::SyncProjectRoot() {
  const auto* project = ContentRegistry::Context::current_project();
  std::string desired_root;
  if (project != nullptr) {
    if (!project->code_folder.empty()) {
      desired_root = project->GetAbsolutePath(project->code_folder);
    } else if (!project->assets_folder.empty()) {
      desired_root = project->GetAbsolutePath(project->assets_folder);
    } else if (!project->filepath.empty()) {
      desired_root =
          std::filesystem::path(project->filepath).parent_path().string();
    }
  }

  if (!initial_scan_done_ || desired_root != bound_project_root_) {
    initial_scan_done_ = true;
    bound_project_root_ = desired_root;
    std::snprintf(root_path_buf_.data(), root_path_buf_.size(), "%s",
                  desired_root.c_str());
    if (!desired_root.empty()) {
      RescanDirectory(desired_root);
    } else {
      assets_.clear();
      selected_index_ = -1;
    }
  }
}

void ProjectGraphicsAssetsPanel::RescanDirectory(
    const std::filesystem::path& root) {
  std::string prev_path;
  if (selected_index_ >= 0 &&
      selected_index_ < static_cast<int>(assets_.size())) {
    prev_path = assets_[selected_index_].path.string();
  }

  assets_ = zelda3::DiscoverProjectGraphicsAssets(root);
  selected_index_ = -1;
  preview_width_ = 0;
  preview_height_ = 0;
  preview_error_.clear();

  if (!prev_path.empty()) {
    for (int i = 0; i < static_cast<int>(assets_.size()); ++i) {
      if (assets_[i].path.string() == prev_path) {
        SelectAsset(i);
        return;
      }
    }
  }
  if (!assets_.empty()) {
    SelectAsset(0);
  }
}

void ProjectGraphicsAssetsPanel::SelectAsset(int index) {
  source_page_ = 1;
  edit_error_.clear();
  if (index < 0 || index >= static_cast<int>(assets_.size())) {
    selected_index_ = -1;
    preview_width_ = 0;
    preview_height_ = 0;
    preview_error_.clear();
    return;
  }
  selected_index_ = index;
  RebuildPreviewBitmap(/*palette_only=*/false);
}

int ProjectGraphicsAssetsPanel::AvailablePaletteCount() const {
  const auto* group = PaletteGroupForSource(
      ContentRegistry::Context::game_data(), static_cast<int>(palette_source_));
  if (group == nullptr) {
    return 0;
  }
  return static_cast<int>(group->size());
}

int ProjectGraphicsAssetsPanel::PaletteRowStride() const {
  if (palette_source_ == PaletteSource::kHud && decoded_planar_.bpp == 2)
    return 4;
  return palette_source_ == PaletteSource::kDungeonMain ? 15 : 16;
}

int ProjectGraphicsAssetsPanel::MaxPaletteRowOffset() const {
  const auto* group = PaletteGroupForSource(
      ContentRegistry::Context::game_data(), static_cast<int>(palette_source_));
  if (group == nullptr || group->empty()) {
    return 0;
  }
  const int idx =
      std::clamp(palette_index_, 0, static_cast<int>(group->size()) - 1);
  const auto& full_pal = group->palette_ref(idx);
  const int stride = PaletteRowStride();
  if (static_cast<int>(full_pal.size()) <= stride) {
    return 0;
  }
  return static_cast<int>((full_pal.size() - 1) / stride);
}

gfx::SnesPalette ProjectGraphicsAssetsPanel::BuildSelectedPalette() const {
  const int color_count =
      (decoded_planar_.bpp > 0) ? (1 << std::min(decoded_planar_.bpp, 4)) : 16;
  const auto* group = PaletteGroupForSource(
      ContentRegistry::Context::game_data(), static_cast<int>(palette_source_));
  if (palette_source_ == PaletteSource::kGrayscale || group == nullptr ||
      group->empty()) {
    return BuildGrayscalePalette(color_count);
  }

  const int idx =
      std::clamp(palette_index_, 0, static_cast<int>(group->size()) - 1);
  const auto& full_pal = group->palette_ref(idx);
  if (full_pal.empty()) {
    return BuildGrayscalePalette(color_count);
  }

  gfx::SnesPalette result;
  const int stride = PaletteRowStride();
  const size_t base = static_cast<size_t>(std::max(0, palette_row_offset_)) *
                      static_cast<size_t>(stride);
  // Index 0 acts as transparent/backdrop in SNES tiles.
  result.AddColor(gfx::SnesColor(24, 24, 30));
  for (int i = 1; i < color_count; ++i) {
    const size_t src_idx = (palette_source_ == PaletteSource::kDungeonMain)
                               ? (base + static_cast<size_t>(i - 1))
                               : (base + static_cast<size_t>(i));
    if (src_idx < full_pal.size()) {
      result.AddColor(full_pal[src_idx]);
    } else {
      result.AddColor(gfx::SnesColor(0, 0, 0));
    }
  }
  return result;
}

void ProjectGraphicsAssetsPanel::RebuildPreviewBitmap(bool palette_only) {
  preview_error_.clear();
  if (selected_index_ < 0 ||
      selected_index_ >= static_cast<int>(assets_.size())) {
    preview_width_ = 0;
    preview_height_ = 0;
    return;
  }

  const auto& asset = assets_[selected_index_];
  const int bpp = zelda3::BitsPerPixelForFormat(asset.format);

  if (bpp > 0) {
    if (!palette_only) {
      preview_is_rgba_ = false;
      preview_width_ = 0;
      preview_height_ = 0;
      if (asset.file_size > kMaxPreviewFileBytes) {
        preview_error_ = "Asset exceeds 4 MiB preview limit.";
        return;
      }
      std::ifstream in(asset.path, std::ios::binary);
      if (!in) {
        preview_error_ = "Failed to open graphics file.";
        return;
      }
      std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
      auto decoded =
          zelda3::DecodePlanarSnesGraphics(bytes, bpp, tiles_per_row_);
      if (!decoded.ok()) {
        preview_error_ = std::string(decoded.status().message());
        return;
      }
      decoded_planar_ = std::move(*decoded);
      preview_bitmap_.Create(decoded_planar_.width, decoded_planar_.height, 8,
                             decoded_planar_.pixels);
      preview_bitmap_.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
      preview_width_ = decoded_planar_.width;
      preview_height_ = decoded_planar_.height;
    }

    if (preview_width_ > 0 && preview_height_ > 0) {
      preview_bitmap_.SetPalette(BuildSelectedPalette());
      gfx::Arena::Get().QueueTextureCommand(
          palette_only && preview_bitmap_.texture() != nullptr
              ? gfx::Arena::TextureCommandType::UPDATE
              : gfx::Arena::TextureCommandType::CREATE,
          &preview_bitmap_);
    }
    return;
  }

  if (asset.format == zelda3::ProjectGraphicsAssetFormat::kPng &&
      !palette_only) {
    preview_width_ = 0;
    preview_height_ = 0;
    if (asset.file_size > kMaxPreviewFileBytes) {
      preview_error_ = "PNG exceeds 4 MiB preview limit.";
      return;
    }
    auto bytes_or = util::ReadBinaryFile(asset.path.string());
    if (!bytes_or.ok()) {
      preview_error_ = std::string(bytes_or.status().message());
      return;
    }
    auto png_or = util::DecodePng(*bytes_or);
    if (!png_or.ok()) {
      preview_error_ = std::string(png_or.status().message());
      return;
    }
    const auto& png = *png_or;
    if (png.width <= 0 || png.height <= 0) {
      preview_error_ = "PNG has empty dimensions.";
      return;
    }
    if (png.indexed) {
      preview_is_rgba_ = false;
      preview_bitmap_.Create(png.width, png.height, 8, png.indices);
      std::vector<SDL_Color> colors;
      colors.reserve(png.palette.size());
      for (const auto& c : png.palette) {
        colors.push_back(SDL_Color{c[0], c[1], c[2], c[3]});
      }
      if (!colors.empty()) {
        preview_bitmap_.SetPalette(colors);
      }
    } else {
      preview_is_rgba_ = true;
      preview_bitmap_.Create(png.width, png.height, 32, png.rgba);
    }
    preview_bitmap_.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
    preview_width_ = png.width;
    preview_height_ = png.height;
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &preview_bitmap_);
  }
}

void ProjectGraphicsAssetsPanel::Draw(bool* /*p_open*/) {
  SyncProjectRoot();
  if (auto graphics = CurrentTypedWindowContext<GraphicsEditor>("Graphics")) {
    const auto revision = graphics->source_artwork_revision();
    if (revision != last_source_revision_) {
      last_source_revision_ = revision;
      RebuildPreviewBitmap(/*palette_only=*/false);
    }
  }
  DrawHeaderControls();
  ImGui::Separator();
  DrawAssetList();
  if (selected_index_ >= 0 &&
      selected_index_ < static_cast<int>(assets_.size())) {
    ImGui::Separator();
    DrawAssetInspector(assets_[selected_index_]);
  }
}

void ProjectGraphicsAssetsPanel::DrawHeaderControls() {
  ImGui::TextDisabled(
      "Browse project .4bpp/.3bpp/.2bpp assets, sheet manifests, and PNGs.");

  const float button_w = 78.0f;
  ImGui::SetNextItemWidth(
      std::max(120.0f, ImGui::GetContentRegionAvail().x - button_w - 8.0f));
  if (ImGui::InputTextWithHint("##gfx_asset_root",
                               "Project folder or graphics directory...",
                               root_path_buf_.data(), root_path_buf_.size(),
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    RescanDirectory(std::string(root_path_buf_.data()));
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_REFRESH " Scan", ImVec2(button_w, 0))) {
    RescanDirectory(std::string(root_path_buf_.data()));
  }

  ImGui::SetNextItemWidth(115.0f);
  ImGui::Combo("##fmt_filter", &format_filter_, kFormatFilterLabels,
               IM_ARRAYSIZE(kFormatFilterLabels));
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputTextWithHint("##asset_search", "Filter filename/path...",
                           search_buf_.data(), search_buf_.size());

  int count_4bpp = 0;
  int count_3bpp = 0;
  int count_2bpp = 0;
  int count_manifest = 0;
  int count_expanded_slots = 0;
  for (const auto& a : assets_) {
    switch (a.format) {
      case zelda3::ProjectGraphicsAssetFormat::kRaw4bpp:
        ++count_4bpp;
        break;
      case zelda3::ProjectGraphicsAssetFormat::kRaw3bpp:
        ++count_3bpp;
        break;
      case zelda3::ProjectGraphicsAssetFormat::kRaw2bpp:
        ++count_2bpp;
        break;
      case zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson:
        ++count_manifest;
        count_expanded_slots += a.manifest_expanded_sheet_count;
        break;
      default:
        break;
    }
  }

  ImGui::Text("%zu assets  |  4bpp:%d  3bpp:%d  2bpp:%d  JSON:%d",
              assets_.size(), count_4bpp, count_3bpp, count_2bpp,
              count_manifest);
  if (count_expanded_slots > 0) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetSuccessVec4(), "  |  %d expanded (>=$DF)",
                       count_expanded_slots);
  }
}

void ProjectGraphicsAssetsPanel::DrawAssetList() {
  const std::string query = ToLowerStr(std::string(search_buf_.data()));
  const float list_height =
      std::clamp(ImGui::GetContentRegionAvail().y * 0.38f, 110.0f, 230.0f);

  if (ImGui::BeginTable("##project_gfx_assets_table", 3,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingStretchProp,
                        ImVec2(0.0f, list_height))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Fmt", ImGuiTableColumnFlags_WidthFixed, 68.0f);
    ImGui::TableSetupColumn("Asset Path", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Info", ImGuiTableColumnFlags_WidthFixed, 120.0f);
    ImGui::TableHeadersRow();

    for (int i = 0; i < static_cast<int>(assets_.size()); ++i) {
      const auto& asset = assets_[i];
      if (!MatchesFormatFilter(asset.format, format_filter_)) {
        continue;
      }
      if (!query.empty() &&
          ToLowerStr(asset.relative_path).find(query) == std::string::npos) {
        continue;
      }

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      const bool selected = (i == selected_index_);
      const std::string row_label = absl::StrFormat(
          "%s##asset_%d", zelda3::ProjectGraphicsAssetFormatLabel(asset.format),
          i);
      if (ImGui::Selectable(row_label.c_str(), selected,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        SelectAsset(i);
      }

      ImGui::TableNextColumn();
      ImGui::TextUnformatted(asset.relative_path.c_str());

      ImGui::TableNextColumn();
      if (zelda3::BitsPerPixelForFormat(asset.format) > 0) {
        ImGui::Text("%d tiles (%zu B)", asset.tile_count, asset.file_size);
      } else if (asset.format ==
                 zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson) {
        ImGui::TextUnformatted(asset.manifest_summary.c_str());
      } else {
        ImGui::Text("%zu B", asset.file_size);
      }
    }
    ImGui::EndTable();
  }
}

void ProjectGraphicsAssetsPanel::DrawAssetInspector(
    const zelda3::ProjectGraphicsAsset& asset) {
  ImGui::Text("%s %s", ICON_MD_IMAGE, asset.name.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("(%s, %zu bytes)",
                      zelda3::ProjectGraphicsAssetFormatLabel(asset.format),
                      asset.file_size);

  if (zelda3::BitsPerPixelForFormat(asset.format) > 0) {
    DrawPlanarPreview(asset);
  } else if (asset.format == zelda3::ProjectGraphicsAssetFormat::kPng) {
    DrawPngPreview(asset);
  } else if (asset.format ==
             zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson) {
    DrawManifestInspector(asset);
  }
}

void ProjectGraphicsAssetsPanel::DrawPlanarPreview(
    const zelda3::ProjectGraphicsAsset& asset) {
  bool geometry_changed = false;
  bool palette_changed = false;

  int src_idx = static_cast<int>(palette_source_);
  ImGui::SetNextItemWidth(130.0f);
  if (ImGui::Combo("Palette", &src_idx, kPaletteSourceLabels,
                   IM_ARRAYSIZE(kPaletteSourceLabels))) {
    palette_source_ = static_cast<PaletteSource>(src_idx);
    palette_index_ = 0;
    palette_row_offset_ = 0;
    palette_changed = true;
  }

  const int pal_count = AvailablePaletteCount();
  if (palette_source_ != PaletteSource::kGrayscale && pal_count > 0) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(76.0f);
    if (ImGui::InputInt("Idx", &palette_index_)) {
      palette_index_ = std::clamp(palette_index_, 0, pal_count - 1);
      palette_row_offset_ =
          std::clamp(palette_row_offset_, 0, MaxPaletteRowOffset());
      palette_changed = true;
    }
    const int max_row = MaxPaletteRowOffset();
    if (max_row > 0) {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(76.0f);
      if (ImGui::InputInt("Row", &palette_row_offset_)) {
        palette_row_offset_ = std::clamp(palette_row_offset_, 0, max_row);
        palette_changed = true;
      }
    }
  } else if (palette_source_ != PaletteSource::kGrayscale) {
    ImGui::SameLine();
    ImGui::TextDisabled("(load ROM for ROM palettes)");
  }

  ImGui::SetNextItemWidth(82.0f);
  if (ImGui::Combo("Zoom", &zoom_index_, kZoomLabels,
                   IM_ARRAYSIZE(kZoomLabels))) {
    zoom_index_ = std::clamp(zoom_index_, 0, 3);
  }
  ImGui::SameLine();
  int cols_choice = (tiles_per_row_ == 8) ? 0 : (tiles_per_row_ == 32 ? 2 : 1);
  constexpr const char* kColLabels[] = {"8 tiles", "16 tiles", "32 tiles"};
  ImGui::SetNextItemWidth(92.0f);
  if (ImGui::Combo("Width", &cols_choice, kColLabels,
                   IM_ARRAYSIZE(kColLabels))) {
    tiles_per_row_ = (cols_choice == 0) ? 8 : (cols_choice == 2 ? 32 : 16);
    geometry_changed = true;
  }

  if (geometry_changed) {
    RebuildPreviewBitmap(/*palette_only=*/false);
  } else if (palette_changed) {
    RebuildPreviewBitmap(/*palette_only=*/true);
  }

  // Inline 16-color swatch bar for the active preview palette.
  const auto active_pal = BuildSelectedPalette();
  for (size_t i = 0; i < std::min<size_t>(active_pal.size(), 16u); ++i) {
    if (i > 0) {
      ImGui::SameLine(0.0f, 2.0f);
    }
    const ImVec4 rgb = active_pal[i].rgb();
    const ImVec4 col(rgb.x / 255.0f, rgb.y / 255.0f, rgb.z / 255.0f, 1.0f);
    const std::string swatch_id = absl::StrFormat("##pal_swatch_%zu", i);
    ImGui::ColorButton(
        swatch_id.c_str(), col,
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
        ImVec2(12.0f, 12.0f));
  }

  if (!preview_error_.empty()) {
    ImGui::TextColored(gui::GetErrorVec4(), "%s", preview_error_.c_str());
    return;
  }

  const int page_count = std::max(1, (asset.tile_count + 63) / 64);
  if (page_count > 1) {
    ImGui::SetNextItemWidth(115.0f);
    ImGui::InputInt("Page", &source_page_);
    source_page_ = std::clamp(source_page_, 1, page_count);
    ImGui::SameLine();
    ImGui::TextDisabled("of %d", page_count);
  }
  if (auto graphics = CurrentTypedWindowContext<GraphicsEditor>("Graphics")) {
    if (ImGui::Button("Edit in Pixel Editor")) {
      auto status = graphics->OpenProjectSourceInPixelEditor(
          asset.path, decoded_planar_.bpp,
          static_cast<size_t>(source_page_ - 1), active_pal);
      edit_error_ = status.ok() ? "" : std::string(status.message());
    }
  }
  if (!edit_error_.empty())
    ImGui::TextWrapped("%s", edit_error_.c_str());
  ImGui::TextDisabled("%d tiles (%dx%d px, %dbpp)", asset.tile_count,
                      preview_width_, preview_height_, decoded_planar_.bpp);

  if (ImGui::BeginChild("##planar_preview_scroll", ImVec2(0.0f, 0.0f), true,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    if (preview_bitmap_.texture() != nullptr && preview_width_ > 0 &&
        preview_height_ > 0) {
      const float scale = kZoomScales[std::clamp(zoom_index_, 0, 3)];
      const ImVec2 size(preview_width_ * scale, preview_height_ * scale);
      const ImVec2 pos = ImGui::GetCursorScreenPos();
      ImGui::Image(static_cast<ImTextureID>(
                       reinterpret_cast<intptr_t>(preview_bitmap_.texture())),
                   size);
      ImGui::GetWindowDrawList()->AddRect(
          pos, ImVec2(pos.x + size.x, pos.y + size.y),
          IM_COL32(160, 160, 175, 160), 0.0f, 1.0f);
    } else {
      ImGui::TextDisabled("Preparing texture preview...");
    }
  }
  ImGui::EndChild();
}

void ProjectGraphicsAssetsPanel::DrawPngPreview(
    const zelda3::ProjectGraphicsAsset& /*asset*/) {
  ImGui::SetNextItemWidth(82.0f);
  if (ImGui::Combo("Zoom", &zoom_index_, kZoomLabels,
                   IM_ARRAYSIZE(kZoomLabels))) {
    zoom_index_ = std::clamp(zoom_index_, 0, 3);
  }
  ImGui::SameLine();
  ImGui::TextDisabled("%dx%d px (%s)", preview_width_, preview_height_,
                      preview_is_rgba_ ? "RGBA" : "Indexed");

  if (!preview_error_.empty()) {
    ImGui::TextColored(gui::GetErrorVec4(), "%s", preview_error_.c_str());
    return;
  }

  if (ImGui::BeginChild("##png_preview_scroll", ImVec2(0.0f, 0.0f), true,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    if (preview_bitmap_.texture() != nullptr && preview_width_ > 0 &&
        preview_height_ > 0) {
      const float scale = kZoomScales[std::clamp(zoom_index_, 0, 3)];
      const ImVec2 size(preview_width_ * scale, preview_height_ * scale);
      ImGui::Image(static_cast<ImTextureID>(
                       reinterpret_cast<intptr_t>(preview_bitmap_.texture())),
                   size);
    } else {
      ImGui::TextDisabled("Preparing PNG preview...");
    }
  }
  ImGui::EndChild();
}

void ProjectGraphicsAssetsPanel::DrawManifestInspector(
    const zelda3::ProjectGraphicsAsset& asset) {
  ImGui::TextWrapped("Summary: %s", asset.manifest_summary.c_str());
  if (asset.manifest_expanded_sheet_count > 0) {
    ImGui::TextColored(
        gui::GetSuccessVec4(),
        "Uses %d expanded graphics sheet slot(s) beyond legacy $DE (223).",
        asset.manifest_expanded_sheet_count);
  }

  if (asset.manifest_entries.empty()) {
    if (!asset.manifest_sheet_ids.empty()) {
      ImGui::Text("Referenced sheet IDs:");
      for (int id : asset.manifest_sheet_ids) {
        ImGui::BulletText("$%02X (%d)%s", id, id,
                          id >= 223 ? " [Expanded]" : "");
      }
    } else {
      ImGui::TextDisabled("No sheet entries parsed from this manifest.");
    }
    return;
  }

  if (ImGui::BeginTable("##sheet_manifest_entries", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingStretchProp,
                        ImVec2(0.0f, 0.0f))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Sheet", ImGuiTableColumnFlags_WidthFixed, 64.0f);
    ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed, 92.0f);
    ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed, 130.0f);
    ImGui::TableSetupColumn("Notes", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();

    for (const auto& entry : asset.manifest_entries) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::Text("$%02X", entry.sheet_id);

      ImGui::TableNextColumn();
      if (entry.is_sprite_sheet) {
        ImGui::TextDisabled("Sprite");
      } else if (entry.is_expanded_slot) {
        ImGui::TextColored(gui::GetSuccessVec4(), "Expanded");
      } else {
        ImGui::TextUnformatted("Standard");
      }

      ImGui::TableNextColumn();
      ImGui::TextUnformatted(entry.source.empty() ? "-" : entry.source.c_str());

      ImGui::TableNextColumn();
      ImGui::TextWrapped("%s", entry.note.empty() ? "-" : entry.note.c_str());
    }
    ImGui::EndTable();
  }
}

}  // namespace yaze::editor
