#include "app/editor/graphics/project_graphics_assets_panel.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>

#include "absl/strings/str_format.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/graphics/graphics_association_links.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/panel_registration.h"
#include "app/editor/registry/window_context.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "core/custom_gfx_manifest.h"
#include "core/overworld_graphics_preview.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"
#include "zelda3/game_data.h"

namespace yaze::editor {

REGISTER_PANEL(ProjectGraphicsAssetsPanel);

namespace {

constexpr size_t kMaxPreviewFileBytes = 4 * 1024 * 1024;
constexpr size_t kMaxMetadataJsonBytes = 256 * 1024;
constexpr size_t kMaxMetadataExcerptChars = 4096;

constexpr const char* kAssetScopeLabels[] = {"All Project", "Preview Transfers",
                                             "Code Folder", "Custom Folder"};
constexpr const char* kFormatFilterLabels[] = {"All",  "4bpp",       "3bpp",
                                               "2bpp", "Sheet JSON", "PNG"};
constexpr const char* kPaletteSourceLabels[] = {
    "Grayscale",      "Dungeon Main", "Overworld Main",
    "Global Sprites", "HUD",          "Companion .pal"};
constexpr const char* kZoomModeLabels[] = {"Fit", "1x", "2x", "3x", "4x"};
constexpr float kFixedZoomScales[] = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f};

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

const char* ResponsiveButtonLabel(const char* full_label,
                                  const char* compact_label) {
  const float avail = ImGui::GetContentRegionAvail().x;
  if (avail > 1.0f && ButtonWidth(full_label) > avail) {
    return compact_label;
  }
  return full_label;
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

const char* CompactFormatTag(zelda3::ProjectGraphicsAssetFormat format) {
  switch (format) {
    case zelda3::ProjectGraphicsAssetFormat::kRaw4bpp:
      return "4bpp";
    case zelda3::ProjectGraphicsAssetFormat::kRaw3bpp:
      return "3bpp";
    case zelda3::ProjectGraphicsAssetFormat::kRaw2bpp:
      return "2bpp";
    case zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson:
      return "JSON";
    case zelda3::ProjectGraphicsAssetFormat::kPng:
      return "PNG";
    case zelda3::ProjectGraphicsAssetFormat::kUnknown:
    default:
      return "?";
  }
}

std::string FormatByteSizeCompact(size_t bytes) {
  if (bytes >= 1024 * 1024) {
    return absl::StrFormat("%.1fM",
                           static_cast<double>(bytes) / (1024.0 * 1024.0));
  }
  if (bytes >= 1024) {
    return absl::StrFormat("%.1fK", static_cast<double>(bytes) / 1024.0);
  }
  return absl::StrFormat("%zuB", bytes);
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

std::string FormatMapBadge(const std::vector<int>& maps, size_t max_inline) {
  std::string out;
  const size_t limit =
      max_inline == 0 ? maps.size() : std::min(max_inline, maps.size());
  for (size_t i = 0; i < limit; ++i) {
    if (i > 0) {
      out += ",";
    }
    out += absl::StrFormat("$%02X", maps[i]);
  }
  if (max_inline > 0 && maps.size() > max_inline) {
    out += absl::StrFormat("+%zu", maps.size() - max_inline);
  }
  return out;
}

uint16_t SnesColorToBgr555(const gfx::SnesColor& color) {
  const ImVec4 rgb = color.rgb();
  const int r =
      std::clamp(static_cast<int>(std::lround(rgb.x * 31.0f / 255.0f)), 0, 31);
  const int g =
      std::clamp(static_cast<int>(std::lround(rgb.y * 31.0f / 255.0f)), 0, 31);
  const int b =
      std::clamp(static_cast<int>(std::lround(rgb.z * 31.0f / 255.0f)), 0, 31);
  return static_cast<uint16_t>(r | (g << 5) | (b << 10));
}

std::optional<std::pair<std::filesystem::path, gfx::SnesPalette>>
TryLoadJsonPaletteFile(const std::filesystem::path& json_path) {
  if (json_path.empty()) {
    return std::nullopt;
  }
  std::error_code ec;
  if (!std::filesystem::exists(json_path, ec) ||
      !std::filesystem::is_regular_file(json_path, ec)) {
    return std::nullopt;
  }
  const auto sz = std::filesystem::file_size(json_path, ec);
  if (ec || sz > kMaxMetadataJsonBytes) {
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

std::optional<std::pair<std::filesystem::path, gfx::SnesPalette>>
TryLoadJsonCompanionPalette(const std::filesystem::path& asset_path) {
  if (asset_path.empty()) {
    return std::nullopt;
  }
  return TryLoadJsonPaletteFile(asset_path.parent_path() /
                                (asset_path.stem().string() + ".json"));
}

std::string ReadBoundedTextExcerpt(const std::filesystem::path& path,
                                   size_t max_chars) {
  std::error_code ec;
  if (path.empty() || !std::filesystem::exists(path, ec) ||
      !std::filesystem::is_regular_file(path, ec)) {
    return "";
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return "";
  }
  std::string buf(max_chars + 1, '\0');
  input.read(buf.data(), static_cast<std::streamsize>(max_chars + 1));
  const size_t read_bytes = static_cast<size_t>(input.gcount());
  const bool truncated = read_bytes > max_chars;
  buf.resize(std::min(read_bytes, max_chars));
  if (truncated) {
    buf += "\n... (truncated)";
  }
  return buf;
}

}  // namespace

void ProjectGraphicsAssetsPanel::SyncProjectRoot() {
  const auto* project = ContentRegistry::Context::current_project();
  std::string desired_root;
  std::string preview_manifest_path;
  std::string project_key;
  if (project != nullptr) {
    if (!project->code_folder.empty()) {
      desired_root = project->GetAbsolutePath(project->code_folder);
    } else if (!project->assets_folder.empty()) {
      desired_root = project->GetAbsolutePath(project->assets_folder);
    } else if (!project->filepath.empty()) {
      desired_root =
          std::filesystem::path(project->filepath).parent_path().string();
    }
    if (!project->overworld_graphics_preview.empty()) {
      preview_manifest_path =
          project->GetAbsolutePath(project->overworld_graphics_preview);
    }
    project_key = absl::StrFormat("%s|%s|%s|%s|%s", project->filepath,
                                  project->code_folder, project->assets_folder,
                                  preview_manifest_path,
                                  project->graphics_sheets.custom_gfx_manifest);
  }

  if (!initial_scan_done_ || desired_root != bound_project_root_ ||
      project_key != bound_project_key_) {
    initial_scan_done_ = true;
    bound_project_root_ = desired_root;
    bound_project_key_ = project_key;
    if (asset_scope_ != AssetScope::kCustomFolder ||
        root_path_buf_[0] == '\0') {
      std::snprintf(root_path_buf_.data(), root_path_buf_.size(), "%s",
                    desired_root.c_str());
    }
    EnsureCustomManifestLoaded(project);
    RefreshPreviewAssets(project);
    RescanForScope();
  }
}

void ProjectGraphicsAssetsPanel::EnsureCustomManifestLoaded(
    const project::YazeProject* project) {
  if (project == nullptr) {
    if (!custom_manifest_key_.empty()) {
      custom_manifest_key_.clear();
      custom_manifest_cache_.reset();
    }
    return;
  }
  const std::string key =
      absl::StrFormat("%s|%s|%s", project->filepath, project->code_folder,
                      project->graphics_sheets.custom_gfx_manifest);
  if (key != custom_manifest_key_) {
    custom_manifest_key_ = key;
    custom_manifest_cache_.reset();
    if (auto loaded = core::CustomGfxManifest::Load(*project); loaded.ok()) {
      custom_manifest_cache_ = std::move(*loaded);
    }
  }
}

void ProjectGraphicsAssetsPanel::RefreshPreviewAssets(
    const project::YazeProject* project) {
  preview_assets_.clear();
  preview_map_badges_.clear();
  preview_metadata_paths_.clear();
  if (project == nullptr || project->overworld_graphics_preview.empty()) {
    return;
  }
  const std::string manifest_path =
      project->GetAbsolutePath(project->overworld_graphics_preview);
  auto refs_or = core::ListOverworldGraphicsPreviewAssets(manifest_path);
  if (!refs_or.ok()) {
    return;
  }
  const std::filesystem::path manifest_dir =
      std::filesystem::path(manifest_path).parent_path();
  const std::filesystem::path project_dir =
      project->filepath.empty()
          ? std::filesystem::path{}
          : std::filesystem::path(project->filepath).parent_path();

  std::error_code ec;
  for (const auto& ref : *refs_or) {
    const std::filesystem::path norm = ref.path.lexically_normal();
    const std::string norm_key = norm.string();
    if (!ref.parent_maps.empty()) {
      preview_map_badges_[norm_key] = ref.parent_maps;
    }
    if (!ref.metadata_path.empty()) {
      preview_metadata_paths_[norm_key] = ref.metadata_path;
    }
    if (!std::filesystem::exists(norm, ec) ||
        !std::filesystem::is_regular_file(norm, ec)) {
      ec.clear();
      continue;
    }
    const size_t file_size = std::filesystem::file_size(norm, ec);
    if (ec) {
      ec.clear();
      continue;
    }
    zelda3::ProjectGraphicsAsset asset;
    asset.path = norm;
    std::filesystem::path rel;
    if (!project_dir.empty()) {
      rel = std::filesystem::relative(norm, project_dir, ec);
    }
    if (ec || rel.empty() || rel.generic_string().rfind("..", 0) == 0) {
      ec.clear();
      if (!manifest_dir.empty()) {
        rel = std::filesystem::relative(norm, manifest_dir, ec);
      }
    }
    asset.relative_path =
        (!ec && !rel.empty()) ? rel.generic_string() : norm.filename().string();
    ec.clear();
    asset.name = norm.filename().string();
    asset.format = zelda3::ProjectGraphicsAssetFormat::kRaw4bpp;
    asset.file_size = file_size;
    asset.tile_count = static_cast<int>(file_size / 32);
    preview_assets_.push_back(std::move(asset));
  }
}

void ProjectGraphicsAssetsPanel::RefreshAssetListMetadata(
    const project::YazeProject* project) {
  asset_meta_.clear();
  EnsureCustomManifestLoaded(project);

  std::map<std::string, const core::CustomGfxAsset*> path_to_custom;
  std::map<std::string, const core::CustomGfxAsset*> stem_to_custom;
  std::filesystem::path code_root;
  if (custom_manifest_cache_.has_value()) {
    code_root = custom_manifest_cache_->code_root;
    if (code_root.empty() && project != nullptr &&
        !project->code_folder.empty()) {
      code_root = project->GetAbsolutePath(project->code_folder);
    }
    for (const auto& entry : custom_manifest_cache_->assets) {
      if (!entry.id.empty()) {
        stem_to_custom.try_emplace(entry.id, &entry);
      }
      if (!code_root.empty()) {
        for (const auto& rel :
             {entry.yaze_4bpp_bin, entry.compiled_4bpp, entry.editable_png}) {
          if (rel.empty()) {
            continue;
          }
          if (auto resolved = core::ResolveCustomGfxAssetPath(code_root, rel);
              resolved.ok()) {
            path_to_custom.try_emplace(resolved->lexically_normal().string(),
                                       &entry);
          }
        }
      }
    }
  }

  std::error_code ec;
  auto populate_swatches = [](AssetListMeta& meta,
                              const gfx::SnesPalette& pal) {
    const int count =
        std::min(4, std::max(0, static_cast<int>(pal.size()) - 1));
    meta.swatch_count = count;
    for (int c = 0; c < count; ++c) {
      meta.swatch_bgr555[static_cast<size_t>(c)] =
          SnesColorToBgr555(pal[static_cast<size_t>(c + 1)]);
    }
    if (count > 0) {
      meta.has_palette = true;
    }
  };

  for (const auto& asset : assets_) {
    const std::string norm_key = asset.path.lexically_normal().string();
    AssetListMeta meta;

    const auto custom_it = path_to_custom.find(norm_key);
    const core::CustomGfxAsset* matched_custom =
        custom_it != path_to_custom.end() ? custom_it->second : nullptr;
    if (matched_custom == nullptr) {
      const auto stem_it = stem_to_custom.find(asset.path.stem().string());
      if (stem_it != stem_to_custom.end()) {
        matched_custom = stem_it->second;
      }
    }
    if (matched_custom != nullptr) {
      meta.custom_asset_id = matched_custom->id;
    }

    if (zelda3::BitsPerPixelForFormat(asset.format) > 0) {
      std::optional<std::filesystem::path> pal_path;
      const std::filesystem::path parent = asset.path.parent_path();
      const std::string stem = asset.path.stem().string();
      for (const auto& candidate :
           {parent / (stem + "_yaze_palette.pal"), parent / (stem + ".pal")}) {
        if (std::filesystem::exists(candidate, ec) &&
            std::filesystem::is_regular_file(candidate, ec)) {
          pal_path = candidate;
          break;
        }
        ec.clear();
      }
      if (!pal_path.has_value() && matched_custom != nullptr &&
          !matched_custom->yaze_pal.empty() && !code_root.empty()) {
        if (auto resolved_pal = core::ResolveCustomGfxAssetPath(
                code_root, matched_custom->yaze_pal);
            resolved_pal.ok() && std::filesystem::exists(*resolved_pal, ec) &&
            std::filesystem::is_regular_file(*resolved_pal, ec)) {
          pal_path = *resolved_pal;
        }
        ec.clear();
      }

      if (pal_path.has_value()) {
        if (auto pal_or = LoadBgr555SnesPaletteFile(*pal_path);
            pal_or.ok() && !pal_or->empty()) {
          populate_swatches(meta, *pal_or);
          meta.palette_hint = pal_path->filename().string();
        }
      }
      if (!meta.has_palette) {
        if (auto json_pal = TryLoadJsonCompanionPalette(asset.path)) {
          populate_swatches(meta, json_pal->second);
          meta.palette_hint = json_pal->first.filename().string();
        }
      }
      if (!meta.has_palette) {
        if (const auto meta_it = preview_metadata_paths_.find(norm_key);
            meta_it != preview_metadata_paths_.end()) {
          if (auto meta_pal = TryLoadJsonPaletteFile(meta_it->second)) {
            populate_swatches(meta, meta_pal->second);
            meta.palette_hint = meta_pal->first.filename().string();
          }
        }
      }
    }

    asset_meta_.emplace(norm_key, std::move(meta));
  }
}

void ProjectGraphicsAssetsPanel::RescanForScope() {
  std::string prev_path;
  if (selected_index_ >= 0 &&
      selected_index_ < static_cast<int>(assets_.size())) {
    prev_path = assets_[selected_index_].path.lexically_normal().string();
  }

  assets_.clear();
  asset_meta_.clear();
  selected_index_ = -1;
  preview_width_ = 0;
  preview_height_ = 0;
  preview_error_.clear();
  action_status_.clear();

  const std::filesystem::path code_root(bound_project_root_);
  const std::filesystem::path custom_root(std::string(root_path_buf_.data()));

  switch (asset_scope_) {
    case AssetScope::kPreviewTransfers:
      assets_ = preview_assets_;
      break;
    case AssetScope::kCodeFolder:
      if (!code_root.empty()) {
        assets_ = zelda3::DiscoverProjectGraphicsAssets(code_root);
      }
      break;
    case AssetScope::kCustomFolder:
      if (!custom_root.empty()) {
        assets_ = zelda3::DiscoverProjectGraphicsAssets(custom_root);
      }
      break;
    case AssetScope::kAllProject:
    default: {
      assets_ = preview_assets_;
      std::set<std::string> seen_paths;
      for (const auto& a : assets_) {
        seen_paths.insert(a.path.lexically_normal().string());
      }
      if (!code_root.empty()) {
        auto code_assets = zelda3::DiscoverProjectGraphicsAssets(code_root);
        for (auto& a : code_assets) {
          const std::string key = a.path.lexically_normal().string();
          if (seen_paths.insert(key).second) {
            assets_.push_back(std::move(a));
          }
        }
      }
      break;
    }
  }

  // Bare .bin files have no inherent bit depth. Only expose sources the
  // project declares as compiled 4bpp, never padded editing copies.
  if (custom_manifest_cache_ && !code_root.empty() &&
      (asset_scope_ == AssetScope::kAllProject ||
       asset_scope_ == AssetScope::kCodeFolder)) {
    std::set<std::filesystem::path> seen;
    for (const auto& a : assets_)
      seen.insert(a.path.lexically_normal());
    for (const auto& entry : custom_manifest_cache_->assets) {
      const auto& rel = entry.compiled_4bpp;
      if (!rel.ends_with(".bin"))
        continue;
      const auto path = core::ResolveCustomGfxAssetPath(code_root, rel);
      if (!path.ok() || !seen.insert(path->lexically_normal()).second)
        continue;
      std::error_code ec;
      const auto bytes = std::filesystem::file_size(*path, ec);
      if (ec || !bytes || bytes % 32 || bytes > kMaxPreviewFileBytes)
        continue;
      zelda3::ProjectGraphicsAsset asset;
      asset.path = *path;
      asset.name = path->filename().string();
      asset.relative_path = rel;
      asset.format = zelda3::ProjectGraphicsAssetFormat::kRaw4bpp;
      asset.file_size = bytes;
      asset.tile_count = static_cast<int>(bytes / 32);
      assets_.push_back(std::move(asset));
    }
  }

  RefreshAssetListMetadata(ContentRegistry::Context::current_project());

  if (!prev_path.empty()) {
    for (int i = 0; i < static_cast<int>(assets_.size()); ++i) {
      if (assets_[i].path.lexically_normal().string() == prev_path) {
        SelectAsset(i);
        return;
      }
    }
  }
  if (!assets_.empty()) {
    SelectAsset(0);
  }
}

void ProjectGraphicsAssetsPanel::RescanDirectory(
    const std::filesystem::path& root) {
  std::snprintf(root_path_buf_.data(), root_path_buf_.size(), "%s",
                root.string().c_str());
  if (!root.empty() && root.string() != bound_project_root_) {
    asset_scope_ = AssetScope::kCustomFolder;
  }
  const auto* project = ContentRegistry::Context::current_project();
  EnsureCustomManifestLoaded(project);
  RefreshPreviewAssets(project);
  RescanForScope();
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
  last_effective_scale_ = 1.0f;
  action_status_.clear();
  action_status_is_error_ = false;
  companion_pal_path_.clear();
  companion_palette_.reset();
  metadata_cache_path_.clear();
  metadata_sha256_.clear();
  metadata_json_excerpt_.clear();
  metadata_json_source_name_.clear();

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
    EnsureCustomManifestLoaded(project);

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
    if (!companion_palette_.has_value()) {
      const std::string norm_key = asset.path.lexically_normal().string();
      if (const auto meta_it = preview_metadata_paths_.find(norm_key);
          meta_it != preview_metadata_paths_.end()) {
        if (auto meta_pal = TryLoadJsonPaletteFile(meta_it->second)) {
          companion_pal_path_ = std::move(meta_pal->first);
          companion_palette_ = std::move(meta_pal->second);
          palette_source_ = PaletteSource::kCompanionPal;
          palette_row_offset_ = 0;
        }
      }
    }
  }
  if (!companion_palette_.has_value() &&
      palette_source_ == PaletteSource::kCompanionPal) {
    palette_source_ = PaletteSource::kGrayscale;
  }

  const auto name = asset.path.filename().string();
  if ((name == "gust_jar_gbc.4bpp" || name == "gust_jar_world.4bpp") &&
      ContentRegistry::Context::game_data()) {
    palette_source_ = PaletteSource::kGlobalSprites;
    palette_index_ = 0;
    palette_row_offset_ = name == "gust_jar_gbc.4bpp" ? 1 : 3;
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
  // Global OBJ rows store colors 1..15, with transparent zero implicit.
  return (palette_source_ == PaletteSource::kDungeonMain ||
          palette_source_ == PaletteSource::kGlobalSprites)
             ? 15
             : 16;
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
    const size_t src_idx = (stride == 15) ? (base + static_cast<size_t>(i - 1))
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

void ProjectGraphicsAssetsPanel::EnsureAssetMetadataDetailsLoaded(
    const zelda3::ProjectGraphicsAsset& asset) {
  if (metadata_cache_path_ == asset.path) {
    return;
  }
  metadata_cache_path_ = asset.path;
  metadata_sha256_.clear();
  metadata_json_excerpt_.clear();
  metadata_json_source_name_.clear();

  if (asset.file_size <= kMaxPreviewFileBytes) {
    auto sha_or = core::ComputeSourceArtifactFileSha256(asset.path);
    metadata_sha256_ = sha_or.ok() ? *sha_or : std::string("unavailable");
  } else {
    metadata_sha256_ = "skipped (>4 MiB)";
  }

  if (asset.format == zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson) {
    metadata_json_source_name_ = asset.name;
    metadata_json_excerpt_ =
        ReadBoundedTextExcerpt(asset.path, kMaxMetadataExcerptChars);
    return;
  }

  const std::string norm_key = asset.path.lexically_normal().string();
  if (const auto meta_it = preview_metadata_paths_.find(norm_key);
      meta_it != preview_metadata_paths_.end()) {
    metadata_json_source_name_ = meta_it->second.filename().string();
    metadata_json_excerpt_ =
        ReadBoundedTextExcerpt(meta_it->second, kMaxMetadataExcerptChars);
    return;
  }

  const std::filesystem::path sidecar_json =
      asset.path.parent_path() / (asset.path.stem().string() + ".json");
  std::error_code ec;
  if (std::filesystem::exists(sidecar_json, ec) &&
      std::filesystem::is_regular_file(sidecar_json, ec)) {
    metadata_json_source_name_ = sidecar_json.filename().string();
    metadata_json_excerpt_ =
        ReadBoundedTextExcerpt(sidecar_json, kMaxMetadataExcerptChars);
  }
}

std::vector<int> ProjectGraphicsAssetsPanel::BuildVisibleAssetIndices() const {
  const std::string query = ToLowerStr(std::string(search_buf_.data()));
  std::vector<int> visible;
  visible.reserve(assets_.size());
  for (int i = 0; i < static_cast<int>(assets_.size()); ++i) {
    const auto& asset = assets_[i];
    if (item_sources_only_) {
      const auto rel = ToLowerStr(asset.relative_path);
      if (!zelda3::BitsPerPixelForFormat(asset.format) ||
          !(rel.starts_with("data/graphics/items/") ||
            rel.starts_with("data/graphics/item_receipts/") ||
            rel.starts_with("items/gfx/")))
        continue;
    }
    if (!MatchesFormatFilter(asset.format, format_filter_)) {
      continue;
    }
    if (!query.empty()) {
      const std::string norm_key = asset.path.lexically_normal().string();
      bool matched =
          ToLowerStr(asset.name).find(query) != std::string::npos ||
          ToLowerStr(asset.relative_path).find(query) != std::string::npos ||
          ToLowerStr(zelda3::ProjectGraphicsAssetFormatLabel(asset.format))
                  .find(query) != std::string::npos;
      if (!matched) {
        if (const auto badge_it = preview_map_badges_.find(norm_key);
            badge_it != preview_map_badges_.end() &&
            !badge_it->second.empty()) {
          const std::string map_str =
              ToLowerStr(FormatMapBadge(badge_it->second, 0));
          if (map_str.find(query) != std::string::npos) {
            matched = true;
          }
        }
      }
      if (!matched) {
        if (const auto meta_it = asset_meta_.find(norm_key);
            meta_it != asset_meta_.end() &&
            !meta_it->second.custom_asset_id.empty()) {
          if (ToLowerStr(meta_it->second.custom_asset_id).find(query) !=
              std::string::npos) {
            matched = true;
          }
        }
      }
      if (!matched) {
        continue;
      }
    }
    visible.push_back(i);
  }
  return visible;
}

void ProjectGraphicsAssetsPanel::HandleAssetListKeyboardNav(
    const std::vector<int>& visible_indices, bool allow_nav) {
  if (!allow_nav || visible_indices.empty()) {
    return;
  }
  const bool press_down = ImGui::IsKeyPressed(ImGuiKey_DownArrow, true);
  const bool press_up = ImGui::IsKeyPressed(ImGuiKey_UpArrow, true);
  const bool press_home = ImGui::IsKeyPressed(ImGuiKey_Home, false);
  const bool press_end = ImGui::IsKeyPressed(ImGuiKey_End, false);
  if (!press_down && !press_up && !press_home && !press_end) {
    return;
  }

  int target_asset_index = -1;
  if (press_home) {
    target_asset_index = visible_indices.front();
  } else if (press_end) {
    target_asset_index = visible_indices.back();
  } else {
    auto it = std::find(visible_indices.begin(), visible_indices.end(),
                        selected_index_);
    if (it == visible_indices.end()) {
      target_asset_index =
          press_down ? visible_indices.front() : visible_indices.back();
    } else {
      const size_t pos = static_cast<size_t>(it - visible_indices.begin());
      if (press_down && pos + 1 < visible_indices.size()) {
        target_asset_index = visible_indices[pos + 1];
      } else if (press_up && pos > 0) {
        target_asset_index = visible_indices[pos - 1];
      }
    }
  }

  if (target_asset_index >= 0 && target_asset_index != selected_index_) {
    SelectAsset(target_asset_index);
    scroll_to_selected_ = true;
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

  const std::vector<int> visible_indices = BuildVisibleAssetIndices();
  DrawHeaderControls(static_cast<int>(visible_indices.size()));
  ImGui::Separator();
  DrawAssetList(visible_indices);

  if (selected_index_ >= 0 &&
      selected_index_ < static_cast<int>(assets_.size())) {
    ImGui::Separator();
    DrawAssetInspector(assets_[selected_index_]);
  }
}

void ProjectGraphicsAssetsPanel::DrawHeaderControls(int filtered_count) {
  const float em = EmSize();
  const ImGuiStyle& style = ImGui::GetStyle();

  // Row 1: Scope switcher + Refresh button.
  const float refresh_w = ImGui::GetFrameHeight();
  const float avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float scope_w =
      std::max(1.0f, avail_x - refresh_w - style.ItemSpacing.x);
  int scope_idx = static_cast<int>(asset_scope_);
  ImGui::SetNextItemWidth(scope_w);
  if (ImGui::Combo("##asset_scope", &scope_idx, kAssetScopeLabels,
                   IM_ARRAYSIZE(kAssetScopeLabels))) {
    asset_scope_ = static_cast<AssetScope>(scope_idx);
    if (asset_scope_ != AssetScope::kCustomFolder &&
        !bound_project_root_.empty()) {
      std::snprintf(root_path_buf_.data(), root_path_buf_.size(), "%s",
                    bound_project_root_.c_str());
    }
    const auto* project = ContentRegistry::Context::current_project();
    EnsureCustomManifestLoaded(project);
    RefreshPreviewAssets(project);
    RescanForScope();
  }
  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_REFRESH "##rescan_assets", refresh_w)) {
    const auto* project = ContentRegistry::Context::current_project();
    EnsureCustomManifestLoaded(project);
    RefreshPreviewAssets(project);
    RescanForScope();
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
    ImGui::SetTooltip("Rescan graphics assets for current scope");
  }

  // Progressive disclosure: custom folder path input only shown for Custom Folder.
  if (asset_scope_ == AssetScope::kCustomFolder) {
    const float button_w = ButtonWidth(ICON_MD_REFRESH " Scan");
    const float row_avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const bool scan_same_line =
        row_avail_x - button_w - style.ItemSpacing.x >= em * 6.0f;
    ImGui::SetNextItemWidth(
        scan_same_line
            ? std::max(1.0f, row_avail_x - button_w - style.ItemSpacing.x)
            : -1.0f);
    if (ImGui::InputTextWithHint("##gfx_asset_root",
                                 "Custom graphics directory...",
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
  }

  // Row 2: Instant search filter + clear button + Format filter combo.
  const float filter_avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const bool has_search = search_buf_[0] != '\0';
  const float clear_w =
      has_search ? (ImGui::GetFrameHeight() + style.ItemSpacing.x) : 0.0f;
  const float fmt_w = std::clamp(filter_avail_x * 0.34f, em * 4.5f, em * 7.0f);
  const float min_search_w = em * 6.5f;
  const bool fmt_same_line =
      filter_avail_x >= (min_search_w + clear_w + fmt_w + style.ItemSpacing.x);
  const float search_w = fmt_same_line
                             ? std::max(1.0f, filter_avail_x - clear_w - fmt_w -
                                                  style.ItemSpacing.x)
                             : std::max(1.0f, filter_avail_x - clear_w);

  ImGui::SetNextItemWidth(search_w);
  ImGui::InputTextWithHint("##asset_search", "Search name, map ($XX), path...",
                           search_buf_.data(), search_buf_.size());
  if ((ImGui::IsItemActive() || ImGui::IsItemDeactivated()) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape) && search_buf_[0] != '\0') {
    search_buf_[0] = '\0';
  }
  if (has_search) {
    ImGui::SameLine();
    const float btn_sz = ImGui::GetFrameHeight();
    if (gui::SmallIconButton(ICON_MD_CLOSE "##clear_asset_search", btn_sz)) {
      search_buf_[0] = '\0';
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::SetTooltip("Clear search filter (Esc)");
    }
  }
  if (fmt_same_line) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(fmt_w);
  } else {
    ImGui::SetNextItemWidth(std::min(filter_avail_x, em * 8.5f));
  }
  ImGui::Combo("##fmt_filter", &format_filter_, kFormatFilterLabels,
               IM_ARRAYSIZE(kFormatFilterLabels));

  SameLineIfFits(ButtonWidth("Item frames") + ImGui::GetFrameHeight());
  ImGui::Checkbox("Item frames", &item_sources_only_);

  // Row 3: Concise count & special badges.
  int count_expanded_slots = 0;
  for (const auto& a : assets_) {
    if (a.format == zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson) {
      count_expanded_slots += a.manifest_expanded_sheet_count;
    }
  }

  {
    gui::ScopedTabularFont tabular;
    gui::TextWrapScope wrap_scope(0.0f);
    if (filtered_count != static_cast<int>(assets_.size())) {
      ImGui::TextDisabled("%d / %zu assets", filtered_count, assets_.size());
    } else {
      ImGui::TextDisabled("%zu assets", assets_.size());
    }
  }
  if (!preview_assets_.empty()) {
    gui::ScopedTabularFont tabular;
    const std::string prev_text =
        absl::StrFormat("· Preview:%zu", preview_assets_.size());
    SameLineIfFits(ImGui::CalcTextSize(prev_text.c_str()).x);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetPrimaryVec4(), "%s", prev_text.c_str());
  }
  if (count_expanded_slots > 0) {
    gui::ScopedTabularFont tabular;
    const std::string exp_text =
        absl::StrFormat("· %d expanded (>=$DF)", count_expanded_slots);
    SameLineIfFits(ImGui::CalcTextSize(exp_text.c_str()).x);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetSuccessVec4(), "%s", exp_text.c_str());
  }
}

void ProjectGraphicsAssetsPanel::DrawAssetList(
    const std::vector<int>& visible_indices) {
  const float em = EmSize();
  const float avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float list_height = std::clamp(ImGui::GetContentRegionAvail().y * 0.34f,
                                       em * 6.5f, em * 14.0f);

  const bool can_keyboard_nav =
      !visible_indices.empty() &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      !ImGui::GetIO().WantTextInput &&
      !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
  HandleAssetListKeyboardNav(visible_indices, can_keyboard_nav);

  if (visible_indices.empty()) {
    if (ImGui::BeginChild("##project_gfx_assets_empty",
                          ImVec2(0.0f, list_height), ImGuiChildFlags_Borders)) {
      if (assets_.empty()) {
        gui::DrawEmptyState(
            {ICON_MD_FOLDER_OPEN, "No graphics assets found",
             "Scan a project or custom folder to browse planar sheets, "
             "manifests, and PNGs.",
             nullptr, nullptr, true});
      } else {
        gui::DrawEmptyState(
            {ICON_MD_FILTER_ALT_OFF, "No assets match filter",
             "No project graphics assets match the current search or format "
             "filter.",
             HasActiveFilters() ? "Clear filter" : nullptr,
             [this]() { ClearFilters(); }, true});
      }
    }
    ImGui::EndChild();
    return;
  }

  const ImU32 swatch_border_col = ImGui::GetColorU32(gui::ConvertColorToImVec4(
      gui::ThemeManager::Get().GetCurrentTheme().border.WithAlpha(0.78f)));

  if (ImGui::BeginTable("##project_gfx_assets_table", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingStretchProp,
                        ImVec2(0.0f, list_height))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Fmt", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.17f, em * 3.3f));
    ImGui::TableSetupColumn("Asset", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Pal", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.14f, em * 2.4f));
    ImGui::TableSetupColumn("Info", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.25f, em * 5.8f));
    ImGui::TableHeadersRow();

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(visible_indices.size()));
    if (scroll_to_selected_) {
      for (int row = 0; row < static_cast<int>(visible_indices.size()); ++row) {
        if (visible_indices[static_cast<size_t>(row)] == selected_index_) {
          clipper.IncludeItemByIndex(row);
          break;
        }
      }
    }
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const int i = visible_indices[static_cast<size_t>(row)];
        const auto& asset = assets_[i];
        const bool selected = (i == selected_index_);
        const std::string norm_key = asset.path.lexically_normal().string();
        const auto badge_it = preview_map_badges_.find(norm_key);
        const auto meta_it = asset_meta_.find(norm_key);
        const AssetListMeta* list_meta =
            meta_it != asset_meta_.end() ? &meta_it->second : nullptr;
        const bool has_maps =
            badge_it != preview_map_badges_.end() && !badge_it->second.empty();

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const char* fmt_tag = CompactFormatTag(asset.format);
        const std::string row_label =
            absl::StrFormat("%s##asset_%d", fmt_tag, i);
        const ImVec4 fmt_color =
            ((list_meta != nullptr && !list_meta->custom_asset_id.empty()) ||
             has_maps)
                ? gui::GetPrimaryVec4()
                : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        {
          gui::StyleColorGuard fmt_guard(ImGuiCol_Text, fmt_color);
          if (ImGui::Selectable(row_label.c_str(), selected,
                                ImGuiSelectableFlags_SpanAllColumns)) {
            SelectAsset(i);
          }
        }
        if (selected && scroll_to_selected_) {
          ImGui::SetScrollHereY(0.5f);
          scroll_to_selected_ = false;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
          ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
          ImGui::TextUnformatted(asset.name.c_str());
          if (asset.relative_path != asset.name) {
            ImGui::TextDisabled("%s", asset.relative_path.c_str());
          }
          {
            gui::ScopedTabularFont tabular;
            if (zelda3::BitsPerPixelForFormat(asset.format) > 0) {
              ImGui::TextDisabled(
                  "%s · %d tiles (%zu bytes)",
                  zelda3::ProjectGraphicsAssetFormatLabel(asset.format),
                  asset.tile_count, asset.file_size);
            } else {
              ImGui::TextDisabled(
                  "%s (%zu bytes)",
                  zelda3::ProjectGraphicsAssetFormatLabel(asset.format),
                  asset.file_size);
            }
          }
          if (list_meta != nullptr && list_meta->has_palette) {
            ImGui::TextColored(gui::GetPrimaryVec4(), "Palette: %s",
                               list_meta->palette_hint.c_str());
          }
          if (has_maps) {
            gui::ScopedTabularFont tabular;
            ImGui::TextColored(gui::GetSuccessVec4(), "Maps: %s",
                               FormatMapBadge(badge_it->second, 0).c_str());
          }
          ImGui::EndTooltip();
        }

        ImGui::TableNextColumn();
        ImGui::TextUnformatted(asset.name.c_str());

        ImGui::TableNextColumn();
        if (list_meta != nullptr && list_meta->has_palette &&
            list_meta->swatch_count > 0) {
          const float cell_w =
              std::max(12.0f, ImGui::GetContentRegionAvail().x);
          const float sw_h = std::max(8.0f, em * 0.65f);
          const int n = std::min(list_meta->swatch_count, 4);
          const float total_w =
              std::min(cell_w, static_cast<float>(n) * 5.0f + 2.0f);
          const ImVec2 p0 = ImGui::GetCursorScreenPos();
          const float py =
              p0.y + std::max(0.0f, (ImGui::GetTextLineHeight() - sw_h) * 0.5f);
          ImGui::Dummy(ImVec2(total_w, ImGui::GetTextLineHeight()));
          ImDrawList* draw = ImGui::GetWindowDrawList();
          const float sw_w =
              std::max(2.0f, (total_w - 2.0f) / static_cast<float>(n));
          for (int c = 0; c < n; ++c) {
            const float x0 = p0.x + 1.0f + static_cast<float>(c) * sw_w;
            const float x1 =
                (c == n - 1) ? (p0.x + total_w - 1.0f) : (x0 + sw_w);
            draw->AddRectFilled(
                ImVec2(x0, py), ImVec2(x1, py + sw_h),
                Bgr555ToImU32(
                    list_meta->swatch_bgr555[static_cast<size_t>(c)]));
          }
          draw->AddRect(ImVec2(p0.x, py), ImVec2(p0.x + total_w, py + sw_h),
                        swatch_border_col);
        } else if (asset.format == zelda3::ProjectGraphicsAssetFormat::kPng) {
          ImGui::TextDisabled("img");
        } else if (asset.format ==
                   zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson) {
          ImGui::TextDisabled("-");
        } else {
          ImGui::TextDisabled("gray");
        }

        ImGui::TableNextColumn();
        {
          gui::ScopedTabularFont tabular;
          if (has_maps) {
            const std::string badge = FormatMapBadge(badge_it->second, 2);
            ImGui::TextColored(gui::GetSuccessVec4(), "%s", badge.c_str());
          } else if (zelda3::BitsPerPixelForFormat(asset.format) > 0) {
            ImGui::TextDisabled("%dt", asset.tile_count);
          } else if (asset.format ==
                     zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson) {
            if (asset.manifest_expanded_sheet_count > 0) {
              ImGui::TextColored(gui::GetSuccessVec4(), "%d>$DF",
                                 asset.manifest_expanded_sheet_count);
            } else {
              ImGui::TextDisabled("%zu sh", asset.manifest_sheet_ids.size());
            }
          } else {
            ImGui::TextDisabled("%s",
                                FormatByteSizeCompact(asset.file_size).c_str());
          }
        }
      }
    }
    ImGui::EndTable();
  }
}

