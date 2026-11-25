#ifndef YAZE_APP_EDITOR_GRAPHICS_SHEET_IMAGE_IMPORT_H
#define YAZE_APP_EDITOR_GRAPHICS_SHEET_IMAGE_IMPORT_H

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/types/span.h"
#include "util/indexed_png.h"

namespace yaze::editor {

/**
 * @file sheet_image_import.h
 * @brief Image import for the Graphics editor that keeps the image's own
 *        palette order and pixel indices.
 *
 * The exact importer accepts two inputs from a PNG file or the clipboard:
 *  - Indexed (palette-mode) PNGs: the pixel indices and PLTE order are kept
 *    as they are.
 *  - RGB/RGBA PNGs with a palette strip: an 8-row strip under the art made
 *    of 8x8 swatches, swatch k holding color k (the strip may repeat, e.g.
 *    8 colors twice across a 128-pixel sheet). Each art pixel maps to the
 *    strip index of its exact color; fully transparent pixels map to index
 *    0. A color missing from the strip is an error, never a nearest match.
 *
 * Indexed PNGs that carry the same strip (swatch k filled with index k) have
 * it removed too. Nothing here touches the ROM or editor state.
 */

enum class ImportedImageSource {
  kIndexedPng,    // indices and PLTE order taken from the file
  kPaletteStrip,  // RGB pixels matched exactly against a palette strip
  kReduced,       // native SNES palette with transparent index zero
};

enum class SheetImageColorMode {
  kAutomatic,
  kExact,
  kReduce,
  kTargetPalette,
};

enum class SheetImageDither {
  kNone,
  kBayer4x4,
  kFloydSteinberg,
};

struct SheetImageReduceOptions {
  SheetImageDither dither = SheetImageDither::kNone;
  float dither_strength = 1.0f;  // 0.0 (off) .. 1.0 (full)
  uint8_t alpha_threshold = 128;
  int color_key_tolerance = 0;      // 0 .. 64 per-channel abs tolerance
  uint16_t excluded_slot_mask = 0;  // bit k locks/skips target slot k (1..15)
  std::optional<std::array<uint8_t, 3>> transparent_color_key;
  std::vector<uint16_t> target_palette_bgr555;
};

struct SheetPartialWriteOptions {
  int dst_x = 0;
  int dst_y = 0;
  int src_x = 0;
  int src_y = 0;
  int width = 0;   // 0 = auto-fit remaining source & destination width
  int height = 0;  // 0 = auto-fit remaining source & destination height
  int max_bpp = 3;
  bool skip_transparent = false;
  int max_tile_count = 64;
  uint16_t allowed_index_mask = 0xFFFF;
};

struct SheetPartialWriteResult {
  std::vector<uint8_t> pixels;  // 128 * 32 resulting indexed pixels
  int written_pixels = 0;
  int changed_pixels = 0;
  std::vector<int> changed_tiles;
};

struct ImportedSheetImage {
  int width = 0;
  int height = 0;  // art without strip, including any tile padding
  std::vector<uint8_t> indices;  // width * height, row-major
  // Index order. For a palette strip, the strip's colors; for an indexed PNG,
  // its PLTE (with tRNS alpha).
  std::vector<std::array<uint8_t, 4>> palette;
  ImportedImageSource source = ImportedImageSource::kIndexedPng;
  bool strip_removed = false;
  int max_index = 0;  // highest index the art uses
  size_t mapped_opaque_pixels = 0;
  size_t clipped_color_pixels = 0;
  size_t transparent_pixels = 0;
  size_t unique_target_indices_used = 0;
};

/// Converts a decoded PNG without re-quantizing it.
absl::StatusOr<ImportedSheetImage> ImportSheetImage(const util::PngImage& png);

/// Uses the exact indexed codec and, in libpng builds, handles interlaced and
/// high-depth donors. Indexed files retain their palette and raw indices.
absl::StatusOr<util::PngImage> DecodeSheetImagePng(
    const std::vector<uint8_t>& png_bytes);

/// Decodes PNG bytes (file or clipboard) and calls ImportSheetImage.
absl::StatusOr<ImportedSheetImage> ImportSheetImagePng(
    const std::vector<uint8_t>& png_bytes);

/// Automatic preserves an indexed PNG or exact strip and reduces ordinary
/// artwork to 2/3/4bpp. Explicit reduction reserves zero for alpha below 128
/// (and any transparent_color_key) and transparently pads the right and bottom
/// edges to whole 8x8 tiles.
absl::StatusOr<ImportedSheetImage> PrepareImportedSheetImage(
    const util::PngImage& png, SheetImageColorMode mode, int bpp);

absl::StatusOr<ImportedSheetImage> PrepareImportedSheetImage(
    const util::PngImage& png, SheetImageColorMode mode, int bpp,
    const SheetImageReduceOptions& options);

/// Copies a sub-rectangle or full imported sheet into a 128x32 destination
/// sheet buffer without mutating the destination palette. Validates bpp limits,
/// allowed slot bitmask, and destination tile budget without clamping indices.
absl::StatusOr<SheetPartialWriteResult> ApplyImportedSheetRegion(
    absl::Span<const uint8_t> base_sheet_pixels,
    const ImportedSheetImage& image, const SheetPartialWriteOptions& options);

/// Sets one opaque result color at SNES precision, preserving all indices.
absl::Status SetImportedSheetColor(ImportedSheetImage& image, int index,
                                   const std::array<uint8_t, 3>& rgb);

/// Reassign all matching opaque source pixels to a result index. Indexed
/// source pixels match by original index, RGB source pixels by exact RGB.
absl::Status RemapImportedSheetColor(ImportedSheetImage& image,
                                     const util::PngImage& source, int x, int y,
                                     int result_index);

/// A little-endian SNES palette row, including zero and unused slots.
absl::StatusOr<std::vector<uint8_t>> EncodeImportedSheetPalette(
    const ImportedSheetImage& image, int bpp);

/// Packs the art into SNES planar tiles (2bpp: 16 bytes, 3bpp: 24, 4bpp: 32 per
/// 8x8 tile), tiles in row-major order. The image must be a multiple of 8 on
/// both sides; indices that do not fit the depth are an error, never masked.
absl::StatusOr<std::vector<uint8_t>> EncodeImportedSheetTiles(
    const ImportedSheetImage& image, int bpp);

/// Re-encodes the art (without the strip) as an indexed PNG in index order.
absl::StatusOr<std::vector<uint8_t>> EncodeImportedSheetPng(
    const ImportedSheetImage& image);

/// "128x32 indexed PNG, 8 colors (strip removed), highest index 7".
std::string DescribeImportedSheetImage(const ImportedSheetImage& image);

/// Palette color slots that a sheet preview shows as indices 1..`count` for
/// row `row` of a palette in `group_name` (same mapping as the Graphics
/// editor's preview palette). Index 0 is transparent and has no slot.
absl::StatusOr<std::vector<int>> PreviewPaletteSlots(
    std::string_view group_name, size_t palette_size, int row, int count);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_SHEET_IMAGE_IMPORT_H
