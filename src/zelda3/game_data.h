#ifndef YAZE_ZELDA3_GAME_DATA_H
#define YAZE_ZELDA3_GAME_DATA_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/span.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/graphics_sheet_constants.h"
#include "app/gfx/types/snes_palette.h"
#include "core/gfx_sheet_source.h"
#include "rom/rom.h"
#include "rom/rom_diagnostics.h"
#include "zelda.h"
#include "zelda3/dungeon/pit_damage_table.h"
#include "zelda3/dungeon/room_default_entrance.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze {
namespace zelda3 {

// ============================================================================
// Graphics Constants
// ============================================================================

// Storage capacity excludes the $FF sentinel; each loaded layout sets the count.
// Oracle's bank $23 table (Core/gfx_sheet_table.asm) has kMaxGfxSheets
// physical rows; the last is the $FF sentinel.
constexpr uint32_t kNumGfxSheets = gfx::kGraphicsSheetCapacity;
constexpr uint32_t kLegacyNumGfxSheets = gfx::kLegacyGraphicsSheetCount;
constexpr uint32_t kMaxGfxSheets = 256;
constexpr uint32_t kNumLinkSheets = 14;

// Blockset/Group counts
constexpr uint32_t kNumMainBlocksets = 37;
constexpr uint32_t kNumRoomBlocksets = 82;
constexpr uint32_t kNumSpritesets = 144;
constexpr uint32_t kNumPalettesets = 72;

// ROM pointer locations
constexpr uint32_t kEntranceGfxGroup = 0x5D97;
// Note: kGfxGroupsPointer defined in zelda3/dungeon/dungeon_rom_addresses.h
constexpr uint32_t kMaxGraphics = 0x0C3FFF;

// Dungeon palette lookup tables
// Room headers store a "palette set ID" (0-71), NOT a direct palette index!
// Two-level lookup: paletteset_ids[room.palette][0] gives a byte offset into
// kDungeonPalettePointerTable. The word there, divided by 180, is the palette.
constexpr uint32_t kPalettesetIdsAddress = 0x75460;
constexpr uint32_t kDungeonPalettePointerTable = 0xDEC4B;
constexpr int kDungeonPaletteBytes = 180;

// Link graphics location ($10:8000)
constexpr uint32_t kLinkGfxOffset = 0x80000;
constexpr uint16_t kLinkGfxLength = 0x800;

// Font graphics location
constexpr uint32_t kFontSpriteLocation = 0x70000;

/// The three parallel sheet pointer arrays (bank, high, low bytes) as PC
/// offsets, and how many rows they hold.
struct GfxSheetPointerTable {
  uint32_t bank_pc = 0;
  uint32_t high_pc = 0;
  uint32_t low_pc = 0;
  uint32_t count = kLegacyNumGfxSheets;
  // Built ROM: the reader hook proves the game reads the bank $23 arrays.
  bool oracle_expanded = false;
  // Unbuilt project ROM: valid bank $23 arrays without the hook. Vanilla
  // rows still drive the writer; relocations must update both arrays.
  bool expanded_from_rom_data = false;
};

/// Oracle's Decompress_background_arbitrary reader site ($00:E78F). With the
/// expanded table it holds a JSL to GfxSheet_GetPtr_BgCA.
constexpr uint32_t kOracleSheetReaderSnes = 0x00E78F;

/// Oracle's bank $23 sheet pointer arrays (Core/gfx_sheet_table.asm).
constexpr uint32_t kOracleSheetBankArraySnes = 0x23FD00;
constexpr uint32_t kOracleSheetHighArraySnes = 0x23FE00;
constexpr uint32_t kOracleSheetLowArraySnes = 0x23FF00;

// Sheet sizes
constexpr uint32_t kUncompressedSheetSize = 0x0800;  // 2048 bytes

// Tile16 pointer location
constexpr uint32_t kTile16Ptr = 0x78000;

// Version constants map
static const std::map<zelda3_version, zelda3_version_pointers>
    kVersionConstantsMap = {
        {zelda3_version::US, zelda3_us_pointers},
        {zelda3_version::JP, zelda3_jp_pointers},
        {zelda3_version::SD, {}},
        {zelda3_version::RANDO, {}},
};

// Sheet pixels live in `sheet_store` (inherited, with the legacy
// `graphics_buffer` alias); see graphics_sheet_store.h.
// About 1.7 MiB: larger than the 1 MiB default Windows thread stack, so
// tools must heap-allocate it instead of declaring a local.
struct GameData : GraphicsSheetStoreHolder {
  // Constructors
  GameData() = default;
  explicit GameData(Rom* rom) : rom_(rom) {}

