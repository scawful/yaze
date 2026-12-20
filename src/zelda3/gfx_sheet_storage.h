#ifndef YAZE_ZELDA3_GFX_SHEET_STORAGE_H
#define YAZE_ZELDA3_GFX_SHEET_STORAGE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "rom/rom.h"

namespace yaze::zelda3 {

/**
 * @file gfx_sheet_storage.h
 * @brief Locates graphics sheets in the ROM and writes edited sheets back.
 *
 * Sheet N is addressed by three byte tables (bank, high, low) at PC 0x4F80,
 * 0x505F and 0x513E. Sheets 115-126 are raw 3bpp (0x600 bytes). Sheets
 * 113-114 and 218-222 are LC-LZ2 compressed 2bpp. Every other sheet is LC-LZ2
 * compressed 3bpp that must decode to exactly 0x600 bytes: the game
 * decompresses sprite sheets to $7F:4000 and $7F:4600, so a longer stream
 * overwrites the neighbouring sheet in WRAM.
 */

constexpr size_t kGfxSheetCount = 223;
constexpr size_t kGfxSheet3bppBytes = 0x600;
constexpr size_t kGfxSheet2bppBytes = 0x800;

enum class GfxSheetStorageKind {
  kCompressed3bpp,
  kRaw3bpp,
  kCompressed2bpp,
};

GfxSheetStorageKind GetGfxSheetStorageKind(uint16_t sheet_id);
const char* GfxSheetStorageKindName(GfxSheetStorageKind kind);

/// PC offsets of the bank, high and low byte pointer tables.
struct GfxSheetPointerTables {
  uint32_t bank = 0x4F80;
  uint32_t high = 0x505F;
  uint32_t low = 0x513E;
  size_t usable_rows = kGfxSheetCount;
  size_t physical_rows = kGfxSheetCount;
};

/// A reader layout resolved for one ROM identity. Physical rows include the
/// expanded table's $FF sentinel; usable sheets never include that sentinel.
/// This contract does not authorize writes through the relocated tables.
struct ResolvedGfxSheetLayout {
  GfxSheetPointerTables tables;
  uint16_t physical_table_rows = 223;
  uint16_t usable_sheet_count = 223;
  uint16_t default_sheet_id = 255;
  std::string rom_sha1;
  bool explicit_layout = false;
  // Declared origin, supplied by the project adapter. The reader validates
  // these fields' shape, not the source file's contents or writer authority.
  std::string rom_role;
  std::string source_path;
  std::string source_sha1;

