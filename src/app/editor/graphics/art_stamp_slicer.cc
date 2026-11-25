#include "app/editor/graphics/art_stamp_slicer.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_tile.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/file_util.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

std::array<uint8_t, 64> TransformTile8(const std::array<uint8_t, 64>& tile,
                                       bool h_flip, bool v_flip) {
  std::array<uint8_t, 64> out{};
  for (int y = 0; y < 8; ++y) {
    const int sy = v_flip ? (7 - y) : y;
    for (int x = 0; x < 8; ++x) {
      const int sx = h_flip ? (7 - x) : x;
      out[static_cast<size_t>(y) * 8 + x] =
          tile[static_cast<size_t>(sy) * 8 + sx];
    }
  }
  return out;
}

bool IsTileEmpty(const std::array<uint8_t, 64>& tile) {
  return std::all_of(tile.begin(), tile.end(),
                     [](uint8_t pixel) { return pixel == 0; });
}

uint16_t RgbaToBgr555(const std::array<uint8_t, 4>& rgba) {
  return gfx::ConvertRgbToSnes(snes_color{rgba[0], rgba[1], rgba[2]}) & 0x7FFF;
}

std::vector<uint8_t> EncodePalWords(const std::vector<uint16_t>& words) {
  std::vector<uint8_t> out(words.size() * 2, 0);
  for (size_t i = 0; i < words.size(); ++i) {
    const uint16_t w = words[i] & 0x7FFF;
    out[i * 2] = static_cast<uint8_t>(w & 0xFF);
    out[i * 2 + 1] = static_cast<uint8_t>((w >> 8) & 0xFF);
  }
  return out;
}

absl::Status EnsureParentDirectory(const fs::path& file_path) {
  const auto parent = file_path.parent_path();
  if (parent.empty()) {
    return absl::OkStatus();
  }
  std::error_code ec;
  fs::create_directories(parent, ec);
  if (ec) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Failed to create directory %s: %s", parent.string(), ec.message()));
  }
  return absl::OkStatus();
}

absl::Status WriteTextFile(const fs::path& path, const std::string& content) {
  std::vector<uint8_t> bytes(content.begin(), content.end());
  return util::WriteBinaryFile(path.string(), bytes);
}

bool IsSafeIdentifier(const std::string& value) {
  return !value.empty() && value.find('\0') == std::string::npos &&
         value.find('/') == std::string::npos &&
         value.find('\\') == std::string::npos && value != "." && value != "..";
}

}  // namespace

