#include "app/editor/graphics/project_graphics_assets_panel.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <system_error>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/panel_registration.h"
#include "app/editor/registry/window_context.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "core/custom_gfx_manifest.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"
#include "zelda3/game_data.h"

namespace yaze::editor {

REGISTER_PANEL(ProjectGraphicsAssetsPanel);

namespace {

constexpr size_t kMaxPreviewFileBytes = 4 * 1024 * 1024;
constexpr const char* kFormatFilterLabels[] = {"All",  "4bpp",       "3bpp",
                                               "2bpp", "Sheet JSON", "PNG"};
constexpr const char* kPaletteSourceLabels[] = {
    "Grayscale",      "Dungeon Main", "Overworld Main",
    "Global Sprites", "HUD",          "Companion .pal"};
constexpr const char* kZoomLabels[] = {"1x", "2x", "3x", "4x"};
constexpr float kZoomScales[] = {1.0f, 2.0f, 3.0f, 4.0f};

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

std::optional<std::pair<std::filesystem::path, gfx::SnesPalette>>
TryLoadJsonCompanionPalette(const std::filesystem::path& asset_path) {
  if (asset_path.empty()) {
    return std::nullopt;
  }
  const std::filesystem::path json_path =
      asset_path.parent_path() / (asset_path.stem().string() + ".json");
  std::error_code ec;
  if (!std::filesystem::exists(json_path, ec) ||
      !std::filesystem::is_regular_file(json_path, ec)) {
    return std::nullopt;
  }
  std::ifstream input(json_path);
  if (!input) {
    return std::nullopt;
  }
  const auto doc = nlohmann::json::parse(input, nullptr, false);
  if (doc.is_discarded() || !doc.is_object() || !doc.contains("palette") ||
      !doc["palette"].is_array()) {
    return std::nullopt;
  }
  const auto& pal_arr = doc["palette"];
  if (pal_arr.size() < 16 || pal_arr.size() > 256) {
    return std::nullopt;
  }
  gfx::SnesPalette pal;
  for (const auto& entry : pal_arr) {
    if (!entry.is_number_integer()) {
      return std::nullopt;
    }
    const int64_t word = entry.get<int64_t>();
    if (word < 0 || word > 0x7FFF) {
      return std::nullopt;
    }
    pal.AddColor(gfx::SnesColor(static_cast<uint16_t>(word)));
  }
  return std::pair{json_path, std::move(pal)};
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

std::optional<std::filesystem::path>
ProjectGraphicsAssetsPanel::DiscoverCompanionPalettePath(
    const std::filesystem::path& asset_path,
    const project::YazeProject* project,
    const core::CustomGfxManifest* manifest) {
  if (asset_path.empty()) {
    return std::nullopt;
  }
  std::error_code ec;
  const std::filesystem::path parent = asset_path.parent_path();
  const std::string stem = asset_path.stem().string();
  const std::filesystem::path candidates[] = {
      parent / (stem + "_yaze_palette.pal"),
      parent / (stem + ".pal"),
  };
  for (const auto& candidate : candidates) {
    if (std::filesystem::exists(candidate, ec) &&
        std::filesystem::is_regular_file(candidate, ec)) {
      return candidate;
    }
  }

  std::optional<core::CustomGfxManifest> loaded_manifest;
  const core::CustomGfxManifest* active_manifest = manifest;
  if (active_manifest == nullptr && project != nullptr) {
    auto loaded = core::CustomGfxManifest::Load(*project);
    if (loaded.ok()) {
      loaded_manifest = std::move(*loaded);
      active_manifest = &*loaded_manifest;
    }
  }
  if (active_manifest == nullptr || project == nullptr) {
    return std::nullopt;
  }

  const auto same_file = [&](const std::filesystem::path& a,
                             const std::filesystem::path& b) {
    if (a.empty() || b.empty()) {
      return false;
    }
    if (a.lexically_normal() == b.lexically_normal()) {
      return true;
    }
    return std::filesystem::equivalent(a, b, ec);
  };

  std::filesystem::path code_root = active_manifest->code_root;
  if (code_root.empty() && !project->code_folder.empty()) {
    code_root = project->GetAbsolutePath(project->code_folder);
  }
  if (code_root.empty()) {
    return std::nullopt;
  }

  for (const auto& entry : active_manifest->assets) {
    if (entry.yaze_pal.empty()) {
      continue;
    }
    bool matches = false;
    for (const auto& rel :
         {entry.yaze_4bpp_bin, entry.compiled_4bpp, entry.editable_png}) {
      if (rel.empty()) {
        continue;
      }
      auto resolved_or = core::ResolveCustomGfxAssetPath(code_root, rel);
      if (resolved_or.ok() && same_file(*resolved_or, asset_path)) {
        matches = true;
        break;
      }
    }
    if (!matches && !entry.id.empty() && stem == entry.id) {
      matches = true;
    }
    if (matches) {
      auto pal_or = core::ResolveCustomGfxAssetPath(code_root, entry.yaze_pal);
      if (pal_or.ok() && std::filesystem::exists(*pal_or, ec) &&
          std::filesystem::is_regular_file(*pal_or, ec)) {
        return *pal_or;
      }
    }
  }
  return std::nullopt;
}

void ProjectGraphicsAssetsPanel::SelectAsset(int index) {
  source_page_ = 1;
  edit_error_.clear();
  companion_pal_path_.clear();
  companion_palette_.reset();
  if (index < 0 || index >= static_cast<int>(assets_.size())) {
    selected_index_ = -1;
    preview_width_ = 0;
    preview_height_ = 0;
    preview_error_.clear();
    if (palette_source_ == PaletteSource::kCompanionPal) {
      palette_source_ = PaletteSource::kGrayscale;
    }
    return;
  }
  selected_index_ = index;

  const auto& asset = assets_[selected_index_];
  if (zelda3::BitsPerPixelForFormat(asset.format) > 0) {
    const auto* project = ContentRegistry::Context::current_project();
    if (project != nullptr) {
      const std::string key =
          absl::StrFormat("%s|%s|%s", project->filepath, project->code_folder,
                          project->graphics_sheets.custom_gfx_manifest);
      if (key != custom_manifest_key_) {
        custom_manifest_key_ = key;
        custom_manifest_cache_.reset();
        if (auto loaded = core::CustomGfxManifest::Load(*project);
            loaded.ok()) {
          custom_manifest_cache_ = std::move(*loaded);
        }
      }
    } else if (!custom_manifest_key_.empty()) {
      custom_manifest_key_.clear();
      custom_manifest_cache_.reset();
    }

    const core::CustomGfxManifest* manifest_ptr =
        custom_manifest_cache_.has_value() ? &*custom_manifest_cache_ : nullptr;
    if (auto companion_path =
            DiscoverCompanionPalettePath(asset.path, project, manifest_ptr)) {
      if (auto pal_or = LoadBgr555SnesPaletteFile(*companion_path);
          pal_or.ok() && !pal_or->empty()) {
        companion_pal_path_ = *companion_path;
        companion_palette_ = std::move(*pal_or);
        palette_source_ = PaletteSource::kCompanionPal;
        palette_row_offset_ = 0;
      }
    }
    if (!companion_palette_.has_value()) {
      if (auto json_pal = TryLoadJsonCompanionPalette(asset.path)) {
        companion_pal_path_ = std::move(json_pal->first);
        companion_palette_ = std::move(json_pal->second);
        palette_source_ = PaletteSource::kCompanionPal;
        palette_row_offset_ = 0;
      }
    }
  }
  if (!companion_palette_.has_value() &&
      palette_source_ == PaletteSource::kCompanionPal) {
    palette_source_ = PaletteSource::kGrayscale;
  }

  RebuildPreviewBitmap(/*palette_only=*/false);
}

int ProjectGraphicsAssetsPanel::AvailablePaletteCount() const {
  if (palette_source_ == PaletteSource::kCompanionPal) {
    return companion_palette_.has_value() ? 1 : 0;
  }
  const auto* group = PaletteGroupForSource(
      ContentRegistry::Context::game_data(), static_cast<int>(palette_source_));
  if (group == nullptr) {
    return 0;
  }
  return static_cast<int>(group->size());
}

int ProjectGraphicsAssetsPanel::PaletteRowStride() const {
  if (palette_source_ == PaletteSource::kCompanionPal) {
    if (decoded_planar_.bpp == 2)
      return 4;
    if (decoded_planar_.bpp == 3)
      return 8;
    return 16;
  }
  if (palette_source_ == PaletteSource::kHud && decoded_planar_.bpp == 2)
    return 4;
  return palette_source_ == PaletteSource::kDungeonMain ? 15 : 16;
}

int ProjectGraphicsAssetsPanel::MaxPaletteRowOffset() const {
  if (palette_source_ == PaletteSource::kCompanionPal) {
    if (!companion_palette_.has_value()) {
      return 0;
    }
    const int stride = PaletteRowStride();
    if (static_cast<int>(companion_palette_->size()) <= stride) {
      return 0;
    }
    return static_cast<int>((companion_palette_->size() - 1) / stride);
  }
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
  if (palette_source_ == PaletteSource::kCompanionPal &&
      companion_palette_.has_value() && !companion_palette_->empty()) {
    gfx::SnesPalette result;
    const int stride = PaletteRowStride();
    const size_t base = static_cast<size_t>(std::max(0, palette_row_offset_)) *
                        static_cast<size_t>(stride);
    result.AddColor(gfx::SnesColor(24, 24, 30));
    for (int i = 1; i < color_count; ++i) {
      const size_t src_idx = base + static_cast<size_t>(i);
      if (src_idx < companion_palette_->size()) {
        result.AddColor((*companion_palette_)[src_idx]);
      } else {
        result.AddColor(gfx::SnesColor(0, 0, 0));
      }
    }
    return result;
  }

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
  const float em = EmSize();
  const ImGuiStyle& style = ImGui::GetStyle();
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled(
        "Browse project .4bpp/.3bpp/.2bpp assets, sheet manifests, and PNGs.");
  }

  const float button_w = ButtonWidth(ICON_MD_REFRESH " Scan");
  const float avail_x = ImGui::GetContentRegionAvail().x;
  const bool scan_same_line =
      avail_x - button_w - style.ItemSpacing.x >= em * 6.0f;
  ImGui::SetNextItemWidth(
      scan_same_line ? std::max(1.0f, avail_x - button_w - style.ItemSpacing.x)
                     : -1.0f);
  if (ImGui::InputTextWithHint("##gfx_asset_root",
                               "Project folder or graphics directory...",
                               root_path_buf_.data(), root_path_buf_.size(),
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    RescanDirectory(std::string(root_path_buf_.data()));
  }
  if (scan_same_line) {
    ImGui::SameLine();
  }
  if (ImGui::Button(ICON_MD_REFRESH " Scan", ImVec2(button_w, 0))) {
    RescanDirectory(std::string(root_path_buf_.data()));
  }

  const float fmt_w =
      std::min(ImGui::GetContentRegionAvail().x * 0.42f, em * 7.5f);
  ImGui::SetNextItemWidth(std::max(1.0f, fmt_w));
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

  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::Text("%zu assets  |  4bpp:%d  3bpp:%d  2bpp:%d  JSON:%d",
                assets_.size(), count_4bpp, count_3bpp, count_2bpp,
                count_manifest);
  }
  if (count_expanded_slots > 0) {
    const std::string exp_text =
        absl::StrFormat("  |  %d expanded (>=$DF)", count_expanded_slots);
    SameLineIfFits(ImGui::CalcTextSize(exp_text.c_str()).x);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetSuccessVec4(), "%s", exp_text.c_str());
  }
}

void ProjectGraphicsAssetsPanel::DrawAssetList() {
  const float em = EmSize();
  const std::string query = ToLowerStr(std::string(search_buf_.data()));
  const float avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float list_height = std::clamp(ImGui::GetContentRegionAvail().y * 0.38f,
                                       em * 7.0f, em * 15.0f);

  if (ImGui::BeginTable("##project_gfx_assets_table", 3,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingStretchProp,
                        ImVec2(0.0f, list_height))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Fmt", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.22f, em * 4.5f));
    ImGui::TableSetupColumn("Asset Path", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Info", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.35f, em * 7.5f));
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
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::Text("%s %s", ICON_MD_IMAGE, asset.name.c_str());
  }
  const std::string meta_text = absl::StrFormat(
      "(%s, %zu bytes)", zelda3::ProjectGraphicsAssetFormatLabel(asset.format),
      asset.file_size);
  SameLineIfFits(ImGui::CalcTextSize(meta_text.c_str()).x);
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", meta_text.c_str());
  }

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
  const float em = EmSize();
  bool geometry_changed = false;
  bool palette_changed = false;

  const int combo_count = companion_palette_.has_value()
                              ? IM_ARRAYSIZE(kPaletteSourceLabels)
                              : IM_ARRAYSIZE(kPaletteSourceLabels) - 1;
  int src_idx = static_cast<int>(palette_source_);
  if (src_idx >= combo_count) {
    src_idx = 0;
  }
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Palette", 8.5f));
  if (ImGui::Combo("Palette", &src_idx, kPaletteSourceLabels, combo_count)) {
    palette_source_ = static_cast<PaletteSource>(src_idx);
    palette_index_ = 0;
    palette_row_offset_ = 0;
    palette_changed = true;
  }

  const int pal_count = AvailablePaletteCount();
  if (palette_source_ == PaletteSource::kCompanionPal &&
      companion_palette_.has_value()) {
    const std::string file_note =
        absl::StrFormat("(%s)", companion_pal_path_.filename().string());
    SameLineIfFits(ImGui::CalcTextSize(file_note.c_str()).x);
    ImGui::TextDisabled("%s", file_note.c_str());
    const int max_row = MaxPaletteRowOffset();
    if (max_row > 0) {
      SameLineIfFits(LabeledControlWidth("Row", em * 5.5f));
      ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Row", 5.5f));
      if (ImGui::InputInt("Row", &palette_row_offset_)) {
        palette_row_offset_ = std::clamp(palette_row_offset_, 0, max_row);
        palette_changed = true;
      }
    }
  } else if (palette_source_ != PaletteSource::kGrayscale && pal_count > 0) {
    SameLineIfFits(LabeledControlWidth("Idx", em * 5.5f));
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Idx", 5.5f));
    if (ImGui::InputInt("Idx", &palette_index_)) {
      palette_index_ = std::clamp(palette_index_, 0, pal_count - 1);
      palette_row_offset_ =
          std::clamp(palette_row_offset_, 0, MaxPaletteRowOffset());
      palette_changed = true;
    }
    const int max_row = MaxPaletteRowOffset();
    if (max_row > 0) {
      SameLineIfFits(LabeledControlWidth("Row", em * 5.5f));
      ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Row", 5.5f));
      if (ImGui::InputInt("Row", &palette_row_offset_)) {
        palette_row_offset_ = std::clamp(palette_row_offset_, 0, max_row);
        palette_changed = true;
      }
    }
  } else if (palette_source_ != PaletteSource::kGrayscale &&
             palette_source_ != PaletteSource::kCompanionPal) {
    const char* rom_pal_msg = "(load ROM for ROM palettes)";
    SameLineIfFits(ImGui::CalcTextSize(rom_pal_msg).x);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", rom_pal_msg);
  }

  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Zoom", 5.5f));
  if (ImGui::Combo("Zoom", &zoom_index_, kZoomLabels,
                   IM_ARRAYSIZE(kZoomLabels))) {
    zoom_index_ = std::clamp(zoom_index_, 0, 3);
  }
  int cols_choice = (tiles_per_row_ == 8) ? 0 : (tiles_per_row_ == 32 ? 2 : 1);
  constexpr const char* kColLabels[] = {"8 tiles", "16 tiles", "32 tiles"};
  SameLineIfFits(LabeledControlWidth("Width", em * 6.5f));
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Width", 6.5f));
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
  const float swatch_px = std::max(12.0f, em * 0.9f);
  for (size_t i = 0; i < std::min<size_t>(active_pal.size(), 16u); ++i) {
    if (i > 0) {
      SameLineIfFits(swatch_px, 2.0f);
    }
    const ImVec4 rgb = active_pal[i].rgb();
    const ImVec4 col(rgb.x / 255.0f, rgb.y / 255.0f, rgb.z / 255.0f, 1.0f);
    const std::string swatch_id = absl::StrFormat("##pal_swatch_%zu", i);
    ImGui::ColorButton(
        swatch_id.c_str(), col,
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
        ImVec2(swatch_px, swatch_px));
  }

  if (!preview_error_.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetErrorVec4(), "%s", preview_error_.c_str());
    return;
  }