  bool write_authorized() const { return false; }
};

/// Validate legacy (223/223) or expanded (256/255) table dimensions, complete
/// disjoint PC spans and the loaded ROM identity. Explicit layouts require an
/// exact ROM SHA1 and declared source provenance; expanded layouts must be
/// explicit. Source contents are not verified here. No writer admission is made.
absl::Status ValidateResolvedGfxSheetLayout(
    const Rom& rom, const ResolvedGfxSheetLayout& layout);

/// True when LoadGameData would read this ROM with the Japanese pointer
/// tables (header byte $7FD9 == 0). The default GfxSheetPointerTables are the
/// US ones, so callers that use them must refuse such a ROM.
bool UsesJapaneseGfxSheetTables(const Rom& rom);

/// Half-open PC range [begin, end).
struct GfxSheetPcRange {
  uint32_t begin = 0;
  uint32_t end = 0;
};

/// Where one sheet's bytes live and how many bytes they occupy.
struct GfxSheetExtent {
  uint16_t sheet_id = 0;
  GfxSheetStorageKind kind = GfxSheetStorageKind::kCompressed3bpp;
  uint32_t pc = 0;
  // Bytes the sheet occupies at pc (compressed size including the 0xFF
  // terminator, or 0x600 for raw sheets).
  size_t stored_size = 0;
  // Bytes the sheet expands to.
  size_t decoded_size = 0;
};

/// Resolves a sheet's pointer. Does not read the sheet data.
absl::StatusOr<uint32_t> ReadGfxSheetPc(
    const Rom& rom, uint16_t sheet_id,
    const GfxSheetPointerTables& tables = {});

/// Resolves a sheet's pointer and measures its stored and decoded size.
/// Fails when a compressed stream does not decode.
absl::StatusOr<GfxSheetExtent> ReadGfxSheetExtent(
    const Rom& rom, uint16_t sheet_id,
    const GfxSheetPointerTables& tables = {});

/// Returns the sheet's decoded bytes (SNES planar data).
absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetData(
    const Rom& rom, uint16_t sheet_id,
    const GfxSheetPointerTables& tables = {});

/// Reader-only counterparts using an explicit resolved layout. Each call
/// validates its layout and ROM identity and refuses $FF or an unusable ID.
absl::StatusOr<uint32_t> ReadGfxSheetPcResolved(
    const Rom& rom, uint16_t sheet_id, const ResolvedGfxSheetLayout& layout);
absl::StatusOr<GfxSheetExtent> ReadGfxSheetExtentResolved(
    const Rom& rom, uint16_t sheet_id, const ResolvedGfxSheetLayout& layout);
absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetDataResolved(
    const Rom& rom, uint16_t sheet_id, const ResolvedGfxSheetLayout& layout);

/// 16x16 blocks per sheet: 8 columns x 2 rows over the 128x32 sheet.
constexpr int kGfxSheetBlockCount = 16;

/// The four 8x8 tile indices of 16x16 block `block` (row-major, 0-15): top
/// left, top right, bottom left, bottom right. A sheet row holds 16 tiles.
std::array<int, 4> GfxSheetBlockTiles(int block);

/// True when all four 8x8 tiles of the block are zero in `data` (SNES planar
/// sheet bytes, 8 * bpp bytes per tile). Blocks past the data are not empty.
bool IsGfxSheetBlockEmpty(const std::vector<uint8_t>& data, int block,
                          int bpp = 3);

/// Rules a sheet write must follow.
struct GfxSheetWritePolicy {
  // Free space a sheet may move to when its new stream no longer fits.
  // Bytes in these ranges that no sheet pointer references are free.
  // Empty means relocation is refused.
  std::vector<GfxSheetPcRange> allocation_regions;
  // Sheets that must never be written.
  std::set<uint16_t> reserved_sheets;
  // Per-world sheets in the $DF..$FE window that must never be written,
  // indexed by window world 0..4 (kGfxSheetWindowMaxWorlds).
  std::array<std::set<uint16_t>, 5> world_reserved_sheets;
  // When true, world_reserved_sheets governs $DF..$FE world writes instead of
  // reserved_sheets alone (reserved_sheets still protects global slots).
  bool has_world_reserved_sheets = false;
  // 16x16 blocks (0-15) per sheet whose pixels must not change.
  std::map<uint16_t, std::vector<uint16_t>> reserved_blocks;
  // Returns an error when [begin, end) must not be written (for example a
  // hack-manifest protected region). Unset means no extra check.
  std::function<absl::Status(uint32_t begin, uint32_t end)> check_write;
  // Called only to synchronize a proven mirror of a relocated legacy pointer.
  // Defaults to check_write when unset.
  std::function<absl::Status(uint32_t pc)> check_mirror_byte;
};

enum class GfxSheetPlacement { kInPlace, kRelocated };

struct GfxSheetWriteResult {
  uint16_t sheet_id = 0;
  GfxSheetPlacement placement = GfxSheetPlacement::kInPlace;
  uint32_t old_pc = 0;
  uint32_t new_pc = 0;
  // 0 when the old stream could not be measured.
  size_t old_stored_size = 0;
  size_t new_stored_size = 0;
};

/**
 * @brief Writes one edited 3bpp sheet to the ROM buffer.
 *
 * @param snes_3bpp exactly 0x600 bytes of SNES planar sheet data.
 *
 * Raw sheets are written in place. Compressed sheets are encoded with
 * little-endian LZ addresses, verified by decoding the encoded bytes, then
 * written in place when they fit the old stream and no other sheet shares
 * those bytes. Otherwise they move to the first free fit in
 * policy.allocation_regions and all three pointer bytes are updated (keeping
 * the sheet's FastROM/SlowROM bank form). The written sheet is read back and
 * compared; on any failure after the first byte is written, every touched
 * byte is restored. 2bpp sheets and reserved sheets are refused. Writing
 * pixels identical to the stored sheet changes nothing.
 */
absl::StatusOr<GfxSheetWriteResult> WriteGfxSheet(
    Rom& rom, uint16_t sheet_id, const std::vector<uint8_t>& snes_3bpp,
    const GfxSheetWritePolicy& policy,
    const GfxSheetPointerTables& tables = {});

/// Bytes that store an edited 3bpp sheet in its current ROM location.
struct GfxSheetInPlaceWrite {
  uint16_t sheet_id = 0;
  uint32_t pc = 0;
  // Empty when the pixels already match the stored sheet.
  std::vector<uint8_t> bytes;
  size_t old_stored_size = 0;
};

/**
 * @brief Plans an in-place sheet write without touching the ROM.
 *
 * Applies the same checks as WriteGfxSheet, but never relocates: an edit
 * whose stream would grow, or whose bytes another sheet shares, is refused.
 * Callers apply `bytes` at `pc` through their own commit path (for example
 * Rom::CommitNativeNonOverworldImage on native layouts).
 */
absl::StatusOr<GfxSheetInPlaceWrite> PlanGfxSheetInPlaceWrite(
    const Rom& rom, uint16_t sheet_id, const std::vector<uint8_t>& snes_3bpp,
    const GfxSheetWritePolicy& policy,
    const GfxSheetPointerTables& tables = {});

// ---------------------------------------------------------------------------
// Per-world $DF..$FE sheet window layout (header at $0F:FED0, PC 0x07FED0)
// ---------------------------------------------------------------------------

inline constexpr uint32_t kGfxSheetWindowHeaderPc = 0x07FED0;
inline constexpr uint32_t kGfxSheetWindowHeaderSnes = 0x0FFED0;
inline constexpr size_t kGfxSheetWindowHeaderSize = 32;
inline constexpr uint16_t kGfxSheetWindowVersion = 1;
inline constexpr uint16_t kGfxSheetWindowDefaultBase = 0xDF;
inline constexpr uint16_t kGfxSheetWindowDefaultCount = 0x20;
inline constexpr uint8_t kGfxSheetWindowDefaultWorldCount = 4;
inline constexpr uint16_t kGfxSheetWindowDefaultPlaneStride = 0x0080;

// Version 2 adds a fifth window world (an independent sheet set, used by the
// Oracle Minish world) and a world-select block that says which window world
// each overworld map and dungeon room reads. The block pointer lives in the
// header's +0x1C field (reserved, zero, in version 1).
//
// World-select block (kGfxSheetWindowWorldSelectSize bytes):
//   +0x00 (1B): overworld map count, always 0xC0
//   +0x01 (1B): room override count, 0..kGfxSheetWindowRoomOverrideCapacity
//   +0x02 (0xC0 B): window world per overworld map $00..$BF
//   +0xC2 (capacity * 3 B): room overrides {u16 room id LE, u8 world}, sorted
//         by room id; unused entries are 0xFF. Rooms without an override read
//         the dungeon world.
inline constexpr uint16_t kGfxSheetWindowVersion2 = 2;
inline constexpr uint8_t kGfxSheetWindowV2WorldCount = 5;
inline constexpr uint16_t kGfxSheetWindowV2PlaneStride = 0x00A0;
inline constexpr size_t kGfxSheetWindowMaxWorlds = 5;
static_assert(
    std::tuple_size_v<decltype(GfxSheetWritePolicy::world_reserved_sheets)> ==
        kGfxSheetWindowMaxWorlds,
    "world_reserved_sheets must cover every window world");
inline constexpr size_t kGfxSheetWindowOverworldMapCount = 0xC0;
inline constexpr size_t kGfxSheetWindowRoomOverrideCapacity = 32;
inline constexpr size_t kGfxSheetWindowWorldSelectSize =
    2 + kGfxSheetWindowOverworldMapCount +
    kGfxSheetWindowRoomOverrideCapacity * 3;

enum class GfxSheetWindowWorld : uint8_t {
  kLightWorld = 0,
  kDarkWorld = 1,
  kSpecialWorld = 2,
  kDungeon = 3,
  // Version 2 only: an independent window shared by the overworld maps and
  // rooms the world-select block assigns to it.
  kMinish = 4,
};

std::string_view GfxSheetWindowWorldName(GfxSheetWindowWorld world);
absl::StatusOr<GfxSheetWindowWorld> ParseGfxSheetWindowWorld(
    absl::string_view text);

// Maps overworld area index ($00..$3F LW, $40..$7F DW, $80..$BF Special) to
// its default per-world window selector; indices >= $C0 fall back to the
// global table. Version 2 ROMs may assign another world: use the overloads
// below that take the ROM's layout.
std::optional<GfxSheetWindowWorld> WindowWorldForOverworldMap(int map_id);

struct GfxSheetWindowLayout;

// Window world an overworld map reads on a ROM with `window` (version 2
// world-select block), else the default for its map index.
std::optional<GfxSheetWindowWorld> WindowWorldForOverworldMap(
    const std::optional<GfxSheetWindowLayout>& window, int map_id);
// Window world a dungeon room reads: its version 2 override, else kDungeon.
GfxSheetWindowWorld WindowWorldForRoom(
    const std::optional<GfxSheetWindowLayout>& window, int room_id);

struct GfxSheetWindowRoomWorld {
  uint16_t room_id = 0;
  GfxSheetWindowWorld world = GfxSheetWindowWorld::kDungeon;
};

// Native Module $1C pages. The two compressed map streams can alias ordinary
// pages. These addresses describe reads only, never a writable allocation.
inline constexpr int kMinishFirstArea = 0xC0;
inline constexpr int kMinishAreaCount = 16;
inline constexpr uint32_t kMinishDirectoryPc = 0x2EFF80;  // $5D:FF80
struct MinishArea {
  uint32_t map32_high_snes;
  uint32_t map32_low_snes;
  uint8_t size;
  uint8_t parent;
  bool dark;
  std::array<uint8_t, 8> sheets;
  uint8_t main_palette;
  uint8_t palette_set;
  uint8_t animated;
  uint8_t area_gfx;
  uint8_t entry_gfx;
  uint8_t sprite_gfx;
  uint8_t sprite_palette;
};

struct GfxSheetWindowLayout {
  uint16_t version = 0;
  uint8_t window_base = kGfxSheetWindowDefaultBase;
  uint8_t window_count = kGfxSheetWindowDefaultCount;
  uint8_t world_count = kGfxSheetWindowDefaultWorldCount;
  uint8_t flags = 0;
  uint16_t plane_stride = kGfxSheetWindowDefaultPlaneStride;
  uint32_t reserved = 0;

