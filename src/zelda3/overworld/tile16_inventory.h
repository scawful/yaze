#ifndef YAZE_ZELDA3_OVERWORLD_TILE16_INVENTORY_H_
#define YAZE_ZELDA3_OVERWORLD_TILE16_INVENTORY_H_

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/gfx/types/snes_tile.h"
#include "core/terrain_catalog.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {

// =============================================================================
// Abyss / Overworld Tile16 Catalog Metadata (Data/overworld/abyss_tile16_catalog.json)
// =============================================================================

struct Tile16CatalogCategory {
  std::string id;
  std::string label;
  uint16_t range_start = 0;
  uint16_t range_end = 0;
  std::string hazard_policy;
};

struct Tile16CatalogEntry {
  uint16_t tile16_id = 0;
  std::string category;
  std::string subcategory;
  std::string name;
  std::string yaze_label;
  std::array<uint8_t, 4> tile_types_4quads{};
  bool has_tile_types = false;
  bool walkable_gbc_link = false;
  bool walkable_minish_only = false;
  bool portal_flag = false;
  std::string interactive_kind;
  std::string palette_role;
  std::string art_source;
  std::string donor_provenance;
  std::string world_scope;
  bool pinned = false;
  std::vector<std::string> pin_sources;
  std::vector<uint16_t> migrated_from_legacy_ids;
  // Optional sheet/slot constraints from catalog JSON (kept on load).
  std::vector<uint8_t> required_gfx_slots;
};

struct Tile16Catalog {
  int schema_version = 1;
  std::string world_scope;
  std::string oost_meta_snes;
  std::string tile16_bank_snes;
  std::string tile16_bank_pc;
  std::string source_path;
  std::vector<Tile16CatalogCategory> categories;
  std::unordered_map<uint16_t, Tile16CatalogEntry> tiles;

  bool empty() const { return tiles.empty() && categories.empty(); }
  const Tile16CatalogEntry* Find(uint16_t tile_id) const {
    auto it = tiles.find(tile_id);
    return it != tiles.end() ? &it->second : nullptr;
  }
};

// Repack a newly initialized World 1 in memory, preserving fixed IDs.
absl::StatusOr<int> PackWorld1Tile16Catalog(
    Overworld& ow, const Tile16Catalog& catalog,
    const std::map<uint16_t, std::set<std::string>>& pins);

absl::StatusOr<Tile16Catalog> ParseTile16CatalogJson(
    std::string_view json_text, std::string_view source_path = {});
absl::StatusOr<Tile16Catalog> LoadTile16CatalogFromFile(
    const std::string& path);

// =============================================================================
// Live Tile16 Inventory, Frequency & Hazard/Pin Index
// =============================================================================

enum class Tile16InventoryScope {
  kGlobal = 0,
  kWorld0 = 1,  // Light World ($00..$3F)
  kWorld1 = 2,  // Eon Abyss / Dark World ($40..$7F)
  kWorld2 = 3,  // Special / Lyra ($80..$BF)
  kSelectedMap = 4,
};

enum class Tile16InventorySort {
  kFreqHighToLow = 0,
  kFreqLowToHigh = 1,
  kUnusedFirst = 2,
  kTileIdAsc = 3,
};

enum class Tile16InventoryUsageFilter {
  kAll = 0,
  kUsedOnly = 1,
  kUnusedOnly = 2,
  kSingleUse = 3,
};

enum class Tile16HazardFilter {
  kAny = 0,
  kAnyHazard = 1,
  kPortal64Only = 2,
  kMinish65Only = 3,
  kCleanOnly = 4,
};

enum class Tile16PinFilter {
  kAny = 0,
  kPinnedOnly = 1,
  kUnpinnedOnly = 2,
};

enum class Tile16DuplicateFilter {
  kAny = 0,
  kDuplicatesOnly = 1,
  kRetireableOnly = 2,
};

struct Tile16InventoryEntry {
  uint16_t tile_id = 0;
  int total_count = 0;
  std::array<int, 3> world_counts{0, 0, 0};
  int selected_map_count = 0;
  int distinct_map_count = 0;
  // Top maps using this Tile16 (sorted descending by placement count).
  std::vector<std::pair<int, int>> top_maps;