absl::StatusOr<ArtStampSliceResult> SliceImportedSheet(
    const ImportedSheetImage& image, const ArtStampSliceOptions& options) {
  if (options.bpp < 2 || options.bpp > 4) {
    return absl::InvalidArgumentError("Choose 2, 3, or 4 bits per pixel");
  }
  if (image.width < 8 || image.height < 8 || image.width % 8 != 0 ||
      image.height % 8 != 0) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Image dimensions %dx%d must be nonzero multiples of 8",
                        image.width, image.height));
  }
  if (image.indices.size() != static_cast<size_t>(image.width) * image.height) {
    return absl::InvalidArgumentError(
        "Image pixel count does not match declared dimensions");
  }

  ArtStampSliceResult result;
  result.tile_width = image.width / 8;
  result.tile_height = image.height / 8;
  result.bpp = options.bpp;
  result.total_tile_count = result.tile_width * result.tile_height;
  result.max_tile_budget = options.max_tile_budget;
  result.palette = image.palette;
  result.placements.reserve(static_cast<size_t>(result.total_tile_count));

  struct Variant {
    bool h_flip;
    bool v_flip;
  };
  std::vector<Variant> variants = {{false, false}};
  if (options.allow_h_flip)
    variants.push_back({true, false});
  if (options.allow_v_flip)
    variants.push_back({false, true});
  if (options.allow_hv_flip)
    variants.push_back({true, true});

  for (int ty = 0; ty < result.tile_height; ++ty) {
    for (int tx = 0; tx < result.tile_width; ++tx) {
      std::array<uint8_t, 64> tile{};
      for (int py = 0; py < 8; ++py) {
        const size_t src_row =
            static_cast<size_t>(ty * 8 + py) * image.width + tx * 8;
        std::copy_n(image.indices.data() + src_row, 8,
                    tile.data() + static_cast<size_t>(py) * 8);
      }

      if (options.skip_empty_tiles && IsTileEmpty(tile)) {
        ++result.empty_tile_count;
        result.placements.push_back(SlicedTilePlacement{
            .tile_x = tx,
            .tile_y = ty,
            .unique_tile_index = -1,
            .h_flip = false,
            .v_flip = false,
            .is_empty = true,
        });
        continue;
      }

      int matched_idx = -1;
      bool matched_h = false;
      bool matched_v = false;
      for (const auto& variant : variants) {
        for (size_t idx = 0; idx < result.unique_tiles.size(); ++idx) {
          const auto candidate = TransformTile8(result.unique_tiles[idx],
                                                variant.h_flip, variant.v_flip);
          if (candidate == tile) {
            matched_idx = static_cast<int>(idx);
            matched_h = variant.h_flip;
            matched_v = variant.v_flip;
            break;
          }
        }
        if (matched_idx >= 0) {
          break;
        }
      }

      if (matched_idx < 0) {
        matched_idx = static_cast<int>(result.unique_tiles.size());
        result.unique_tiles.push_back(tile);
      } else {
        ++result.duplicates_eliminated;
      }

      result.placements.push_back(SlicedTilePlacement{
          .tile_x = tx,
          .tile_y = ty,
          .unique_tile_index = matched_idx,
          .h_flip = matched_h,
          .v_flip = matched_v,
          .is_empty = false,
      });
    }
  }

  result.unique_tile_count = static_cast<int>(result.unique_tiles.size());
  result.exceeds_budget = options.max_tile_budget > 0 &&
                          result.unique_tile_count > options.max_tile_budget;
  return result;
}

absl::StatusOr<std::vector<uint8_t>> EncodeSlicedTileSheet(
    const ArtStampSliceResult& slice, int bpp) {
  if (bpp < 2 || bpp > 4) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported tile depth %dbpp", bpp));
  }
  const uint8_t limit = static_cast<uint8_t>(1 << bpp);
  std::vector<uint8_t> out;
  out.reserve(slice.unique_tiles.size() * static_cast<size_t>(bpp) * 8);
  for (size_t tile_idx = 0; tile_idx < slice.unique_tiles.size(); ++tile_idx) {
    const auto& tile_pixels = slice.unique_tiles[tile_idx];
    snes_tile8 tile{};
    for (size_t i = 0; i < 64; ++i) {
      if (tile_pixels[i] >= limit) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Tile %zu uses palette index %u which exceeds %dbpp (0-%u)",
            tile_idx, tile_pixels[i], bpp, limit - 1));
      }
      tile.data[i] = tile_pixels[i];
    }
    const auto packed = gfx::PackBppTile(tile, bpp);
    out.insert(out.end(), packed.begin(), packed.end());
  }
  return out;
}