  // ROM reference (non-owning)
  Rom* rom() const { return rom_; }
  void set_rom(Rom* rom) { rom_ = rom; }

  // Version info
  zelda3_version version = zelda3_version::US;
  std::string title;

  // The same explicit layout used at load. It remains strict against current
  // ROM bytes; retaining it does not admit dirty reloads or expanded writes.
  std::optional<ResolvedGfxSheetLayout> gfx_sheet_layout;
  std::optional<core::GfxSheetSource> gfx_sheet_source;
  std::optional<gfx::palette_group_internal::OverworldPaletteLayout>
      overworld_palette_layout;

  // Graphics Resources (`graphics_buffer` and `sheet_store` are inherited)
  std::array<std::vector<uint8_t>, kNumGfxSheets>
      raw_gfx_sheets;                                  // 8BPP indexed
  std::array<gfx::Bitmap, kNumGfxSheets> gfx_bitmaps;  // Renderable bitmaps
  std::array<gfx::Bitmap, kNumLinkSheets> link_graphics;
  gfx::Bitmap font_graphics;

  // Game Data Structures
  gfx::PaletteGroupMap palette_groups;

  std::array<std::array<uint8_t, 8>, kNumMainBlocksets> main_blockset_ids{};
  std::array<std::array<uint8_t, 4>, kNumRoomBlocksets> room_blockset_ids{};
  std::array<std::array<uint8_t, 4>, kNumSpritesets> spriteset_ids{};
  // Last loaded or committed assignment bytes, independent of Undo history.
  std::optional<decltype(spriteset_ids)> saved_spriteset_ids;
  bool project_direct_c9_row = false;
  // Zero is a valid assignment. Do not infer readiness from table contents.
  bool gfx_groups_loaded = false;
  uint32_t gfx_main_group_address = 0;

  // Palette set lookup table (72 entries × 4 bytes each)
  // Entry format: [bg_palette_offset, aux1, aux2, aux3]
  // NOTE: paletteset_ids[n][0] is a BYTE OFFSET into kDungeonPalettePointerTable,
  // NOT a direct palette index! See room.cc for correct lookup algorithm.
  std::array<std::array<uint8_t, 4>, kNumPalettesets> paletteset_ids{};

  // The sheet pointer table LoadGraphics read; count is the number of sheets
  // in graphics_buffer after a full load.
  GfxSheetPointerTable gfx_sheet_table;

  // Expanded bank $23 rows with no address (0 or $FFFFFF) and no bound source
  // row. They count as native sheets but load blank, so a map that uses one
  // needs a warning.
  std::set<uint16_t> unclaimed_gfx_sheets;
  bool IsUnclaimedGraphicsSheet(size_t sheet) const {
    return sheet <= UINT16_MAX &&
           unclaimed_gfx_sheets.contains(static_cast<uint16_t>(sheet));
  }