  std::string category;
  std::string subcategory;
  std::string label;
  std::string name;
  std::array<uint8_t, 4> tile_types{0, 0, 0, 0};
  bool hazard_portal_64 = false;
  bool hazard_minish_65 = false;
  bool hazard_minish_mixed = false;
  bool asm_pinned = false;
  std::vector<std::string> pin_sources;
  bool from_catalog = false;
  bool is_blank_def = false;
  std::vector<uint8_t> required_gfx_slots;
  std::vector<std::string> material_tags;
  core::TerrainTileAnnotation terrain;
  bool has_terrain = false;

  // Populated when AttachTile16ReuseDuplicates is called.
  bool in_duplicate_group = false;
  bool is_duplicate_canonical = false;
  bool is_retireable_duplicate = false;
  bool duplicate_same_tile_types = true;
  uint16_t duplicate_canonical_id = 0;

  int CountForScope(Tile16InventoryScope scope) const {
    switch (scope) {
      case Tile16InventoryScope::kWorld0:
        return world_counts[0];
      case Tile16InventoryScope::kWorld1:
        return world_counts[1];
      case Tile16InventoryScope::kWorld2:
        return world_counts[2];
      case Tile16InventoryScope::kSelectedMap:
        return selected_map_count;
      case Tile16InventoryScope::kGlobal:
      default:
        return total_count;
    }
  }
};

struct Tile16InventoryBuildOptions {
  // World whose Tile16 definitions are inspected (0=LW/shared, 1=DW/OOST W1,
  // 2=SW). When selected_map_id is set, defaults to WorldForOverworldMap(map).
  int target_world = 0;
  std::optional<int> selected_map_id;
  const Tile16Catalog* catalog = nullptr;
  // External ASM/overlay pin sources keyed by Tile16 ID.
  std::map<uint16_t, std::set<std::string>> external_pins;
  // Optional terrain material annotations keyed by Tile16 ID.
  const std::map<int, core::TerrainTileAnnotation>* terrain_by_tile = nullptr;
  int max_top_maps = 6;
};

struct Tile16DuplicateGroupSummary {
  uint16_t canonical_id = 0;
  bool same_tile_types = true;
  std::vector<uint16_t> member_ids;
  std::vector<uint16_t> retireable_ids;
};

struct Tile16InventoryReport {
  int target_world = 0;
  std::optional<int> selected_map_id;
  std::string active_bank_label;
  bool oost_present = false;
  bool oost_world1_active = false;
  bool oost_world2_active = false;
  bool catalog_loaded = false;
  std::string catalog_path;
  bool terrain_catalog_loaded = false;
  int terrain_matched_tiles = 0;

  int total_tiles = 0;
  int used_tiles = 0;
  int unused_tiles = 0;
  int single_use_tiles = 0;
  int pinned_tiles = 0;
  int portal_64_tiles = 0;
  int minish_65_tiles = 0;
  int catalog_matched_tiles = 0;

  std::map<std::string, int> category_counts;
  std::vector<std::string> available_categories;
  std::map<std::string, int> material_tag_counts;
  std::vector<std::string> available_material_tags;
  std::vector<Tile16DuplicateGroupSummary> duplicate_groups;
  std::vector<Tile16InventoryEntry> entries;
};

struct Tile16InventoryQuery {
  Tile16InventoryScope scope = Tile16InventoryScope::kGlobal;
  Tile16InventorySort sort = Tile16InventorySort::kFreqHighToLow;
  Tile16InventoryUsageFilter usage = Tile16InventoryUsageFilter::kAll;
  std::string category;
  std::string material_tag;
  Tile16HazardFilter hazard = Tile16HazardFilter::kAny;
  Tile16PinFilter pin = Tile16PinFilter::kAny;
  Tile16DuplicateFilter duplicates = Tile16DuplicateFilter::kAny;
  std::string search_text;
};

// Scans loaded overworld maps and active Tile16 definitions to build an exact
// frequency, category, hazard ($64/$65), and ASM-pin inventory.
absl::StatusOr<Tile16InventoryReport> BuildTile16Inventory(
    const Overworld& overworld, const Tile16InventoryBuildOptions& options);

// Returns indices into `report.entries` matching `query`, ordered by
// `query.sort`.
std::vector<int> FilterAndSortTile16Inventory(
    const Tile16InventoryReport& report, const Tile16InventoryQuery& query);

// Attach pixel-duplicate groups (from reuse audit) onto inventory entries and
// report.duplicate_groups. Safe to call with an empty vector.
void AttachTile16DuplicateSummaries(
    Tile16InventoryReport* report,
    std::vector<Tile16DuplicateGroupSummary> groups);