void ProjectGraphicsAssetsPanel::OpenInSheetBrowser(
    const zelda3::ProjectGraphicsAsset& asset, const AssetListMeta* list_meta) {
  action_status_.clear();
  action_status_is_error_ = false;

  if (list_meta != nullptr && !list_meta->custom_asset_id.empty()) {
    if (auto* bus = ContentRegistry::Context::event_bus()) {
      bus->Publish(JumpToCustomSheetRequestEvent::Create(
          list_meta->custom_asset_id, std::nullopt,
          /*open_pixel_editor=*/false, ActiveAssociationSessionId()));
      action_status_ = "Shown in Sheet Browser: " + list_meta->custom_asset_id;
      return;
    }
    if (auto graphics = CurrentTypedWindowContext<GraphicsEditor>("Graphics")) {
      const auto status = graphics->OpenCustomAssetById(
          list_meta->custom_asset_id, std::nullopt, false);
      if (status.ok()) {
        action_status_ =
            "Shown in Sheet Browser: " + list_meta->custom_asset_id;
      } else {
        action_status_ = std::string(status.message());
        action_status_is_error_ = true;
      }
      return;
    }
  }

  if (asset.format == zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson &&
      !asset.manifest_sheet_ids.empty()) {
    const int sheet_id = asset.manifest_sheet_ids.front();
    if (auto graphics = CurrentTypedWindowContext<GraphicsEditor>("Graphics")) {
      if (sheet_id >= 0 && sheet_id < 256) {
        graphics->SelectSheet(static_cast<uint16_t>(sheet_id));
      }
    }
    OpenAssociationWorkspacePanel("graphics.sheet_browser_v2");
    action_status_ = absl::StrFormat("Opened Sheet Browser ($%02X)", sheet_id);
    return;
  }

  CatalogTileBrowserFocusRequest focus;
  focus.search = asset.path.stem().string();
  focus.asset_id_or_name = asset.path.stem().string();
  RequestCatalogTileBrowserFocus(focus);
  if (OpenAssociationWorkspacePanel("graphics.sheet_browser_v2")) {
    action_status_ = "Opened Sheet Browser";
  } else {
    action_status_ = "Sheet Browser panel unavailable in current workspace";
    action_status_is_error_ = true;
  }
}