  // Present when the loaded ROM contains a valid 32-byte per-world $DF..$FE
  // sheet window header at $0F:FED0 (PC 0x07FED0).
  std::optional<GfxSheetWindowLayout> gfx_sheet_window;
  // Window world an overworld map / dungeon room reads: the version 2
  // world-select block when present, else the default by map index / kDungeon.
  // Without a ROM header (authoring ROMs), the bound source spec's
  // window_worlds assignments apply; a ROM header always wins.
  std::optional<GfxSheetWindowWorld> OverworldMapWindowWorld(int map_id) const {
    if (!gfx_sheet_window.has_value() && gfx_sheet_source.has_value()) {
      const auto& maps = gfx_sheet_source->window_map_worlds();
      if (const auto it = maps.find(map_id); it != maps.end())
        return static_cast<GfxSheetWindowWorld>(it->second);
    }
    return WindowWorldForOverworldMap(gfx_sheet_window, map_id);
  }
  GfxSheetWindowWorld RoomWindowWorld(int room_id) const {
    if (!gfx_sheet_window.has_value() && gfx_sheet_source.has_value()) {
      const auto& rooms = gfx_sheet_source->window_room_worlds();
      if (const auto it = rooms.find(room_id); it != rooms.end())
        return static_cast<GfxSheetWindowWorld>(it->second);
    }
    return WindowWorldForRoom(gfx_sheet_window, room_id);
  }
  std::array<std::vector<uint8_t>, kGfxSheetWindowMaxWorlds>
      window_graphics_buffers;
  std::array<std::array<bool, kGfxSheetWindowDefaultCount>,
             kGfxSheetWindowMaxWorlds>
      window_unclaimed_sheets{};
  std::array<std::array<uint64_t, kGfxSheetWindowDefaultCount>,
             kGfxSheetWindowMaxWorlds>
      window_sheet_revisions{};

  // Per-world view of window rows when the ROM has no window header but the
  // bound source scopes rows by world. The game keeps the base-table pointer
  // for world w unless a world-w entry claims the row, so a row claimed only
  // by other worlds (e.g. $F7/$F8 Loomi in worlds [2,3] vs Windmill in world 1,
  // or $FA/$FB in other worlds vs sea maps) must not leak across worlds.
  std::array<std::map<uint16_t, std::vector<uint8_t>>, kGfxSheetWindowMaxWorlds>
      source_world_sheet_pixels;
  // Legacy alias populated alongside source_world_sheet_pixels[kSpecialWorld]
  // for existing callers/tests.
  std::map<uint16_t, std::vector<uint8_t>> special_world_sheet_pixels;

  bool HasSourceWorldSheetForWorld(uint16_t sheet,
                                   GfxSheetWindowWorld world) const {
    const size_t w = static_cast<size_t>(world);
    if (w < source_world_sheet_pixels.size() &&
        source_world_sheet_pixels[w].contains(sheet)) {
      return true;
    }
    return world == GfxSheetWindowWorld::kSpecialWorld &&
           special_world_sheet_pixels.contains(sheet);
  }

  bool IsUnclaimedGraphicsSheetForWorld(
      size_t sheet, std::optional<GfxSheetWindowWorld> world) const {
    if (world.has_value() && gfx_sheet_window.has_value() && sheet <= 0xFFFFu &&
        gfx_sheet_window->ContainsSheet(static_cast<uint16_t>(sheet))) {
      const size_t slot = sheet - gfx_sheet_window->window_base;
      const size_t w = static_cast<size_t>(*world);
      if (w < window_unclaimed_sheets.size() &&
          slot < window_unclaimed_sheets[w].size()) {
        return window_unclaimed_sheets[w][slot];
      }
    }
    return IsUnclaimedGraphicsSheet(sheet);
  }