  uint32_t window_tables_snes = 0;
  uint32_t window_tables_pc = 0;
  uint32_t window_tables_size = 0;

  uint32_t global_bank_snes = 0;
  uint32_t global_high_snes = 0;
  uint32_t global_low_snes = 0;
  GfxSheetPointerTables global_tables;

  // Version 2 world-select block (empty/zero in version 1).
  uint32_t world_select_snes = 0;
  uint32_t world_select_pc = 0;
  std::array<uint8_t, kGfxSheetWindowOverworldMapCount> overworld_worlds{};
  std::vector<GfxSheetWindowRoomWorld> room_worlds;
  // OOSM v1 is separate from OOSG's fixed 192 writable map selectors.
  std::vector<MinishArea> minish_areas;

  const MinishArea* FindMinishArea(int map_id) const {
    if (map_id < kMinishFirstArea ||
        static_cast<size_t>(map_id - kMinishFirstArea) >= minish_areas.size()) {
      return nullptr;
    }
    return &minish_areas[map_id - kMinishFirstArea];
  }

  bool HasWorldSelect() const { return version >= kGfxSheetWindowVersion2; }

  bool ContainsSheet(uint16_t sheet_id) const {
    return sheet_id >= window_base &&
           sheet_id < static_cast<uint16_t>(window_base) + window_count;
  }

