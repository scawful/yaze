#ifndef YAZE_ZELDA3_GFX_SHEET_PNG_H
#define YAZE_ZELDA3_GFX_SHEET_PNG_H

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "rom/rom.h"
#include "util/indexed_png.h"
#include "zelda3/dungeon/room_default_entrance.h"

namespace yaze::zelda3 {

struct GameData;

/**
 * @file gfx_sheet_png.h
 * @brief 3bpp graphics sheets to and from indexed PNGs.
 *
 * A sheet is 128x32 pixels: 16 blocks of 16x16 in an 8x2 grid, block b at
 * pixel (b % 8 * 16, b / 8 * 16). A block holds 8x8 tiles n, n+1, n+16, n+17
 * (GfxSheetBlockTiles), so copying a 16x16 pixel region keeps SNES tile
 * order. Exported PNGs lay out their blocks the same way, eight per row.
 */

using SheetColor = std::array<uint8_t, 3>;
/// Colors for 3bpp indices 0-7. Index 0 is exported as transparent.
using SheetPalette = std::array<SheetColor, 8>;

SheetPalette GrayscaleSheetPalette();

/// Explicit LEFT half (colors 0-7) of a room's background CGRAM row. This
/// legacy palette selection does not resolve a sheet's loaded slot. Use
/// ResolveRoomSheetPalette for colors matching a room background slot.
absl::StatusOr<SheetPalette> RoomBackgroundSheetPalette(Rom& rom,
                                                        GameData& data,
                                                        int room, int row);

/// True for the sprite sheets vanilla decompresses into the high half of each
/// palette (LoadSpriteGraphics, $00:E590): spriteset values $52, $53, $5A-$5C,
/// $5E and $5F, i.e. sheets 0xC5, 0xC6, 0xCD-0xCF, 0xD1 and 0xD2. Their
/// colors 1-7 show as CGRAM columns 9-15.
bool IsHighHalfSpriteSheet(int sheet);

/// Sprite palette `row` (OAM palette 0-7, CGRAM row 8 + row) of room `room`:
/// columns 0-7, or 8-15 when `high_half` (see IsHighHalfSpriteSheet).
absl::StatusOr<SheetPalette> RoomSpriteSheetPalette(Rom& rom, GameData& data,
                                                    int room, int row,
                                                    bool high_half = false);

/// 128x96 indexed PNG comparing two 0x600-byte 3bpp sheets: the before sheet
/// (rows 0-31), the after sheet (rows 32-63), and the pixels that differ in
/// highlight color index 8 (rows 64-95).
absl::StatusOr<std::vector<uint8_t>> ExportSheetDiffPng(
    const std::vector<uint8_t>& before_3bpp,
    const std::vector<uint8_t>& after_3bpp, const SheetPalette& palette,
    int scale = 1);

/// Indexed PNG of `block_count` blocks from `first_block` of a 0x600-byte
/// SNES 3bpp sheet.
absl::StatusOr<std::vector<uint8_t>> ExportSheetBlocksPng(
    const std::vector<uint8_t>& snes_3bpp, const SheetPalette& palette,
    int first_block = 0, int block_count = 16);

struct SheetImportResult {
  std::vector<uint8_t> snes_3bpp;   // the edited sheet (0x600 bytes)
  std::vector<int> changed_blocks;  // 16x16 blocks 0-15
  std::vector<int> changed_tiles;   // 8x8 tiles 0-63
  std::vector<std::pair<int, int>> changed_ranges;  // [begin, end) in sheet
};

/**
 * @brief Places a PNG's 16x16 blocks over a sheet from `first_block`.
 *
 * PNG width and height must be multiples of 16; its blocks are read left to
 * right, top to bottom. Indexed PNGs must use indices 0-7. RGB/RGBA PNGs
 * must use exactly the colors in `palette` (alpha 0 or palette[0] is index
 * 0). Any other pixel fails the import and lists the first offenders; no
 * value is clamped.
 */
absl::StatusOr<SheetImportResult> ImportSheetBlocksPng(
    const std::vector<uint8_t>& snes_3bpp, const util::PngImage& png,
    int first_block, const SheetPalette& palette);

// ---------------------------------------------------------------------------
// Donor art remapping
// ---------------------------------------------------------------------------

/// A pixel rectangle of a PNG.
struct PngRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

/// Copies `rect` out of `png`. Indexed images keep their palette.
absl::StatusOr<util::PngImage> CropPng(const util::PngImage& png,
                                       const PngRect& rect);

struct PaletteRemapOptions {
  /// Remap tiles that merge distinct donor colors anyway: tiles that need
  /// more colors than the row holds (`over_budget`) and tiles whose nearest
  /// colors land two donor colors on one index (`collapsed`). They are still
  /// listed.
  bool merge_over_budget = false;
  /// A donor color that becomes index 0 (transparent), e.g. the donor's
  /// baked backdrop. Pixels with alpha below 128 are always index 0.
  std::optional<SheetColor> transparent_color;
};

/// One 8x8 tile of a remapped image.
struct PaletteRemapTile {
  int x = 0;  // pixel origin in the source image
  int y = 0;
  int opaque_pixels = 0;
  /// Distinct opaque donor colors, counted after rounding to SNES BGR555
  /// (the hardware cannot tell finer differences apart).
  int source_colors = 0;
  /// Distinct palette indices the tile uses after remapping.
  int used_indices = 0;
  /// Mean and maximum RGB distance (0-441) between a donor pixel and the
  /// palette color it became.
  double mean_error = 0.0;
  int max_error = 0;
  bool over_budget = false;
  /// Two or more distinct (BGR555) donor colors became one palette index,
  /// e.g. a 5-color tile whose shades share a nearest row color. Implied by
  /// `over_budget`, but also happens within budget.
  bool collapsed = false;
  /// Extra donor colors sharing an index: the sum over indices of
  /// (distinct donor colors on that index - 1).
  int merged_colors = 0;
};

struct PaletteRemapResult {
  /// Indexed image: indices 0..palette.size()-1, palette = the row colors
  /// (index 0 transparent). Empty when over-budget tiles were refused.
  util::PngImage image;
  std::vector<PaletteRemapTile> tiles;  // row-major 8x8 tiles
  std::vector<int> over_budget;         // positions in `tiles`
  std::vector<int> collapsed;  // positions in `tiles` (incl. over budget)
  int colors_available = 0;    // palette.size() - 1
  int source_colors = 0;       // distinct opaque BGR555 colors
  int opaque_pixels = 0;
  double mean_error = 0.0;
  int max_error = 0;
  /// Over-budget or collapsed tiles without merge_over_budget.
  bool refused = false;
};

/**
 * @brief Maps every pixel of a donor PNG (indexed or RGBA, any colors) to
 * the nearest color of one palette row.
 *
 * `palette` is one 3bpp (8 colors) or 4bpp (16 colors) row; index 0 is
 * transparent, so opaque pixels map to indices 1 and up by RGB distance.
 * Width and height must be multiples of 8. A tile with more distinct
 * colors than the row holds is over budget; a tile where two distinct donor
 * colors map to one index is collapsed (over budget implies collapsed).
 * Unless `merge_over_budget`, either makes the result `refused` with no
 * image, so callers list those tiles instead of silently merging colors.
 * Invalid input (sizes, indices) is an error.
 */
absl::StatusOr<PaletteRemapResult> RemapPngToPalette(
    const util::PngImage& png, const std::vector<SheetColor>& palette,
    const PaletteRemapOptions& options = {});

/**
 * @brief RGBA review image for a remap, every pixel `scale` x `scale`:
 * donor | remapped (or blank when refused) | per-pixel error (black = exact,
 * white = 64+ away). Over-budget tiles are outlined magenta and other
 * collapsed tiles orange in every panel;
 * transparent pixels show a gray checkerboard.
 */
absl::StatusOr<std::vector<uint8_t>> ExportPaletteRemapPreviewPng(
    const util::PngImage& source, const std::vector<SheetColor>& palette,
    const PaletteRemapResult& result, const PaletteRemapOptions& options,
    int scale);

// ---------------------------------------------------------------------------
// Dungeon room background sets
// ---------------------------------------------------------------------------

/// The 8 background sheets a dungeon room loads, as Room::LoadRoomGraphics
/// picks them: the main blockset from the room's default entrance (the
/// header blockset byte when there is none), with slots 3-6 replaced by the
/// room blockset (header byte) entries that are non-zero.
struct RoomBackgroundSet {
  int room = 0;
  uint8_t header_blockset = 0;  // room blockset ($0AA2)
  uint8_t main_blockset = 0;    // main blockset ($0AA1)
  std::array<uint8_t, 8> sheets{};
  std::array<bool, 8> from_room_blockset{};
};

RoomBackgroundSet ResolveRoomBackgroundSet(const GameData& data, int room,
                                           uint8_t header_blockset);

// Read-only palette context for one 3bpp background sheet as loaded through
// the room's default entrance. Inferred defaults are recorded, not treated
// as proof of the entrance used during gameplay. Slot 7's animation overlay
// is not baked into the exported source sheet.
struct RoomSheetPaletteContext {
  RoomBackgroundSet background;
  RoomMainBlocksetResolution main;
  RoomDefaultEntrance entrance;
  int slot = 0;
  int row = 0;
  int palette_offset = 0;
  std::array<uint8_t, 8> cgram_indices{};
  SheetPalette colors{};
};

absl::StatusOr<RoomSheetPaletteContext> ResolveRoomSheetPalette(
    Rom& rom, GameData& data, int room, int slot, int row);

/// All 296 rooms' background sets (header bytes read from the ROM).
std::vector<RoomBackgroundSet> ResolveAllRoomBackgroundSets(
    const Rom& rom, const GameData& data);

/// One 128x256 indexed PNG: the room's 8 background sheets stacked in slot
/// order (slot n at y = 32 * n). 2bpp slots are left blank. This legacy
/// interchange applies ONE palette to every slot, not each slot's room colors.
absl::StatusOr<std::vector<uint8_t>> ExportRoomBackgroundPng(
    const Rom& rom, const RoomBackgroundSet& set, const SheetPalette& palette);

struct RoomSheetImport {
  uint16_t sheet = 0;
  std::vector<int> slots;  // slots showing this sheet
  SheetImportResult result;
};

/// Splits a 128x256 PNG back into the room's sheets and returns the sheets
/// whose pixels changed. A sheet shown in two slots must be edited the same
/// way in both; 2bpp slots must stay unchanged.
absl::StatusOr<std::vector<RoomSheetImport>> ImportRoomBackgroundPng(
    const Rom& rom, const RoomBackgroundSet& set, const util::PngImage& png,
    const SheetPalette& palette);

struct SheetCharCopyResult {
  std::vector<uint8_t> snes_3bpp;  // 0x600-byte destination sheet after copy
  std::vector<int> copied_from_chars;
  std::vector<int> copied_to_chars;
  std::vector<int> changed_chars;   // destination 8x8 tile indices changed
  std::vector<int> changed_blocks;  // 16x16 blocks (0-15) containing changes
  std::vector<std::pair<int, int>> changed_ranges;  // [begin, end) bytes
  bool untouched_bytes_preserved = true;
};

/// Copies 8x8 3bpp characters (`from_chars` -> `to_chars`) from `src_3bpp` into
/// `dst_3bpp` with an optional 3bpp color-index remap (`index_map`, pairs of
/// `{src_index, dst_index}` in 0..7). Supports 1:1 lists or single-source
/// broadcast (`from_chars.size() == 1`) and safe intra-sheet copies. Preserves
/// every byte outside `to_chars` verbatim.
absl::StatusOr<SheetCharCopyResult> CopySheetChars(
    const std::vector<uint8_t>& src_3bpp, const std::vector<uint8_t>& dst_3bpp,
    const std::vector<int>& from_chars, const std::vector<int>& to_chars,
    const std::vector<std::pair<int, int>>& index_map = {});

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_GFX_SHEET_PNG_H