  absl::Span<const uint8_t> GraphicsSheetPixels(
      uint16_t sheet,
      std::optional<GfxSheetWindowWorld> world = std::nullopt) const {
    if (world.has_value() && gfx_sheet_window.has_value() &&
        gfx_sheet_window->ContainsSheet(sheet)) {
      const size_t w = static_cast<size_t>(*world);
      const size_t slot = sheet - gfx_sheet_window->window_base;
      const size_t offset = slot * 0x1000u;
      if (w < window_graphics_buffers.size() &&
          offset + 0x1000u <= window_graphics_buffers[w].size()) {
        return absl::MakeConstSpan(window_graphics_buffers[w].data() + offset,
                                   0x1000u);
      }
    }
    if (world.has_value() && !gfx_sheet_window.has_value()) {
      const size_t w = static_cast<size_t>(*world);
      if (w < source_world_sheet_pixels.size()) {
        const auto it = source_world_sheet_pixels[w].find(sheet);
        if (it != source_world_sheet_pixels[w].end() &&
            it->second.size() == 0x1000u) {
          return absl::MakeConstSpan(it->second.data(), 0x1000u);
        }
      }
      if (*world == GfxSheetWindowWorld::kSpecialWorld) {
        const auto it = special_world_sheet_pixels.find(sheet);
        if (it != special_world_sheet_pixels.end() &&
            it->second.size() == 0x1000u) {
          return absl::MakeConstSpan(it->second.data(), 0x1000u);
        }
      }
    }
    const size_t offset = static_cast<size_t>(sheet) * 0x1000u;
    if (offset + 0x1000u <= graphics_buffer.size()) {
      return absl::MakeConstSpan(graphics_buffer.data() + offset, 0x1000u);
    }
    return {};
  }

  uint64_t GraphicsSheetRevision(
      uint16_t sheet,
      std::optional<GfxSheetWindowWorld> world = std::nullopt) const {
    if (world.has_value() && gfx_sheet_window.has_value() &&
        gfx_sheet_window->ContainsSheet(sheet)) {
      const size_t w = static_cast<size_t>(*world);
      const size_t slot = sheet - gfx_sheet_window->window_base;
      if (w < window_sheet_revisions.size() &&
          slot < window_sheet_revisions[w].size()) {
        return window_sheet_revisions[w][slot];
      }
    }
    return sheet_store.Revision(sheet);
  }

  void SetWindowSheetPixels(GfxSheetWindowWorld world, uint16_t sheet,
                            absl::Span<const uint8_t> pixels) {
    if (!gfx_sheet_window.has_value() ||
        !gfx_sheet_window->ContainsSheet(sheet) || pixels.size() != 0x1000u) {
      return;
    }
    const size_t w = static_cast<size_t>(world);
    const size_t slot = sheet - gfx_sheet_window->window_base;
    if (w >= window_graphics_buffers.size() ||
        slot >= kGfxSheetWindowDefaultCount) {
      return;
    }
    if (window_graphics_buffers[w].size() <
        gfx_sheet_window->window_count * 0x1000u) {
      window_graphics_buffers[w].resize(
          gfx_sheet_window->window_count * 0x1000u, 0);
    }
    std::copy_n(pixels.begin(), 0x1000u,
                window_graphics_buffers[w].begin() + slot * 0x1000u);
    window_unclaimed_sheets[w][slot] = false;
    ++window_sheet_revisions[w][slot];
  }

  // Diagnostics
  GraphicsLoadDiagnostics diagnostics;

  // Global RoomsWithPitDamage membership table (bank $07).
  PitDamageTable pit_damage_table;

  // Per-room default entrance and the main graphics set it selects; see
  // room_default_entrance.h. Empty until LoadGameData runs.
  std::vector<RoomDefaultEntrance> room_default_entrances;

  // A row decoded from the ROM's pointer table or declared by the bound
  // source. Buffer extent alone never makes a sheet available.
  bool HasGraphicsSheet(size_t sheet) const {
    const size_t native = gfx_sheet_layout
                              ? gfx_sheet_layout->usable_sheet_count
                              : gfx_sheet_table.count;
    return (sheet < native ||
            (gfx_sheet_source && gfx_sheet_source->sheets().contains(
                                     static_cast<uint16_t>(sheet)))) &&
           (sheet + 1) * 0x1000 <= graphics_buffer.size();
  }