void ProjectGraphicsAssetsPanel::JumpToOverworldMap(int map_id) {
  action_status_.clear();
  action_status_is_error_ = false;
  if (map_id < 0) {
    return;
  }
  if (ContentRegistry::Context::event_bus() == nullptr) {
    action_status_ = "Overworld jump bus unavailable";
    action_status_is_error_ = true;
    return;
  }
  PublishAssociationJump(AssociationLinkKind::kMap, map_id);
  action_status_ = absl::StrFormat("Jumped to Map $%02X", map_id);
}

void ProjectGraphicsAssetsPanel::DrawActionBar(
    const zelda3::ProjectGraphicsAsset& asset,
    const std::vector<int>* bound_maps, const AssetListMeta* list_meta,
    const gfx::SnesPalette* active_pal) {
  const int bpp = zelda3::BitsPerPixelForFormat(asset.format);
  bool has_prev_btn = false;

  if (bpp > 0) {
    auto graphics = CurrentTypedWindowContext<GraphicsEditor>("Graphics");
    const bool can_edit = static_cast<bool>(graphics) &&
                          active_pal != nullptr && preview_error_.empty();
    const char* edit_label = ResponsiveButtonLabel(
        ICON_MD_BRUSH " Edit in Pixel Editor###EditInPixelEditor",
        ICON_MD_BRUSH " Edit Pixels###EditInPixelEditor");
    {
      gui::DisabledScope dis(!can_edit);
      if (ImGui::Button(edit_label)) {
        const auto status = graphics->OpenProjectSourceInPixelEditor(
            asset.path, decoded_planar_.bpp,
            static_cast<size_t>(std::max(0, source_page_ - 1)), *active_pal);
        if (status.ok()) {
          action_status_ = "Opened in Pixel Editor";
          action_status_is_error_ = false;
        } else {
          action_status_ = std::string(status.message());
          action_status_is_error_ = true;
        }
      }
    }
    if (!can_edit &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", graphics ? "Preview must decode cleanly to edit"
                                       : "Open Graphics Editor to edit pixels");
    }
    has_prev_btn = true;
  }

  const char* sheet_full = ICON_MD_COLLECTIONS_BOOKMARK
      " Show in Sheet Browser###ShowInSheetBrowser";
  const char* sheet_compact =
      ICON_MD_COLLECTIONS_BOOKMARK " Sheet Browser###ShowInSheetBrowser";
  const char* sheet_label = sheet_full;
  if (has_prev_btn) {
    if (CanFitSameLine(ButtonWidth(sheet_full))) {
      ImGui::SameLine();
    } else {
      sheet_label = ResponsiveButtonLabel(sheet_full, sheet_compact);
    }
  } else {
    sheet_label = ResponsiveButtonLabel(sheet_full, sheet_compact);
  }
  if (ImGui::Button(sheet_label)) {
    OpenInSheetBrowser(asset, list_meta);
  }
  if (sheet_label == sheet_compact &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
    ImGui::SetTooltip("Show in Sheet Browser");
  }
  has_prev_btn = true;

  if (bound_maps != nullptr && !bound_maps->empty()) {
    const std::string jump_full = absl::StrFormat(
        ICON_MD_MAP " Jump to Map $%02X###JumpToBoundMap", (*bound_maps)[0]);
    const std::string jump_compact = absl::StrFormat(
        ICON_MD_MAP " Map $%02X###JumpToBoundMap", (*bound_maps)[0]);
    const bool fit_full = CanFitSameLine(ButtonWidth(jump_full.c_str()));
    if (fit_full) {
      ImGui::SameLine();
    }
    const char* jump_label =
        fit_full
            ? jump_full.c_str()
            : ResponsiveButtonLabel(jump_full.c_str(), jump_compact.c_str());
    if (ImGui::Button(jump_label)) {
      JumpToOverworldMap((*bound_maps)[0]);
    }
    if (bound_maps->size() > 1) {
      const std::string more_label =
          absl::StrFormat("+%zu##MoreBoundMaps", bound_maps->size() - 1);
      SameLineIfFits(ButtonWidth(more_label.c_str()), 2.0f);
      if (ImGui::Button(more_label.c_str())) {
        ImGui::OpenPopup("##bound_maps_jump_popup");
      }
      if (ImGui::BeginPopup("##bound_maps_jump_popup")) {
        ImGui::TextDisabled("Jump to bound map:");
        for (int map_id : *bound_maps) {
          const std::string item = absl::StrFormat("Map $%02X", map_id);
          if (ImGui::MenuItem(item.c_str())) {
            JumpToOverworldMap(map_id);
          }
        }
        ImGui::EndPopup();
      }
    }
  }

  const char* copy_label = ICON_MD_CONTENT_COPY " Copy Path###CopyAssetPath";
  SameLineIfFits(ButtonWidth(copy_label));
  if (ImGui::Button(copy_label)) {
    ImGui::SetClipboardText(asset.path.string().c_str());
    action_status_ = "Path copied to clipboard";
    action_status_is_error_ = false;
  }

  if (!action_status_.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(
        action_status_is_error_ ? gui::GetErrorVec4() : gui::GetPrimaryVec4(),
        "%s", action_status_.c_str());
  }
}