absl::StatusOr<OverworldPackExportResult> ExportOverworldProjectPack(
    const ImportedSheetImage& image, const std::filesystem::path& output_dir,
    const ArtStampSliceOptions& options) {
  if (output_dir.empty()) {
    return absl::InvalidArgumentError("Output directory path is required");
  }
  if (!IsSafeIdentifier(options.resource_id)) {
    return absl::InvalidArgumentError("Invalid Overworld resource_id");
  }
  if (!IsSafeIdentifier(options.logical_palette_name)) {
    return absl::InvalidArgumentError("Invalid Overworld logical_palette_name");
  }
  if (image.max_index >= 16) {
    return absl::InvalidArgumentError(
        "Overworld V2 packs support at most 4bpp (indices 0-15)");
  }

  ArtStampSliceOptions slice_opts = options;
  slice_opts.skip_empty_tiles = true;
  slice_opts.bpp = 4;
  ASSIGN_OR_RETURN(auto slice, SliceImportedSheet(image, slice_opts));
  if (slice.unique_tiles.empty()) {
    return absl::InvalidArgumentError(
        "Image contains only transparent pixels; nothing to export");
  }
  if (options.max_tile_budget > 0 &&
      slice.unique_tile_count > options.max_tile_budget) {
    return absl::ResourceExhaustedError(
        absl::StrFormat("Unique tile count (%d) exceeds budget (%d)",
                        slice.unique_tile_count, options.max_tile_budget));
  }
  if (slice.unique_tiles.size() * 32 > 0x8000) {
    return absl::ResourceExhaustedError(
        "Overworld V2 sheet resource exceeds 32 KiB limit (1024 tiles)");
  }

  const int tile16_w = (slice.tile_width + 1) / 2;
  const int tile16_h = (slice.tile_height + 1) / 2;
  if (tile16_w <= 0 || tile16_w > 256 || tile16_h <= 0 || tile16_h > 256) {
    return absl::InvalidArgumentError(
        "Formation Tile16 grid dimensions exceed 1..256");
  }

  // Overworld ProjectGraphicsImport V2 treats both index 0 and index 8 as
  // transparent slots (BGR555_words[0] == null, [8] == null). If any opaque
  // pixels use index 8, remap index 8 to an unused opaque slot in 1..7, 9..15.
  std::array<bool, 16> used{};
  for (const auto& tile : slice.unique_tiles) {
    for (uint8_t px : tile) {
      if (px < 16) {
        used[px] = true;
      }
    }
  }
  std::array<uint8_t, 16> remap{};
  for (int i = 0; i < 16; ++i) {
    remap[i] = static_cast<uint8_t>(i);
  }
  auto effective_palette = image.palette;
  if (effective_palette.size() < 16) {
    effective_palette.resize(16, {0, 0, 0, 255});
  }
  if (used[8]) {
    int free_slot = -1;
    for (int cand = 1; cand < 16; ++cand) {
      if (cand != 8 && !used[cand]) {
        free_slot = cand;
        break;
      }
    }
    if (free_slot < 0) {
      return absl::InvalidArgumentError(
          "Overworld V2 packs reserve palette indices 0 and 8 as transparent "
          "(maximum 14 opaque colors)");
    }
    remap[8] = static_cast<uint8_t>(free_slot);
    used[free_slot] = true;
    used[8] = false;
    effective_palette[free_slot] = effective_palette[8];
    for (auto& tile : slice.unique_tiles) {
      for (uint8_t& px : tile) {
        px = remap[px & 0x0F];
      }
    }
  }

  ASSIGN_OR_RETURN(const auto sheet_bytes, EncodeSlicedTileSheet(slice, 4));
  const std::string sheet_sha256 = core::ComputeSourceArtifactSha256(
      std::string_view(reinterpret_cast<const char*>(sheet_bytes.data()),
                       sheet_bytes.size()));

  std::vector<uint16_t> pal_words(16, 0);
  nlohmann::json bgr_json = nlohmann::json::array();
  for (int i = 0; i < 16; ++i) {
    if (i == 0 || i == 8) {
      bgr_json.push_back(nullptr);
      pal_words[i] = 0;
    } else if (used[i] || static_cast<size_t>(i) < image.palette.size()) {
      const uint16_t word = RgbaToBgr555(effective_palette[i]);
      pal_words[i] = word;
      bgr_json.push_back(word);
    } else {
      bgr_json.push_back(nullptr);
      pal_words[i] = 0;
    }
  }
  const auto pal_bytes = EncodePalWords(pal_words);

  nlohmann::json catalog;
  catalog["schema_version"] = 2;
  catalog["resources"] = nlohmann::json::object();
  catalog["resources"][options.resource_id] = {
      {"format", "snes4bpp"},
      {"byte_count", sheet_bytes.size()},
      {"path", "sheet.bin"},
      {"sha256", sheet_sha256},
  };
  catalog["profiles"] = nlohmann::json::object();
  catalog["bindings"] = nlohmann::json::array();

  nlohmann::json cells = nlohmann::json::array();
  for (int y16 = 0; y16 < tile16_h; ++y16) {
    for (int x16 = 0; x16 < tile16_w; ++x16) {
      nlohmann::json quadrants = nlohmann::json::array();
      static constexpr int kQuadDx[4] = {0, 1, 0, 1};
      static constexpr int kQuadDy[4] = {0, 0, 1, 1};
      for (int q = 0; q < 4; ++q) {
        const int tx = x16 * 2 + kQuadDx[q];
        const int ty = y16 * 2 + kQuadDy[q];
        if (tx >= slice.tile_width || ty >= slice.tile_height) {
          quadrants.push_back({{"transparent", true}});
          continue;
        }
        const auto& placement =
            slice.placements[static_cast<size_t>(ty) * slice.tile_width + tx];
        if (placement.is_empty || placement.unique_tile_index < 0) {
          quadrants.push_back({{"transparent", true}});
        } else {
          quadrants.push_back({
              {"logical_palette", options.logical_palette_name},
              {"logical_character", placement.unique_tile_index},
              {"hflip", placement.h_flip},
              {"vflip", placement.v_flip},
              {"priority", false},
          });
        }
      }
      cells.push_back({
          {"x", x16},
          {"y", y16},
          {"quadrants", std::move(quadrants)},
      });
    }
  }

  nlohmann::json formation;
  formation["catalog"] = "catalog.json";
  formation["tile16_grid_size"] = {tile16_w, tile16_h};
  formation["source_dimensions"] = {tile16_w * 16, tile16_h * 16};
  formation["resources"] = nlohmann::json::array({
      {
          {"logical_palette", options.logical_palette_name},
          {"resource_id", options.resource_id},
          {"characters", slice.unique_tile_count},
          {"bytes", sheet_bytes.size()},
      },
  });
  formation["palette_groups"] = nlohmann::json::array({
      {
          {"logical_palette", options.logical_palette_name},
          {"BGR555_words", std::move(bgr_json)},
      },
  });
  formation["tile16_cells"] = std::move(cells);

  std::error_code ec;
  fs::create_directories(output_dir, ec);
  if (ec) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Failed to create output directory %s: %s",
                        output_dir.string(), ec.message()));
  }

  OverworldPackExportResult out;
  out.output_dir = output_dir;
  out.sheet_bin_path = output_dir / "sheet.bin";
  out.palette_pal_path = output_dir / "sheet.pal";
  out.catalog_json_path = output_dir / "catalog.json";
  out.formation_json_path = output_dir / "formation.json";
  out.sheet_sha256 = sheet_sha256;
  out.unique_tile_count = slice.unique_tile_count;
  out.tile16_width = tile16_w;
  out.tile16_height = tile16_h;
  out.sheet_bytes = sheet_bytes.size();

  RETURN_IF_ERROR(
      util::WriteBinaryFile(out.sheet_bin_path.string(), sheet_bytes));
  RETURN_IF_ERROR(
      util::WriteBinaryFile(out.palette_pal_path.string(), pal_bytes));
  RETURN_IF_ERROR(WriteTextFile(out.catalog_json_path, catalog.dump(2)));
  RETURN_IF_ERROR(WriteTextFile(out.formation_json_path, formation.dump(2)));
  return out;
}