  size_t PlaneIndex(GfxSheetWindowWorld world, uint16_t sheet_id) const {
    return static_cast<size_t>(world) * window_count + (sheet_id - window_base);
  }

  uint32_t ReadWorldSlotSnes(const Rom& rom, GfxSheetWindowWorld world,
                             uint16_t sheet_id) const;
  bool IsWorldSlotUnclaimed(const Rom& rom, GfxSheetWindowWorld world,
                            uint16_t sheet_id) const;
};

// Inspects the 32-byte window header at PC 0x07FED0 ($0F:FED0).
// Returns std::nullopt when the 4-byte signature is absent or the ROM ends
// before the header. Fails closed when the signature is present but any
// version, geometry, LoROM pointer, or span-overlap check fails.
absl::StatusOr<std::optional<GfxSheetWindowLayout>> ResolveGfxSheetWindowLayout(
    const Rom& rom);

// Returns 255 ($00-$FE) when either a $0F:FED0 per-world window header or
// Oracle's bank-$23 expanded pointer table is active on a US-table ROM, or
// kGfxSheetCount (223) on vanilla/Japanese ROMs.
size_t ResolveUsableGfxSheetCount(const Rom& rom);

// Resolves non-window pointer tables for `sheet_id`. Preserves legacy tables
// for < 223 sheets on unbuilt bank-$23 ROMs (so RelocationMirror keeps bank $23
// in sync) and routes $DF-$FE or hooked Oracle ROMs to bank $23.
GfxSheetPointerTables ResolveActiveGfxSheetTables(const Rom& rom,
                                                  uint16_t sheet_id);

absl::StatusOr<uint32_t> ReadGfxSheetPcForWorld(
    const Rom& rom, uint16_t sheet_id, const GfxSheetWindowLayout& window,
    std::optional<GfxSheetWindowWorld> world);
absl::StatusOr<uint32_t> ReadGfxSheetPcForWorld(
    const Rom& rom, uint16_t sheet_id,
    std::optional<GfxSheetWindowWorld> world);

absl::StatusOr<GfxSheetExtent> ReadGfxSheetExtentForWorld(
    const Rom& rom, uint16_t sheet_id, const GfxSheetWindowLayout& window,
    std::optional<GfxSheetWindowWorld> world);

absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetDataForWorld(
    const Rom& rom, uint16_t sheet_id, const GfxSheetWindowLayout& window,
    std::optional<GfxSheetWindowWorld> world);
absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetDataForWorld(
    const Rom& rom, uint16_t sheet_id,
    std::optional<GfxSheetWindowWorld> world);

absl::StatusOr<GfxSheetWriteResult> WriteGfxSheetForWorld(
    Rom& rom, uint16_t sheet_id, std::optional<GfxSheetWindowWorld> world,
    const std::vector<uint8_t>& snes_3bpp,
    const GfxSheetWritePolicy& policy = GfxSheetWritePolicy{});

// ---------------------------------------------------------------------------
// Version 1 -> 2 upgrade and world assignment
// ---------------------------------------------------------------------------

struct GfxSheetWindowByteWrite {
  uint32_t pc = 0;
  std::vector<uint8_t> before;
  std::vector<uint8_t> after;
};

// Byte-level plan for upgrading a version 1 window to version 2. The planes
// grow in place from 128 to 160 entries (worlds 0..3 keep their pointers,
// world 4 starts unclaimed) and the world-select block follows them. Every
// overworld map keeps its default world and no room is overridden, so the
// game reads exactly the same sheets until a map or room is assigned.
struct GfxSheetWindowUpgradePlan {
  GfxSheetWindowLayout before;
  GfxSheetWindowLayout after;
  std::vector<GfxSheetWindowByteWrite> writes;
};

// Fails when the ROM has no window header, is already version 2, or the
// bytes the larger tables need (after the version 1 planes) are not all 0x00
// or all 0xFF, or would cross the LoROM bank.
absl::StatusOr<GfxSheetWindowUpgradePlan> PlanGfxSheetWindowUpgradeV2(
    const Rom& rom);
// Applies the plan as one journaled write (restored on failure) and returns
// it. Native special-overworld layouts commit through
// Rom::CommitNativeNonOverworldImage.
absl::StatusOr<GfxSheetWindowUpgradePlan> UpgradeGfxSheetWindowToV2(Rom& rom);

struct GfxSheetWindowWorldAssignment {
  std::string target;  // "map" or "room"
  int id = 0;
  GfxSheetWindowWorld before = GfxSheetWindowWorld::kDungeon;
  GfxSheetWindowWorld after = GfxSheetWindowWorld::kDungeon;
  std::vector<GfxSheetWindowByteWrite> writes;  // empty when unchanged
};

// Plans/assigns the window world an overworld map ($00..$BF) reads. A map may
// read lw, dw, special or minish (not dungeon). Requires a version 2 window.
absl::StatusOr<GfxSheetWindowWorldAssignment>
PlanGfxSheetWindowOverworldMapWorld(const Rom& rom, int map_id,
                                    GfxSheetWindowWorld world);
absl::StatusOr<GfxSheetWindowWorldAssignment>
SetGfxSheetWindowOverworldMapWorld(Rom& rom, int map_id,
                                   GfxSheetWindowWorld world);

// Plans/assigns the window world a dungeon room ($0000..$FFFE) reads.
// kDungeon removes the override; other worlds add or update one (at most
// kGfxSheetWindowRoomOverrideCapacity overrides). Requires a version 2 window.
absl::StatusOr<GfxSheetWindowWorldAssignment> PlanGfxSheetWindowRoomWorld(
    const Rom& rom, int room_id, GfxSheetWindowWorld world);
absl::StatusOr<GfxSheetWindowWorldAssignment> SetGfxSheetWindowRoomWorld(
    Rom& rom, int room_id, GfxSheetWindowWorld world);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_GFX_SHEET_STORAGE_H