void ProjectGraphicsAssetsPanel::DrawZoomBar(const char* detail_suffix) {
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  for (int i = 0; i < IM_ARRAYSIZE(kZoomModeLabels); ++i) {
    const char* label = kZoomModeLabels[i];
    const float btn_w = ImGui::CalcTextSize(label).x + pad_x;
    if (i > 0) {
      SameLineIfFits(btn_w, 3.0f);
    }
    const bool active = (static_cast<int>(zoom_mode_) == i);
    std::optional<gui::StyleColorGuard> active_guard;
    if (active) {
      active_guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    const std::string btn_id = absl::StrFormat("%s##ZoomBtn_%d", label, i);
    if (ImGui::SmallButton(btn_id.c_str())) {
      zoom_mode_ = static_cast<PreviewZoomMode>(i);
    }
  }

  if (preview_width_ > 0 && preview_height_ > 0) {
    gui::ScopedTabularFont tabular;
    const float shown_scale =
        (zoom_mode_ == PreviewZoomMode::kFit)
            ? last_effective_scale_
            : kFixedZoomScales[std::clamp(static_cast<int>(zoom_mode_), 1, 4)];
    const std::string readout =
        detail_suffix != nullptr && detail_suffix[0] != '\0'
            ? absl::StrFormat("%dx%d @ %.1fx · %s", preview_width_,
                              preview_height_, shown_scale, detail_suffix)
            : absl::StrFormat("%dx%d @ %.1fx", preview_width_, preview_height_,
                              shown_scale);
    SameLineIfFits(ImGui::CalcTextSize(readout.c_str()).x);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", readout.c_str());
  }
}

void ProjectGraphicsAssetsPanel::DrawPreviewCanvas(const char* child_id,
                                                   const char* prep_label) {
  const float em = EmSize();
  const float meta_reserve =
      ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
  const float preview_h = std::clamp(
      ImGui::GetContentRegionAvail().y - meta_reserve, em * 6.5f, em * 26.0f);

  ImGuiWindowFlags child_flags = ImGuiWindowFlags_NoScrollWithMouse;
  if (zoom_mode_ == PreviewZoomMode::kFit) {
    child_flags |= ImGuiWindowFlags_NoScrollbar;
  } else {
    child_flags |= ImGuiWindowFlags_HorizontalScrollbar;
  }

  if (ImGui::BeginChild(child_id, ImVec2(0.0f, preview_h),
                        ImGuiChildFlags_Borders, child_flags)) {
    if (preview_bitmap_.texture() != nullptr && preview_width_ > 0 &&
        preview_height_ > 0) {
      const ImVec2 avail = ImGui::GetContentRegionAvail();
      const float avail_w = std::max(1.0f, avail.x);
      const float avail_h = std::max(1.0f, avail.y);

      const ImVec2 frame_min = ImGui::GetCursorScreenPos();
      const ImVec2 frame_max(frame_min.x + avail_w, frame_min.y + avail_h);
      const AspectFittedRect fit_rect = ComputeAspectFittedRect(
          frame_min, frame_max, preview_width_, preview_height_, 0.0f);

      if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) {
          const int cur_idx = static_cast<int>(zoom_mode_);
          if (wheel > 0.0f) {
            if (zoom_mode_ == PreviewZoomMode::kFit) {
              int next_idx = 4;
              for (int z = 1; z <= 4; ++z) {
                if (kFixedZoomScales[z] > fit_rect.scale + 0.05f) {
                  next_idx = z;
                  break;
                }
              }
              zoom_mode_ = static_cast<PreviewZoomMode>(next_idx);
            } else if (cur_idx < 4) {
              zoom_mode_ = static_cast<PreviewZoomMode>(cur_idx + 1);
            }
          } else {
            if (zoom_mode_ != PreviewZoomMode::kFit) {
              if (cur_idx <= 1) {
                zoom_mode_ = PreviewZoomMode::kFit;
              } else {
                zoom_mode_ = static_cast<PreviewZoomMode>(cur_idx - 1);
              }
            }
          }
        }
      }

      const float fixed_scale =
          kFixedZoomScales[std::clamp(static_cast<int>(zoom_mode_), 0, 4)];
      const AspectFittedRect render_rect = ComputeAspectFittedRect(
          frame_min, frame_max, preview_width_, preview_height_, fixed_scale);
      last_effective_scale_ = render_rect.scale;

      const float draw_w = render_rect.max.x - render_rect.min.x;
      const float draw_h = render_rect.max.y - render_rect.min.y;
      const float box_w = (zoom_mode_ == PreviewZoomMode::kFit)
                              ? avail_w
                              : std::max(avail_w, draw_w);
      const float box_h = (zoom_mode_ == PreviewZoomMode::kFit)
                              ? avail_h
                              : std::max(avail_h, draw_h);

      ImGui::InvisibleButton("##preview_canvas_hit", ImVec2(box_w, box_h));
      if (ImGui::IsItemHovered() &&
          ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        zoom_mode_ = PreviewZoomMode::kFit;
      }
      if (zoom_mode_ != PreviewZoomMode::kFit &&
          (draw_w > avail_w || draw_h > avail_h) && ImGui::IsItemActive() &&
          ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const ImVec2 delta = ImGui::GetIO().MouseDelta;
        if (draw_w > avail_w) {
          ImGui::SetScrollX(ImGui::GetScrollX() - delta.x);
        }
        if (draw_h > avail_h) {
          ImGui::SetScrollY(ImGui::GetScrollY() - delta.y);
        }
      }

      ImDrawList* draw = ImGui::GetWindowDrawList();
      DrawCheckerboardBackdrop(draw, render_rect.min, render_rect.max, 6.0f);
      {
        gui::ScopedNearestSampling nearest_sampling(draw);
        draw->AddImage(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(
                           preview_bitmap_.texture())),
                       render_rect.min, render_rect.max, ImVec2(0, 0),
                       ImVec2(1, 1), IM_COL32_WHITE);
      }
      const ImU32 preview_border_col =
          ImGui::GetColorU32(gui::ConvertColorToImVec4(
              gui::ThemeManager::Get().GetCurrentTheme().border.WithAlpha(
                  0.65f)));
      draw->AddRect(render_rect.min, render_rect.max, preview_border_col, 0.0f,
                    1.0f);
    } else {
      ImGui::TextDisabled("%s", prep_label);
    }
  }
  ImGui::EndChild();
}

