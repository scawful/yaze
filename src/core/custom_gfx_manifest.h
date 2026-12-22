#ifndef YAZE_CORE_CUSTOM_GFX_MANIFEST_H_
#define YAZE_CORE_CUSTOM_GFX_MANIFEST_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "core/sheet_associations.h"

namespace yaze::project {
struct YazeProject;
}  // namespace yaze::project

namespace yaze::core {

// One 128x32 (64-tile) editable page inside a custom planar graphics binary.
struct CustomGfxPage {
  uint64_t offset = 0;
  std::string hex;
  std::string palette_key = "primary";
  std::string label;
  std::string graphics_owner;
  uint64_t editable_tiles = UINT64_MAX;
  std::optional<uint16_t> oosg_global_sheet;
};

// One tile slot in an assembled preview frame for a custom graphics asset.
// tile < 0 draws transparent; page < 0 uses the active or default page (0).
struct CustomGfxPreviewCell {
  int tile = -1;
  bool h_flip = false;
  bool v_flip = false;
  int page = -1;
};

// One 8x8 or 16x16 sprite piece placed at a pixel offset inside a pose. A
// 16x16 piece draws tile, +1, +16 and +17 and flips as a whole.
struct CustomGfxPreviewPiece {
  int tile = 0;
  int x = 0;
  int y = 0;
  int size = 8;
  bool h_flip = false;
  bool v_flip = false;
  int page = -1;
  // "primary" or a companion_pals key. Empty uses the page's own palette.
  std::string palette;
};

// One frame of an animated assembled preview pose.
struct CustomGfxPreviewFrame {
  std::vector<CustomGfxPreviewCell> tiles;
  int frame_ms = 180;
  // Overlapping pieces, frontmost first (OAM order). Shown instead of `tiles`
  // when not empty.
  std::vector<CustomGfxPreviewPiece> pieces;
};

// Optional named assembled pose sequence declared in a custom graphics asset.
struct CustomGfxPreviewPose {
  std::string name;
  int width_tiles = 2;
  int height_tiles = 2;
  std::vector<CustomGfxPreviewFrame> frames;
};

// One entry in a project's custom graphics manifest (schema v1 or v2).
struct CustomGfxAsset {
  std::string id;
  std::string label;
  std::string category;
  std::string compiled_4bpp;
  std::string editable_png;
  std::string yaze_4bpp_bin;
  std::string yaze_pal;
  std::map<std::string, std::string> companion_pals;
  std::string palette_label;
  bool editable_palette = false;
  // Keys backed by a writable runtime row in a dungeon kit (primary or a
  // companion key). Older manifests without this field retain their policy.
  std::optional<std::vector<std::string>> editable_palette_keys;
  std::string wall_kit_name;
  std::string wall_kit_palette_owner;
  int bpp = 4;
  int sheet_width = 128;
  int sheet_height = 32;
  uint64_t max_bytes = 0;
  std::string dma_budget;
  // Bitmask over palette indices 0..15; bit i set means index i is allowed.
  uint16_t allowed_index_mask = 0xFFFF;
  std::vector<CustomGfxPage> pages;
  // Optional named assembled poses (e.g. walk/idle/pose animation previews).
  std::vector<CustomGfxPreviewPose> preview_poses;
  // Optional per-asset sync command template (supports `{id}` placeholder).
  std::string sync_command;
  // Optional associative links (maps, rooms, sprites, sheets, planning).
  CustomGfxAssociations associations;
};

// Manifest describing custom planar graphics sheets rooted under code_folder.
struct CustomGfxManifest {
  static constexpr const char* kDefaultRelativePath =
      "Data/graphics/yaze_editable_manifest.json";
  static constexpr const char* kDefaultSyncCommandTemplate =
      "python3 Scripts/Generate/sync_yaze_editable_art.py --import {id} "
      "--from-yaze-4bpp";

  int schema_version = 1;
  std::string description;
  std::string manifest_path;
  std::string code_root;
  std::string default_sync_command;
  std::vector<CustomGfxAsset> assets;

  // Resolves project.graphics_sheets.custom_gfx_manifest when configured, or
  // auto-discovers <code_folder>/Data/graphics/yaze_editable_manifest.json when
  // present on disk.
  static absl::StatusOr<std::filesystem::path> ResolveManifestPath(
      const project::YazeProject& project);

  static absl::StatusOr<CustomGfxManifest> Parse(
      const std::string& json_text, const std::filesystem::path& manifest_path,
      const std::filesystem::path& code_root);

  static absl::StatusOr<CustomGfxManifest> LoadFromFile(
      const std::filesystem::path& manifest_path,
      const std::filesystem::path& code_root);

  static absl::StatusOr<CustomGfxManifest> Load(
      const project::YazeProject& project);
};

// Returns true when `id` contains only [A-Za-z0-9_-] and is non-empty.
bool IsSafeCustomGfxAssetId(std::string_view id);

// Returns true when `index` is valid for 0..15 and enabled in the mask.
bool IsCustomGfxIndexAllowed(uint16_t allowed_index_mask, int index);
bool IsCustomGfxIndexAllowed(const CustomGfxAsset& asset, int index);

// Bitmask with all valid palette indices for `bpp` (2 -> 0x0F, 3 -> 0xFF,
// 4 -> 0xFFFF).
uint16_t CustomGfxFullIndexMask(int bpp);

// Formats allowed indices up to (1 << bpp) - 1 concisely (e.g. "0, 9-15").
std::string FormatAllowedIndexSummary(uint16_t allowed_index_mask, int bpp);

// Resolves a manifest-relative path strictly inside `code_root`.
absl::StatusOr<std::filesystem::path> ResolveCustomGfxAssetPath(
    const std::filesystem::path& code_root, const std::string& relative_path);

// Resolves the `.pal` path for a specific page (`companion_pals[palette_key]`
// when non-primary, falling back to `asset.yaze_pal`).
absl::StatusOr<std::filesystem::path> ResolveCustomGfxPalettePath(
    const CustomGfxManifest& manifest, const CustomGfxAsset& asset,
    const CustomGfxPage& page);

// Reads a 32-byte little-endian SNES BGR555 palette file into 16 words.
absl::StatusOr<std::array<uint16_t, 16>> LoadBgr555PaletteFile(
    const std::filesystem::path& pal_path);

// Builds the sync command to run in `manifest.code_root` for `asset`.
absl::StatusOr<std::string> BuildCustomGfxSyncCommand(
    const CustomGfxManifest& manifest, const CustomGfxAsset& asset);

}  // namespace yaze::core

#endif  // YAZE_CORE_CUSTOM_GFX_MANIFEST_H_
