#ifndef YAZE_ZELDA3_OVERWORLD_OVERWORLD_COLLISION_AUDIT_H_
#define YAZE_ZELDA3_OVERWORLD_OVERWORLD_COLLISION_AUDIT_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze {
class Rom;
}

namespace yaze::zelda3 {

class Overworld;

// Per-quadrant collision category derived from ALTTP's 8x8 tile type byte.
enum class OverworldCollisionCategory : uint8_t {
  kWalkable = 0,
  kStairs = 1,        // TileType $22 (staircases / ramps)
  kShallowWater = 2,  // TileType $09
  kDeepWater = 3,     // TileType $08, $4B, $80
  kRoughWater = 4,    // TileType $6C-$6F (swim-gated rough water)
  kLedge = 5,         // TileType $28-$2F
  kPit = 6,           // TileType $20
  kInteractive = 7,   // TileType $50-$57 (doors, warps, triggers)
  kSolid = 8,
  kUnknown = 9,
};

inline constexpr size_t kOverworldCollisionCategoryCount = 10;

// Customizable TileType ($00..$FF) -> CollisionCategory mapping, seam-check
// rules, and RGBA color legend. Persists as generic project JSON
// ("yaze.overworld_collision_rules.v1") so hack-specific ASM tile types and
// heatmap colors stay user-editable.
struct OverworldCollisionRuleSet {
  std::array<OverworldCollisionCategory, 256> tile_type_table{};
  std::array<std::array<float, 4>, kOverworldCollisionCategoryCount>
      category_colors{};
  bool flag_walkable_vs_solid = true;
  bool flag_water_vs_solid = false;
  bool flag_ledge_mismatches = false;

  static OverworldCollisionRuleSet Default();

  OverworldCollisionCategory Classify(uint8_t tile_type) const {
    return tile_type_table[tile_type];
  }
  void SetTileTypeCategory(uint8_t tile_type, OverworldCollisionCategory cat) {
    tile_type_table[tile_type] = cat;
  }
  void ResetDefaults();
  int CustomOverrideCount() const;

  static absl::StatusOr<OverworldCollisionRuleSet> Parse(
      std::string_view json_text);
  static absl::StatusOr<OverworldCollisionRuleSet> LoadFromFile(
      const std::filesystem::path& path);
  std::string Serialize() const;
  absl::Status SaveToFile(const std::filesystem::path& path) const;
};

enum class OverworldSeamDirection : uint8_t {
  kNorth = 0,
  kSouth = 1,
  kWest = 2,
  kEast = 3,
};

struct OverworldTileCollisionCell {
  uint16_t tile16_id = 0;
  std::array<uint8_t, 4> quad_tile_types{};
  std::array<OverworldCollisionCategory, 4> quad_categories{};
  bool has_semantic_override = false;
  std::array<uint16_t, 4> tile8_ids{};
  bool resolved = false;
};

struct OverworldSeamMismatch {
  int map_id = -1;
  int neighbor_map_id = -1;
  OverworldSeamDirection direction = OverworldSeamDirection::kNorth;
  int local_tx = 0;
  int local_ty = 0;
  int neighbor_tx = 0;
  int neighbor_ty = 0;
  int world_x = 0;
  int world_y = 0;
  uint16_t local_tile16 = 0;
  uint16_t neighbor_tile16 = 0;
  OverworldCollisionCategory local_category =
      OverworldCollisionCategory::kUnknown;
  OverworldCollisionCategory neighbor_category =
      OverworldCollisionCategory::kUnknown;
  std::string description;
};

struct OverworldEndpointAudit {
  bool is_exit = false;
  bool is_hole = false;
  int entity_index = -1;
  uint16_t target_id = 0;  // entrance_id for entrances, room_id for exits
  int map_id = -1;
  int local_tx = 0;
  int local_ty = 0;
  int world_x = 0;
  int world_y = 0;
  uint16_t tile16_id = 0;
  std::array<uint8_t, 4> quad_tile_types{};
  std::array<OverworldCollisionCategory, 4> quad_categories{};
  bool blocked = false;
  std::string summary;
};

struct OverworldMapCollisionAudit {
  int map_id = -1;
  bool valid = false;
  std::string error;

  // Row-major [local_ty * 32 + local_tx].
  std::array<OverworldTileCollisionCell, 32 * 32> cells{};

  int walkable_tiles = 0;
  int stairs_tiles = 0;
  int water_tiles = 0;
  int solid_tiles = 0;
  int semantic_override_tiles = 0;
  int record413_entries_on_map = 0;

  std::vector<OverworldSeamMismatch> seam_mismatches;
  std::vector<OverworldEndpointAudit> endpoint_audits;
  int blocked_endpoints = 0;

  const OverworldTileCollisionCell& Cell(int local_tx, int local_ty) const {
    return cells[static_cast<size_t>(local_ty * 32 + local_tx)];
  }
};

OverworldCollisionCategory ClassifyOverworldTileType(uint8_t tile_type);
const char* OverworldCollisionCategoryName(OverworldCollisionCategory cat);
const char* OverworldSeamDirectionName(OverworldSeamDirection dir);

// True if Link can pass across a tile edge of this category on foot or swim.
bool IsPassableCollisionCategory(OverworldCollisionCategory cat);

// Collects Tile16 IDs on `map_id` that have a page-local record413 semantic
// override, checking Overworld's loaded page_tile16 table first and falling
// back to decoding OOSOW192 record 413 from `rom` if available.
std::set<uint16_t> CollectRecord413TileIdsForMap(const Overworld& overworld,
                                                 const Rom* rom, int map_id);

// Runs a complete 32x32 4-quadrant collision, record413 semantic override,
// 4-edge neighbor seam, and entrance/exit landing audit for `map_id` using
// default ALTTP TileType classification rules.
OverworldMapCollisionAudit AuditOverworldMapCollision(
    const Overworld& overworld, const Rom* rom, int map_id);

// Overload applying a custom `OverworldCollisionRuleSet` for TileType
// classification and seam-mismatch evaluation.
OverworldMapCollisionAudit AuditOverworldMapCollision(
    const Overworld& overworld, const Rom* rom, int map_id,
    const OverworldCollisionRuleSet& rules, bool crenel_vine = false);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_OVERWORLD_COLLISION_AUDIT_H_