void ProjectGraphicsAssetsPanel::DrawAssetInspector(
    const zelda3::ProjectGraphicsAsset& asset) {
  const std::string norm_key = asset.path.lexically_normal().string();
  const auto badge_it = preview_map_badges_.find(norm_key);
  const std::vector<int>* bound_maps =
      (badge_it != preview_map_badges_.end() && !badge_it->second.empty())
          ? &badge_it->second
          : nullptr;
  const auto meta_it = asset_meta_.find(norm_key);
  const AssetListMeta* list_meta =
      meta_it != asset_meta_.end() ? &meta_it->second : nullptr;

  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::Text("%s %s", ICON_MD_IMAGE, asset.name.c_str());
  }
  {
    gui::ScopedTabularFont tabular;
    const std::string meta_text = absl::StrFormat(
        "(%s, %s)", zelda3::ProjectGraphicsAssetFormatLabel(asset.format),
        FormatByteSizeCompact(asset.file_size));
    SameLineIfFits(ImGui::CalcTextSize(meta_text.c_str()).x);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", meta_text.c_str());
  }
  if (bound_maps != nullptr) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetSuccessVec4(), "Bound maps: %s",
                       FormatMapBadge(*bound_maps, 0).c_str());
  }

  if (zelda3::BitsPerPixelForFormat(asset.format) > 0) {
    const gfx::SnesPalette active_pal = BuildSelectedPalette();
    DrawActionBar(asset, bound_maps, list_meta, &active_pal);
    DrawPlanarPreview(asset, active_pal);
  } else if (asset.format == zelda3::ProjectGraphicsAssetFormat::kPng) {
    DrawActionBar(asset, bound_maps, list_meta, nullptr);
    DrawPngPreview(asset);
  } else if (asset.format ==
             zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson) {
    DrawActionBar(asset, bound_maps, list_meta, nullptr);
    DrawManifestInspector(asset);
  }

  DrawAssetMetadataSection(asset, bound_maps, list_meta);
}