  bool HasGraphicsSheetForWorld(
      size_t sheet, std::optional<GfxSheetWindowWorld> world) const {
    if (world.has_value() && gfx_sheet_window.has_value() && sheet <= 0xFFFFu &&
        gfx_sheet_window->ContainsSheet(static_cast<uint16_t>(sheet))) {
      const size_t w = static_cast<size_t>(*world);
      const size_t slot = sheet - gfx_sheet_window->window_base;
      return w < window_graphics_buffers.size() &&
             (slot + 1) * 0x1000u <= window_graphics_buffers[w].size();
    }
    return HasGraphicsSheet(sheet);
  }

  void Clear() {
    gfx_groups_loaded = false;
    saved_spriteset_ids.reset();
    project_direct_c9_row = false;
    gfx_main_group_address = 0;
    gfx_sheet_table = GfxSheetPointerTable();
    unclaimed_gfx_sheets.clear();
    gfx_sheet_window.reset();
    for (auto& buf : window_graphics_buffers) {
      buf.clear();
    }
    window_unclaimed_sheets = {};
    window_sheet_revisions = {};
    for (auto& world_map : source_world_sheet_pixels) {
      world_map.clear();
    }
    special_world_sheet_pixels.clear();
    room_default_entrances.clear();
    sheet_store.Clear();
    for (auto& sheet : raw_gfx_sheets)
      sheet.clear();
    for (auto& bitmap : gfx_bitmaps)
      bitmap = gfx::Bitmap();
    gfx_sheet_layout.reset();
    gfx_sheet_source.reset();
    overworld_palette_layout.reset();
    palette_groups.clear();
    pit_damage_table = PitDamageTable();
  }

 private:
  Rom* rom_ = nullptr;
};

struct LoadOptions {
  std::optional<gfx::palette_group_internal::OverworldPaletteLayout>
      overworld_palette_layout;
  std::optional<core::GfxSheetSource> gfx_sheet_source;
  // Supplied by the canonical project resolver before any live state is cleared.
  std::optional<ResolvedGfxSheetLayout> gfx_sheet_layout;
  bool load_graphics = true;
  bool load_palettes = true;
  bool load_gfx_groups = true;
  bool expand_rom = true;
  bool populate_metadata = true;
  bool project_direct_c9_row = false;
};

/**
 * @brief Loads all Zelda3-specific game data from a generic ROM.
 * @param rom The source ROM
 * @param data The destination GameData structure
 * @param options Loading configuration
 */
absl::Status LoadGameData(Rom& rom, GameData& data,
                          const LoadOptions& options = {});

/**
 * @brief Saves modified game data back to the ROM.
 * @param rom The target ROM
 * @param data The source GameData
 */
absl::Status SaveGameData(Rom& rom, GameData& data);

// Shared native background-palette owner. Preparation is side-effect free;
// the existing native commit applies the complete validated batch. Staging
// never clears model dirty flags; the outer save transaction owns publication.
absl::StatusOr<rom::NativeOverworldPaletteEdits>
PrepareNativeOverworldPaletteSave(const Rom& rom, const GameData& data,
                                  bool save_groups, bool save_colors);
absl::Status SaveNativeOverworldPalettes(Rom& rom, const GameData& data,
                                         bool save_groups, bool save_colors);

// Individual loaders (internal use or fine-grained control)
absl::Status LoadMetadata(const Rom& rom, GameData& data);
absl::Status LoadPalettes(const Rom& rom, GameData& data);
absl::Status LoadGfxGroups(Rom& rom, GameData& data);
absl::Status LoadGraphics(Rom& rom, GameData& data);
/// Which gfx group tables in `data` differ from the bytes in `rom`.
struct GfxGroupDiff {
  bool main_blocksets = false;
  bool room_blocksets = false;
  bool spritesets = false;
  bool palettesets = false;
  int changed_bytes = 0;

