#ifndef YAZE_ZELDA3_OVERWORLD_TILE_ABSTRACTION_CATALOG_H
#define YAZE_ZELDA3_OVERWORLD_TILE_ABSTRACTION_CATALOG_H

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "app/gfx/types/snes_tile.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {

// L0: Usage of a physical 8bpp graphics character (local_chr 0..63) on a
// source sheet, resolved across active overworld screens via
// OverworldMap::GraphicsSourceForCharacter.
struct SheetChrUsage {
  int sheet_id = -1;
  int local_chr = 0;  // 0..63 within the 16x4 sheet grid
  std::set<int> vram_slots;
  bool high_palette_half = false;
  bool animated_slot7_top = false;
  std::vector<uint16_t> global_tile16_ids;
  std::vector<std::pair<uint16_t, uint16_t>> page_tile16_ids;  // (map, tile16)
  int map_placements = 0;
  std::vector<int> screens;
  std::map<int, int> map_placement_counts;

  int global_tile16_defs() const {
    return static_cast<int>(global_tile16_ids.size());
  }
  int page_tile16_defs() const {
    return static_cast<int>(page_tile16_ids.size());
  }
  int screen_count() const { return static_cast<int>(screens.size()); }
};

struct LoadedSheetSummary {
  int sheet_id = -1;
  std::set<int> vram_slots;
  std::vector<int> loaded_screens;
  std::vector<int> used_chrs;
  std::vector<int> unused_chrs_on_loaded_sheets;
};

// L1: Usage of one VRAM Tile8 index (0..0x3FF, slot = id/64, chr = id%64).
struct VramTile8Usage {
  int tile8_id = 0;
  int slot = 0;
  int local_chr = 0;
  uint8_t tile_type = 0;
  int global_quadrant_uses = 0;
  int page_override_quadrant_uses = 0;
  int map_placements = 0;
  int screen_count = 0;
  // 0=none, 1=H-flip, 2=V-flip, 3=HV-flip
  std::array<int, 4> flip_counts{};
  std::array<int, 8> palette_counts{};
};

// L2: Authoritative classification for a global Tile16 (0..0xFFF) or a
// page-local override row from Overworld::page_tile16() (entry 413).
enum class Tile16UsageStatus {
  kPlaced = 0,
  kPageOverrideUsed = 1,
  kOverlayOrAsmPinned = 2,
  kPresetOnly = 3,
  kTile32OrphanOnly = 4,
  kFree = 5,
};

const char* Tile16UsageStatusName(Tile16UsageStatus status);

struct Tile16UsageEntry {
  uint16_t tile_id = 0;
  std::optional<int> page_map_id;  // nullopt = global tiles16_
  gfx::Tile16 definition;
  Tile16UsageStatus status = Tile16UsageStatus::kFree;
  int map_placements = 0;
  int screen_count = 0;
  std::array<int, 3> world_counts{};
  std::vector<int> screens;
  std::map<int, int> map_placement_counts;
  std::vector<uint16_t> tile32_ids;
  std::vector<std::string> preset_ids;
  std::vector<std::string> overlay_users;
  bool asm_pinned = false;
  std::vector<int> override_map_ids;
};

// L3: Usage of one Tile32 definition in Overworld::tiles32_unique().
struct Tile32UsageEntry {
  uint16_t tile32_id = 0;
  gfx::Tile32 definition;
  int placement_count = 0;
  int screen_count = 0;
  std::vector<int> screens;
  std::map<int, int> map_placement_counts;
};

struct Tile32PoolSummary {
  int pool_capacity = 0;
  int unique_defined = 0;
  int placed_unique = 0;
  int single_use_tile32_count = 0;
  int free_capacity = 0;
  std::vector<uint16_t> orphan_tile32_ids;
};

// L4: Multi-tile formation / shape preset parsed from optional JSON.
struct FormationPlacement {
  int map_id = 0;
  int x = 0;
  int y = 0;
};

struct FormationCatalogEntry {
  std::string id;
  std::string name;
  int width = 0;
  int height = 0;
  std::vector<int> tiles;  // -1 = wildcard / transparent cell
  std::vector<int> compatible_maps;
  int placement_count = 0;
  std::vector<int> screens;
  std::vector<FormationPlacement> placements;
};

struct TileAbstractionCatalogOptions {
  // Optional overlay refs (e.g. from CollectOverlayStreamTile16Refs).
  std::map<uint16_t, std::set<std::string>> overlay_users;
  // Optional ASM-referenced Tile16 constants (e.g. CollectAsmTile16Constants).
  std::set<uint16_t> asm_pinned_ids;
  // Optional preset JSON text ({ "version": 1, "presets": [...] }).
  std::string presets_json;
  // Optional preset file path, read when presets_json is empty.
  std::string presets_path;
  // When true, builds map graphics via Overworld::EnsureMapBuilt when needed
  // to resolve L0 SheetChrUsage and L4 sheet compatibility.
  bool resolve_graphics_sources = true;
};

struct TileAbstractionCatalog {
  int screens_scanned = 0;
  int global_tile16_count = 0;
  int page_tile16_row_count = 0;
  bool graphics_sources_resolved = false;

  std::vector<SheetChrUsage> sheet_chrs;
  std::vector<LoadedSheetSummary> loaded_sheets;
  std::vector<VramTile8Usage> tile8_usages;
  std::array<int, kNumTileTypes> tile_type_definition_counts{};
  std::array<int, kNumTileTypes> tile_type_placement_counts{};

  std::vector<Tile16UsageEntry> tile16_entries;
  std::vector<Tile32UsageEntry> tile32_entries;
  Tile32PoolSummary tile32_pool;
  std::vector<FormationCatalogEntry> formations;
};

absl::StatusOr<TileAbstractionCatalog> BuildTileAbstractionCatalog(
    Overworld& overworld, const TileAbstractionCatalogOptions& options = {});

struct SheetTile16Use {
  uint16_t tile16_id = 0;
  bool page_local = false;
  std::vector<int> maps;
};

// Roll L0 (sheet, chr) rows into one Tile16 list for a graphics sheet.
std::vector<SheetTile16Use> Tile16sForSheet(
    const TileAbstractionCatalog& catalog, int sheet_id);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_TILE_ABSTRACTION_CATALOG_H