void ProjectGraphicsAssetsPanel::DrawPlanarPreview(
    const zelda3::ProjectGraphicsAsset& asset,
    const gfx::SnesPalette& active_pal) {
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

  const auto filename = asset.path.filename().string();
  if (filename == "gust_jar_gbc.4bpp" || filename == "gust_jar_world.4bpp") {
    auto choose = [&](int row) {
      palette_source_ = PaletteSource::kGlobalSprites;
      palette_row_offset_ = row;
      palette_index_ = std::clamp(palette_index_, 0,
                                  std::max(0, AvailablePaletteCount() - 1));
      palette_changed = true;
    };
    if (filename == "gust_jar_world.4bpp") {
      if (ImGui::SmallButton("Jar (SP4)"))
        choose(3);
      ImGui::SameLine();
    }
    if (ImGui::SmallButton("Wind / GBC (SP2)"))
      choose(1);
  }
  const int pal_count = AvailablePaletteCount();
  if (palette_source_ == PaletteSource::kCompanionPal &&
      companion_palette_.has_value()) {
    const std::string file_note =
        absl::StrFormat("(%s)", companion_pal_path_.filename().string());
    SameLineIfFits(ImGui::CalcTextSize(file_note.c_str()).x);
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextDisabled("%s", file_note.c_str());
    }
    const int max_row = MaxPaletteRowOffset();
    if (max_row > 0) {
      SameLineIfFits(LabeledControlWidth("Row", em * 5.0f));
      ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Row", 5.0f));
      if (ImGui::InputInt("Row", &palette_row_offset_)) {
        palette_row_offset_ = std::clamp(palette_row_offset_, 0, max_row);
        palette_changed = true;
      }
    }
  } else if (palette_source_ != PaletteSource::kGrayscale && pal_count > 0) {
    SameLineIfFits(LabeledControlWidth("Idx", em * 5.0f));
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Idx", 5.0f));
    if (ImGui::InputInt("Idx", &palette_index_)) {
      palette_index_ = std::clamp(palette_index_, 0, pal_count - 1);
      palette_row_offset_ =
          std::clamp(palette_row_offset_, 0, MaxPaletteRowOffset());
      palette_changed = true;
    }
    SameLineIfFits(ButtonWidth("Edit shared palette"));
    if (ImGui::SmallButton("Edit shared palette")) {
      constexpr const char* groups[] = {"", "dungeon_main", "ow_main",
                                        "global_sprites", "hud"};
      const int source = static_cast<int>(palette_source_);
      const auto graphics =
          CurrentTypedWindowContext<GraphicsEditor>("Graphics");
      if (graphics && source >= 1 && source <= 4) {
        const auto opened = graphics->OpenSharedPalette(
            groups[source], palette_index_,
            palette_row_offset_ * PaletteRowStride());
        action_status_is_error_ = !opened.ok();
        action_status_ = opened.ok() ? "Opened shared ROM palette"
                                     : std::string(opened.message());
      } else {
        action_status_is_error_ = true;
        action_status_ = "Open Graphics to edit this shared palette";
      }
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "Changes affect all art using this ROM palette. "
          "Save the project to keep palette edits.");
    const int max_row = MaxPaletteRowOffset();
    if (max_row > 0) {
      SameLineIfFits(LabeledControlWidth("Row", em * 5.0f));
      ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Row", 5.0f));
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

  // Inline swatch bar matching active bit depth.
  const size_t swatch_count = std::min<size_t>(
      active_pal.size(),
      static_cast<size_t>(1 << std::clamp(decoded_planar_.bpp, 2, 4)));
  const float swatch_px = std::max(11.0f, em * 0.85f);
  for (size_t i = 0; i < swatch_count; ++i) {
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

  // Zoom pills + tile-width + multi-page stepper.
  const std::string detail = absl::StrFormat("%dt", asset.tile_count);
  DrawZoomBar(detail.c_str());

  int cols_choice = (tiles_per_row_ == 8) ? 0 : (tiles_per_row_ == 32 ? 2 : 1);
  constexpr const char* kColLabels[] = {"8 tiles", "16 tiles", "32 tiles"};
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Width", 6.5f));
  if (ImGui::Combo("Width", &cols_choice, kColLabels,
                   IM_ARRAYSIZE(kColLabels))) {
    tiles_per_row_ = (cols_choice == 0) ? 8 : (cols_choice == 2 ? 32 : 16);
    geometry_changed = true;
  }

  const int page_count = std::max(1, (asset.tile_count + 63) / 64);
  if (page_count > 1) {
    SameLineIfFits(LabeledControlWidth("Page", em * 5.8f));
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth("Page", 5.8f));
    ImGui::InputInt("Page", &source_page_);
    source_page_ = std::clamp(source_page_, 1, page_count);
    const std::string page_total = absl::StrFormat("/%d", page_count);
    SameLineIfFits(ImGui::CalcTextSize(page_total.c_str()).x);
    ImGui::TextDisabled("%s", page_total.c_str());
  }

  if (geometry_changed) {
    RebuildPreviewBitmap(/*palette_only=*/false);
  } else if (palette_changed) {
    RebuildPreviewBitmap(/*palette_only=*/true);
  }

  if (!preview_error_.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetErrorVec4(), "%s", preview_error_.c_str());
    return;
  }

  DrawPreviewCanvas("##planar_preview_scroll", "Preparing texture preview...");
}