  const int page_count = std::max(1, (asset.tile_count + 63) / 64);
  if (page_count > 1) {
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Page", 7.0f));
    ImGui::InputInt("Page", &source_page_);
    source_page_ = std::clamp(source_page_, 1, page_count);
    const std::string page_total = absl::StrFormat("of %d", page_count);
    SameLineIfFits(ImGui::CalcTextSize(page_total.c_str()).x);
    ImGui::TextDisabled("%s", page_total.c_str());
  }
  if (auto graphics = CurrentTypedWindowContext<GraphicsEditor>("Graphics")) {
    const char* edit_full = "Edit in Pixel Editor###EditInPixelEditor";
    const char* edit_label =
        (ImGui::GetContentRegionAvail().x > 1.0f &&
         ButtonWidth(edit_full) > ImGui::GetContentRegionAvail().x)
            ? "Edit Pixels###EditInPixelEditor"
            : edit_full;
    if (ImGui::Button(edit_label)) {
      auto status = graphics->OpenProjectSourceInPixelEditor(
          asset.path, decoded_planar_.bpp,
          static_cast<size_t>(source_page_ - 1), active_pal);
      edit_error_ = status.ok() ? "" : std::string(status.message());
    }
  }
  if (!edit_error_.empty())
    ImGui::TextWrapped("%s", edit_error_.c_str());
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%d tiles (%dx%d px, %dbpp)", asset.tile_count,
                        preview_width_, preview_height_, decoded_planar_.bpp);
  }

  if (ImGui::BeginChild("##planar_preview_scroll", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders,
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
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Zoom", 5.5f));
  if (ImGui::Combo("Zoom", &zoom_index_, kZoomLabels,
                   IM_ARRAYSIZE(kZoomLabels))) {
    zoom_index_ = std::clamp(zoom_index_, 0, 3);
  }
  const std::string dims =
      absl::StrFormat("%dx%d px (%s)", preview_width_, preview_height_,
                      preview_is_rgba_ ? "RGBA" : "Indexed");
  SameLineIfFits(ImGui::CalcTextSize(dims.c_str()).x);
  ImGui::TextDisabled("%s", dims.c_str());

  if (!preview_error_.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetErrorVec4(), "%s", preview_error_.c_str());
    return;
  }

  if (ImGui::BeginChild("##png_preview_scroll", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders,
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
    gui::TextWrapScope wrap_scope(0.0f);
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
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextDisabled("No sheet entries parsed from this manifest.");
    }
    return;
  }

  const float em = EmSize();
  const float avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  if (ImGui::BeginTable("##sheet_manifest_entries", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingStretchProp,
                        ImVec2(0.0f, 0.0f))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Sheet", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.18f, em * 4.0f));
    ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.25f, em * 5.8f));
    ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.30f, em * 8.0f));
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