absl::StatusOr<DungeonCustomObjectExportResult> ExportDungeonCustomObject(
    const ImportedSheetImage& image,
    const std::filesystem::path& object_bin_path,
    const std::filesystem::path& sheet_bin_path,
    const ArtStampSliceOptions& options) {
  if (object_bin_path.empty() || sheet_bin_path.empty()) {
    return absl::InvalidArgumentError(
        "Both object .bin and sheet .bin output paths are required");
  }
  if (options.palette_row < 0 || options.palette_row > 7) {
    return absl::InvalidArgumentError(
        "Dungeon palette row must be in range 0..7");
  }
  if (options.base_tile_id < 0 || options.base_tile_id >= 1024) {
    return absl::InvalidArgumentError(
        "Dungeon base Tile8 ID must be in range 0..1023");
  }

  ASSIGN_OR_RETURN(const auto slice, SliceImportedSheet(image, options));
  if (slice.unique_tiles.empty()) {
    return absl::InvalidArgumentError(
        "Image contains only transparent pixels; nothing to export");
  }
  if (options.max_tile_budget > 0 &&
      slice.unique_tile_count > options.max_tile_budget) {
    return absl::ResourceExhaustedError(
        absl::StrFormat("Unique tile count (%d) exceeds budget (%d)",
                        slice.unique_tile_count, options.max_tile_budget));
  }
  if (options.base_tile_id + slice.unique_tile_count > 1024) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Base Tile8 ID %d + %d unique tiles exceeds 10-bit limit (1024)",
        options.base_tile_id, slice.unique_tile_count));
  }

  zelda3::CustomObject obj;
  obj.id = 0x6E;
  for (const auto& placement : slice.placements) {
    if (placement.is_empty || placement.unique_tile_index < 0) {
      continue;
    }
    const uint16_t tid = static_cast<uint16_t>(
        (options.base_tile_id + placement.unique_tile_index) & 0x03FF);
    const uint16_t tile_data = static_cast<uint16_t>(
        (placement.v_flip ? 0x8000 : 0) | (placement.h_flip ? 0x4000 : 0) |
        ((options.palette_row & 0x07) << 10) | tid);
    obj.tiles.push_back(zelda3::CustomObject::TileMapEntry{
        .rel_x = placement.tile_x,
        .rel_y = placement.tile_y,
        .tile_data = tile_data,
    });
  }
  if (obj.tiles.empty()) {
    return absl::InvalidArgumentError(
        "No non-empty Tile8 entries produced for CustomObject 0x6E");
  }

  ASSIGN_OR_RETURN(const auto object_bytes,
                   zelda3::EncodeCustomObjectBinary(obj));
  ASSIGN_OR_RETURN(const auto sheet_bytes,
                   EncodeSlicedTileSheet(slice, options.bpp));

  const size_t pal_slots = size_t{1} << options.bpp;
  std::vector<uint16_t> pal_words(pal_slots, 0);
  for (size_t i = 1; i < pal_slots && i < slice.palette.size(); ++i) {
    pal_words[i] = RgbaToBgr555(slice.palette[i]);
  }
  const auto pal_bytes = EncodePalWords(pal_words);

  fs::path palette_path = sheet_bin_path;
  palette_path.replace_extension(".pal");

  RETURN_IF_ERROR(EnsureParentDirectory(object_bin_path));
  RETURN_IF_ERROR(EnsureParentDirectory(sheet_bin_path));
  RETURN_IF_ERROR(
      util::WriteBinaryFile(object_bin_path.string(), object_bytes));
  RETURN_IF_ERROR(util::WriteBinaryFile(sheet_bin_path.string(), sheet_bytes));
  RETURN_IF_ERROR(util::WriteBinaryFile(palette_path.string(), pal_bytes));

  return DungeonCustomObjectExportResult{
      .object_bin_path = object_bin_path,
      .sheet_bin_path = sheet_bin_path,
      .palette_pal_path = palette_path,
      .unique_tile_count = slice.unique_tile_count,
      .tile_entry_count = static_cast<int>(obj.tiles.size()),
      .object_bytes = object_bytes.size(),
      .sheet_bytes = sheet_bytes.size(),
  };
}

}  // namespace yaze::editor
