#ifndef YAZE_APP_EDITOR_GRAPHICS_PROJECT_GRAPHICS_ASSETS_PANEL_H_
#define YAZE_APP_EDITOR_GRAPHICS_PROJECT_GRAPHICS_ASSETS_PANEL_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "app/editor/system/workspace/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/core/icons.h"
#include "core/custom_gfx_manifest.h"
#include "zelda3/graphics/project_graphics_asset_catalog.h"

namespace yaze::project {
struct YazeProject;
}  // namespace yaze::project

namespace yaze::editor {

// Generic browser & live previewer for project-local SNES graphics assets
// (.4bpp, .3bpp, .2bpp, reference .pngs, and *sheet*.json manifests including
// expanded sheet slots >= $DF). Self-registers in the Graphics category.
class ProjectGraphicsAssetsPanel : public WindowContent {
 public:
  ProjectGraphicsAssetsPanel() = default;

  std::string GetId() const override { return "graphics.project_assets"; }
  std::string GetDisplayName() const override {
    return "Project Graphics Assets";
  }
  std::string GetIcon() const override { return ICON_MD_COLLECTIONS; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  WindowScope GetScope() const override { return WindowScope::kGlobal; }
  int GetPriority() const override { return 42; }
  float GetPreferredWidth() const override { return 440.0f; }

  void Draw(bool* p_open) override;

  bool HasActiveFilters() const {
    return search_buf_[0] != '\0' || format_filter_ != 0;
  }
  void ClearFilters() {
    search_buf_[0] = '\0';
    format_filter_ = 0;
    item_sources_only_ = false;
  }

  // Resolves a companion .pal file (<stem>_yaze_palette.pal, <stem>.pal, or
  // matching CustomGfxManifest yaze_pal) for a raw planar asset path.
  static std::optional<std::filesystem::path> DiscoverCompanionPalettePath(
      const std::filesystem::path& asset_path,
      const project::YazeProject* project = nullptr,
      const core::CustomGfxManifest* manifest = nullptr);

 private:
  enum class AssetScope {
    kAllProject = 0,
    kPreviewTransfers = 1,
    kCodeFolder = 2,
    kCustomFolder = 3,
  };

  enum class PaletteSource {
    kGrayscale = 0,
    kDungeonMain = 1,
    kOverworldMain = 2,
    kGlobalSprites = 3,
    kHud = 4,
    kCompanionPal = 5,
  };

  enum class PreviewZoomMode {
    kFit = 0,
    k1x = 1,
    k2x = 2,
    k3x = 3,
    k4x = 4,
  };

  struct AssetListMeta {
    bool has_palette = false;
    std::array<uint16_t, 4> swatch_bgr555{};
    int swatch_count = 0;
    std::string palette_hint;
    std::string custom_asset_id;
  };

  void SyncProjectRoot();
  void EnsureCustomManifestLoaded(const project::YazeProject* project);
  void RefreshPreviewAssets(const project::YazeProject* project);
  void RefreshAssetListMetadata(const project::YazeProject* project);
  void RescanForScope();
  void RescanDirectory(const std::filesystem::path& root);
  void SelectAsset(int index);
  void RebuildPreviewBitmap(bool palette_only);
  void EnsureAssetMetadataDetailsLoaded(
      const zelda3::ProjectGraphicsAsset& asset);
  gfx::SnesPalette BuildSelectedPalette() const;
  int AvailablePaletteCount() const;
  int MaxPaletteRowOffset() const;
  int PaletteRowStride() const;

  std::vector<int> BuildVisibleAssetIndices() const;
  void HandleAssetListKeyboardNav(const std::vector<int>& visible_indices,
                                  bool allow_nav);

  void DrawHeaderControls(int filtered_count);
  void DrawAssetList(const std::vector<int>& visible_indices);
  void DrawAssetInspector(const zelda3::ProjectGraphicsAsset& asset);
  void DrawActionBar(const zelda3::ProjectGraphicsAsset& asset,
                     const std::vector<int>* bound_maps,
                     const AssetListMeta* list_meta,
                     const gfx::SnesPalette* active_pal);
  void DrawZoomBar(const char* detail_suffix = nullptr);
  void DrawPreviewCanvas(const char* child_id, const char* prep_label);
  void DrawPlanarPreview(const zelda3::ProjectGraphicsAsset& asset,
                         const gfx::SnesPalette& active_pal);
  void DrawPngPreview(const zelda3::ProjectGraphicsAsset& asset);
  void DrawManifestInspector(const zelda3::ProjectGraphicsAsset& asset);
  void DrawAssetMetadataSection(const zelda3::ProjectGraphicsAsset& asset,
                                const std::vector<int>* bound_maps,
                                const AssetListMeta* list_meta);

  void OpenInSheetBrowser(const zelda3::ProjectGraphicsAsset& asset,
                          const AssetListMeta* list_meta);
  void JumpToOverworldMap(int map_id);

  bool initial_scan_done_ = false;
  AssetScope asset_scope_ = AssetScope::kAllProject;
  std::string bound_project_root_;
  std::string bound_project_key_;
  std::array<char, 512> root_path_buf_{};
  std::array<char, 128> search_buf_{};
  int format_filter_ = 0;  // 0 All, 1 4bpp, 2 3bpp, 3 2bpp, 4 Manifest, 5 PNG
  bool item_sources_only_ = false;

  std::vector<zelda3::ProjectGraphicsAsset> preview_assets_;
  std::map<std::string, std::vector<int>> preview_map_badges_;
  std::map<std::string, std::filesystem::path> preview_metadata_paths_;
  std::map<std::string, AssetListMeta> asset_meta_;
  std::vector<zelda3::ProjectGraphicsAsset> assets_;
  int selected_index_ = -1;
  bool scroll_to_selected_ = false;

  // Cached decoded preview for the selected asset.
  zelda3::DecodedPlanarSheet decoded_planar_;
  gfx::Bitmap preview_bitmap_;
  int preview_width_ = 0;
  int preview_height_ = 0;
  bool preview_is_rgba_ = false;
  std::string preview_error_;
  std::string action_status_;
  bool action_status_is_error_ = false;
  int source_page_ = 1;
  uint64_t last_source_revision_ = 0;

  // Preview display controls.
  PaletteSource palette_source_ = PaletteSource::kGrayscale;
  int palette_index_ = 0;
  int palette_row_offset_ = 0;
  int tiles_per_row_ = 16;
  PreviewZoomMode zoom_mode_ = PreviewZoomMode::kFit;
  float last_effective_scale_ = 1.0f;
  std::filesystem::path companion_pal_path_;
  std::optional<gfx::SnesPalette> companion_palette_;
  std::optional<core::CustomGfxManifest> custom_manifest_cache_;
  std::string custom_manifest_key_;

  // Lazy Asset Metadata cache for the selected asset.
  std::filesystem::path metadata_cache_path_;
  std::string metadata_sha256_;
  std::string metadata_json_excerpt_;
  std::string metadata_json_source_name_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_PROJECT_GRAPHICS_ASSETS_PANEL_H_
