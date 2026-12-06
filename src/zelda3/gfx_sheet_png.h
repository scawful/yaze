#ifndef YAZE_ZELDA3_GFX_SHEET_PNG_H
#define YAZE_ZELDA3_GFX_SHEET_PNG_H

#include <array>
#include <cstdint>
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
    const std::vector<uint8_t>& after_3bpp, const SheetPalette& palette);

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