// =============================================================================
// Safe Tile16 Swap / Replace / Relocate Engine (with Preview & Undo/Redo)
// =============================================================================

enum class Tile16SwapMode {
  // Trade Tile16 A <-> B definitions AND swap every map cell A <-> B in scope.
  kSwapBoth = 0,
  // Trade Tile16 A <-> B definitions only; leave map cells unchanged.
  kSwapDefinitionsOnly = 1,
  // Remap map cell references A -> B in scope; leave definitions unchanged.
  kRemapReferences = 2,
  // Copy definition A -> B (optionally clearing A) AND remap map cells A -> B.
  kRelocate = 3,
  // Copy the effective definition into a fresh page-local row for B.
  kReplaceOnPage = 4,
  // Exchange placements in scope without modifying either tile definition.
  kSwapReferencesOnly = 5,
};

enum class Tile16SwapScope {
  kSingleMap = 0,
  kWorld = 1,
  kAllWorlds = 2,
};

struct Tile16SwapRequest {
  uint16_t tile_a = 0;
  uint16_t tile_b = 0;
  Tile16SwapMode mode = Tile16SwapMode::kSwapBoth;
  Tile16SwapScope scope = Tile16SwapScope::kWorld;
  int target_world = 0;
  int target_map_id = 0;
  bool clear_source_on_relocate = false;
  bool allow_pinned = false;
  bool allow_overwrite_used_target = false;
  const Tile16Catalog* catalog = nullptr;
  std::map<uint16_t, std::set<std::string>> external_pins;
  // Restrict reference edits to a nonempty subset of the target world.
  std::optional<std::set<int>> selected_maps;
  bool reject_hazard_target = false;
};

struct Tile16SwapPreview {
  uint16_t tile_a = 0;
  uint16_t tile_b = 0;
  Tile16SwapMode mode = Tile16SwapMode::kSwapBoth;
  Tile16SwapScope scope = Tile16SwapScope::kWorld;
  int target_world_bank = 0;
  std::string target_bank_label;
  bool modifies_definitions = false;
  bool modifies_map_cells = false;

  int affected_a_cells = 0;
  int affected_b_cells = 0;
  int total_affected_cells = 0;
  int target_b_global_refs = 0;
  std::vector<std::pair<int, int>> affected_maps;  // (map_id, changed_cells)

  // Physical page and page-local x/y for the first affected placements.
  struct Placement {
    int map_id, x, y;
  };
  std::vector<Placement> first_placements;
  bool tile_a_pinned = false;
  bool tile_b_pinned = false;
  bool tile_a_hazard_64 = false;
  bool tile_b_hazard_64 = false;
  bool tile_a_hazard_65 = false;
  bool tile_b_hazard_65 = false;
  bool has_pin_warning = false;
  bool has_hazard_warning = false;
  bool has_overwrite_warning = false;
  bool requires_force = false;
  std::vector<std::string> warnings;
};

struct Tile16CellDelta {
  int world = 0;
  int map_id = 0;
  int x = 0;
  int y = 0;
  uint16_t old_tile_id = 0;
  uint16_t new_tile_id = 0;
};

struct Tile16SwapUndoRecord {
  int world_bank = 0;
  bool definitions_changed = false;
  uint16_t tile_a = 0;
  uint16_t tile_b = 0;
  std::optional<rom::NativePageTile16Definition> added_page_row;
  gfx::Tile16 before_def_a;
  gfx::Tile16 before_def_b;
  gfx::Tile16 after_def_a;
  gfx::Tile16 after_def_b;
  std::vector<Tile16CellDelta> cell_changes;
  std::vector<int> affected_map_ids;
  std::string description;
};

absl::StatusOr<Tile16SwapPreview> PreviewTile16Swap(
    const Overworld& overworld, const Tile16SwapRequest& request);

absl::StatusOr<Tile16SwapUndoRecord> ApplyTile16Swap(
    Overworld* overworld, const Tile16SwapRequest& request);

absl::Status UndoTile16Swap(Overworld* overworld,
                            const Tile16SwapUndoRecord& record);

absl::Status RedoTile16Swap(Overworld* overworld,
                            const Tile16SwapUndoRecord& record);

const char* Tile16SwapModeName(Tile16SwapMode mode);
const char* Tile16SwapScopeName(Tile16SwapScope scope);
const char* Tile16InventoryScopeName(Tile16InventoryScope scope);
const char* Tile16InventorySortName(Tile16InventorySort sort);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_TILE16_INVENTORY_H_
