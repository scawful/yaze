#ifndef YAZE_ZELDA3_GRAPHICS_PROJECT_GRAPHICS_ASSET_CATALOG_H_
#define YAZE_ZELDA3_GRAPHICS_PROJECT_GRAPHICS_ASSET_CATALOG_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::zelda3 {

enum class ProjectGraphicsAssetFormat {
  kRaw4bpp,
  kRaw3bpp,
  kRaw2bpp,
  kSheetManifestJson,
  kPng,
  kUnknown,
};

struct SheetManifestEntry {
  int sheet_id = -1;
  bool is_sprite_sheet = false;
  bool is_expanded_slot = false;  // >= 0xDF (beyond legacy 223 sheets)
  std::string source;
  std::string note;
};

struct ProjectGraphicsAsset {
  std::filesystem::path path;
  std::string relative_path;
  std::string name;
  ProjectGraphicsAssetFormat format = ProjectGraphicsAssetFormat::kUnknown;
  size_t file_size = 0;
  int tile_count = 0;

  // Populated for kSheetManifestJson assets.
  std::vector<int> manifest_sheet_ids;
  std::vector<SheetManifestEntry> manifest_entries;
  int manifest_patch_count = 0;
  int manifest_expanded_sheet_count = 0;
  std::string manifest_encoding;
  std::string manifest_summary;
};

struct DecodedPlanarSheet {
  int width = 0;
  int height = 0;
  int tile_count = 0;
  int bpp = 0;
  // 8-bit indexed pixel values in [0, (1 << bpp) - 1], row-major width*height.
  std::vector<uint8_t> pixels;
};

const char* ProjectGraphicsAssetFormatLabel(ProjectGraphicsAssetFormat format);
int BitsPerPixelForFormat(ProjectGraphicsAssetFormat format);

// Decodes raw SNES planar tile data (2bpp = 16 B/tile, 3bpp = 24 B/tile,
// 4bpp = 32 B/tile) into an 8-bit indexed bitmap arranged in a grid of
// `tiles_per_row` 8x8 tiles (defaults to 16 tiles = 128 px wide).
absl::StatusOr<DecodedPlanarSheet> DecodePlanarSnesGraphics(
    std::span<const uint8_t> bytes, int bpp, int tiles_per_row = 16);

// Extracts sheet slot IDs, expanded slot counts (>= 0xDF), patch counts, and a
// human-readable summary from a graphics sheet JSON manifest.
absl::Status ParseSheetManifestSummary(std::string_view json_text,
                                       ProjectGraphicsAsset* out);

// Discovers raw SNES graphics assets (.4bpp, .3bpp, .2bpp), graphics sheet
// manifests (*sheet*.json), and reference PNGs (.png) under `root`.
// Scans conventional asset subdirectories when present (Data/graphics,
// Menu/gfx, Masks/gfx, Items/gfx, Core/Generated, Graphics, Dungeons/Data,
// Assets) and falls back to scanning `root` itself up to depth 4 (bounded at
// 1024 assets).
std::vector<ProjectGraphicsAsset> DiscoverProjectGraphicsAssets(
    const std::filesystem::path& root);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_GRAPHICS_PROJECT_GRAPHICS_ASSET_CATALOG_H_