void ProjectGraphicsAssetsPanel::DrawPngPreview(
    const zelda3::ProjectGraphicsAsset& /*asset*/) {
  DrawZoomBar(preview_is_rgba_ ? "RGBA" : "Indexed");

  if (!preview_error_.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetErrorVec4(), "%s", preview_error_.c_str());
    return;
  }

  DrawPreviewCanvas("##png_preview_scroll", "Preparing PNG preview...");
}

void ProjectGraphicsAssetsPanel::DrawManifestInspector(
    const zelda3::ProjectGraphicsAsset& asset) {
  ImGui::TextWrapped("%s", asset.manifest_summary.c_str());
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
  const float meta_reserve =
      ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
  const float table_h = std::clamp(
      ImGui::GetContentRegionAvail().y - meta_reserve, em * 6.0f, em * 18.0f);

  if (ImGui::BeginTable("##sheet_manifest_entries", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingStretchProp,
                        ImVec2(0.0f, table_h))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Sheet", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.18f, em * 4.0f));
    ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.25f, em * 5.8f));
    ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed,
                            std::min(avail_x * 0.30f, em * 8.0f));
    ImGui::TableSetupColumn("Notes", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();

    for (size_t row = 0; row < asset.manifest_entries.size(); ++row) {
      const auto& entry = asset.manifest_entries[row];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      const std::string sid_label =
          absl::StrFormat("$%02X##sheet_row_%zu", entry.sheet_id, row);
      if (ImGui::SmallButton(sid_label.c_str())) {
        if (auto graphics =
                CurrentTypedWindowContext<GraphicsEditor>("Graphics")) {
          if (entry.sheet_id >= 0 && entry.sheet_id < 256) {
            graphics->SelectSheet(static_cast<uint16_t>(entry.sheet_id));
          }
        }
        OpenAssociationWorkspacePanel("graphics.sheet_browser_v2");
      }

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

void ProjectGraphicsAssetsPanel::DrawAssetMetadataSection(
    const zelda3::ProjectGraphicsAsset& asset,
    const std::vector<int>* bound_maps, const AssetListMeta* list_meta) {
  if (!ImGui::CollapsingHeader("Asset Metadata")) {
    return;
  }

  EnsureAssetMetadataDetailsLoaded(asset);

  const float em = EmSize();
  auto draw_readonly_field = [](const char* label, const char* widget_id,
                                const std::string& value) {
    ImGui::TextDisabled("%s", label);
    ImGui::SetNextItemWidth(-FLT_MIN);
    std::string copy = value;
    ImGui::InputText(widget_id, copy.data(), copy.size() + 1,
                     ImGuiInputTextFlags_ReadOnly);
  };

  gui::TextWrapScope wrap_scope(0.0f);
  draw_readonly_field("Relative path", "##meta_rel_path", asset.relative_path);
  draw_readonly_field("Full path", "##meta_full_path", asset.path.string());
  {
    gui::ScopedTabularFont tabular;
    ImGui::TextDisabled("Size: %zu bytes | Format: %s", asset.file_size,
                        zelda3::ProjectGraphicsAssetFormatLabel(asset.format));
    if (preview_width_ > 0 && preview_height_ > 0) {
      if (zelda3::BitsPerPixelForFormat(asset.format) > 0) {
        ImGui::TextDisabled("Geometry: %dx%d px (%d tiles, %dbpp)",
                            preview_width_, preview_height_, asset.tile_count,
                            decoded_planar_.bpp);
      } else {
        ImGui::TextDisabled("Geometry: %dx%d px (%s)", preview_width_,
                            preview_height_,
                            preview_is_rgba_ ? "RGBA" : "Indexed");
      }
    }
  }
  if (!metadata_sha256_.empty()) {
    draw_readonly_field("SHA-256", "##meta_sha256", metadata_sha256_);
    if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy SHA##CopyAssetSha")) {
      ImGui::SetClipboardText(metadata_sha256_.c_str());
      action_status_ = "SHA-256 copied to clipboard";
      action_status_is_error_ = false;
    }
  }
  if (!companion_pal_path_.empty()) {
    draw_readonly_field("Palette file", "##meta_pal_path",
                        companion_pal_path_.string());
  }
  if (list_meta != nullptr && !list_meta->custom_asset_id.empty()) {
    ImGui::TextColored(gui::GetPrimaryVec4(), "Custom Manifest ID: %s",
                       list_meta->custom_asset_id.c_str());
  }
  if (const auto meta_it =
          preview_metadata_paths_.find(asset.path.lexically_normal().string());
      meta_it != preview_metadata_paths_.end()) {
    draw_readonly_field("Preview metadata", "##meta_preview_json_path",
                        meta_it->second.string());
  }
  if (bound_maps != nullptr && !bound_maps->empty()) {
    DrawCompactIdJumpPills("AssetMetaMapPills", *bound_maps,
                           AssociationLinkKind::kMap, "Jump to Map");
  }
  if (asset.format == zelda3::ProjectGraphicsAssetFormat::kSheetManifestJson) {
    if (!asset.manifest_encoding.empty()) {
      ImGui::TextDisabled("Encoding: %s | Patches: %d",
                          asset.manifest_encoding.c_str(),
                          asset.manifest_patch_count);
    }
  }
  if (!metadata_json_excerpt_.empty()) {
    const std::string json_label =
        metadata_json_source_name_.empty()
            ? "Raw JSON"
            : absl::StrFormat("Raw JSON (%s)", metadata_json_source_name_);
    if (ImGui::TreeNode(json_label.c_str())) {
      if (ImGui::BeginChild("##meta_raw_json_box", ImVec2(0.0f, em * 7.5f),
                            ImGuiChildFlags_Borders,
                            ImGuiWindowFlags_HorizontalScrollbar)) {
        ImGui::TextUnformatted(metadata_json_excerpt_.c_str());
      }
      ImGui::EndChild();
      ImGui::TreePop();
    }
  }
}

}  // namespace yaze::editor