  bool any() const { return changed_bytes > 0; }
};

/// Compares GameData's main blockset, room blockset, spriteset and
/// paletteset tables with the ROM. Fails when the ROM version has no table
/// addresses or a table lies outside the ROM.
absl::StatusOr<GfxGroupDiff> DiffGfxGroups(const Rom& rom,
                                           const GameData& data);

/// Writes the gfx group bytes that differ from the ROM, then reads the
/// tables back and fails with DataLoss if any byte still differs.
absl::Status SaveGfxGroups(Rom& rom, const GameData& data);

struct SpriteBuildAssignments;
// An unreferenced row has no map or room to identify the intended graphics
// window. A staging command can supply one for that row only.
struct UnusedSpritesetWorld {
  int row;
  GfxSheetWindowWorld world;
};
// Within an enclosing ROM transaction, admit only known sprite-table edits.
// The regular group saver still checks every other table afterwards.
absl::Status WriteNativeSpritesetChanges(
    Rom& rom, GameData& data, const SpriteBuildAssignments& source,
    std::optional<UnusedSpritesetWorld> unused_row = std::nullopt);
bool IsUsableSpriteSheet(const GameData& data, int sheet,
                         GfxSheetWindowWorld world);

/**
 * @brief Loads Link's graphics sheets from ROM.
 * @param rom The source ROM
 * @return Array of 14 Link graphics bitmaps, or error status
 */
absl::StatusOr<std::array<gfx::Bitmap, kNumLinkSheets>> LoadLinkGraphics(
    const Rom& rom);

/**
 * @brief Loads 2BPP graphics sheets from ROM.
 * @param rom The source ROM
 * @return Vector of 8BPP converted graphics data, or error status
 */
absl::StatusOr<std::vector<uint8_t>> Load2BppGraphics(const Rom& rom);

/**
 * @brief Loads font graphics from ROM.
 * @param rom The source ROM
 * @return Font graphics bitmap, or error status
 */
absl::StatusOr<gfx::Bitmap> LoadFontGraphics(const Rom& rom);

/**
 * @brief Not implemented; always returns UnimplementedError.
 *
 * Write edited sheets with WriteGfxSheet (zelda3/gfx_sheet_storage.h).
 */
absl::Status SaveAllGraphicsData(
    Rom& rom, const std::array<gfx::Bitmap, kNumGfxSheets>& sheets);

/**
 * @brief Gets the graphics address for a sheet index.
 * @param data ROM data pointer
 * @param addr Sheet index
 * @param ptr1 Bank byte pointer table offset
 * @param ptr2 High byte pointer table offset
 * @param ptr3 Low byte pointer table offset
 * @param rom_size ROM size for bounds checking
 * @return PC offset for the graphics data
 */
uint32_t GetGraphicsAddress(const uint8_t* data, uint8_t addr, uint32_t ptr1,
                            uint32_t ptr2, uint32_t ptr3, size_t rom_size);

/**
 * @brief Finds the sheet pointer table the game reads.
 *
 * When the reader at kOracleSheetReaderSnes is a JSL to Oracle's
 * GfxSheet_GetPtr_BgCA helper, returns the bank $23 arrays it loads from
 * (kMaxGfxSheets physical rows, kNumGfxSheets usable, oracle_expanded).
 *
 * Without the hook (an unbuilt project ROM), returns the bank $23 arrays
 * with expanded_from_rom_data when they are valid: rows $00-$DE equal the
 * vanilla arrays, and every row $DF-$FE is empty ($000000 or $FFFFFF) or a
 * LoROM pointer inside the ROM; undecodable $DF-$FE streams are skipped per
 * row rather than discarding the table. Row $FF is the sentinel and is not
 * checked. Otherwise returns the given vanilla arrays with
 * kLegacyNumGfxSheets rows.
 */
GfxSheetPointerTable ResolveGfxSheetPointerTable(const Rom& rom, uint32_t ptr1,
                                                 uint32_t ptr2, uint32_t ptr3);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_GAME_DATA_H
