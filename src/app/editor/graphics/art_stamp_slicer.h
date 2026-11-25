#ifndef YAZE_APP_EDITOR_GRAPHICS_ART_STAMP_SLICER_H_
#define YAZE_APP_EDITOR_GRAPHICS_ART_STAMP_SLICER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/graphics/sheet_image_import.h"

namespace yaze::editor {

struct ArtStampSliceOptions {
  bool allow_h_flip = true;
  bool allow_v_flip = true;
  bool allow_hv_flip = true;
  bool skip_empty_tiles = true;
  int max_tile_budget = 64;  // Default 1 SNES 64-tile sheet.
  int bpp = 4;               // Target planar depth (2, 3, or 4).
  // Overworld ProjectGraphicsImport V2 pack metadata:
  std::string resource_id = "custom_stamp";
  std::string logical_palette_name = "pal0";
  // Dungeon CustomObject (0x6E) metadata:
  int base_tile_id = 0;  // 0..1023
  int palette_row = 0;   // 0..7
};

struct SlicedTilePlacement {
  int tile_x = 0;
  int tile_y = 0;
  int unique_tile_index = -1;  // -1 when is_empty
  bool h_flip = false;
  bool v_flip = false;
  bool is_empty = false;
};

struct ArtStampSliceResult {
  int tile_width = 0;
  int tile_height = 0;
  int bpp = 4;
  int total_tile_count = 0;
  int empty_tile_count = 0;
  int unique_tile_count = 0;
  int duplicates_eliminated = 0;
  int max_tile_budget = 64;
  bool exceeds_budget = false;
  std::vector<std::array<uint8_t, 64>> unique_tiles;
  // Row-major grid of tile_width * tile_height placements.
  std::vector<SlicedTilePlacement> placements;
  std::vector<std::array<uint8_t, 4>> palette;
};

struct OverworldPackExportResult {
  std::filesystem::path output_dir;
  std::filesystem::path catalog_json_path;
  std::filesystem::path formation_json_path;
  std::filesystem::path sheet_bin_path;
  std::filesystem::path palette_pal_path;
  std::string sheet_sha256;
  int unique_tile_count = 0;
  int tile16_width = 0;
  int tile16_height = 0;
  size_t sheet_bytes = 0;
};

struct DungeonCustomObjectExportResult {
  std::filesystem::path object_bin_path;
  std::filesystem::path sheet_bin_path;
  std::filesystem::path palette_pal_path;
  int unique_tile_count = 0;
  int tile_entry_count = 0;
  size_t object_bytes = 0;
  size_t sheet_bytes = 0;
};

// Slices an imported indexed image into 8x8 tiles and deduplicates across
// enabled H/V/HV flip transforms.
absl::StatusOr<ArtStampSliceResult> SliceImportedSheet(
    const ImportedSheetImage& image, const ArtStampSliceOptions& options);

// Encodes deduplicated Tile8s into contiguous row-major SNES planar bytes.
absl::StatusOr<std::vector<uint8_t>> EncodeSlicedTileSheet(
    const ArtStampSliceResult& slice, int bpp);

// Exports a ProjectGraphicsImport V2 pack (catalog.json, formation.json,
// sheet.bin, sheet.pal) that round-trips through LoadProjectGraphicsImport.
absl::StatusOr<OverworldPackExportResult> ExportOverworldProjectPack(
    const ImportedSheetImage& image, const std::filesystem::path& output_dir,
    const ArtStampSliceOptions& options);

// Exports a Dungeon Custom Object (0x6E) tilemap .bin encoded with
// zelda3::EncodeCustomObjectBinary alongside planar Tile8 sheet bytes and .pal.
absl::StatusOr<DungeonCustomObjectExportResult> ExportDungeonCustomObject(
    const ImportedSheetImage& image,
    const std::filesystem::path& object_bin_path,
    const std::filesystem::path& sheet_bin_path,
    const ArtStampSliceOptions& options);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_ART_STAMP_SLICER_H_
