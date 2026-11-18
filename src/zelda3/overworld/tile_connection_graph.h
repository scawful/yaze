#ifndef YAZE_ZELDA3_OVERWORLD_TILE_CONNECTION_GRAPH_H
#define YAZE_ZELDA3_OVERWORLD_TILE_CONNECTION_GRAPH_H

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "app/gfx/types/snes_tile.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {

enum class CardinalDir {
  kNorth = 0,
  kEast = 1,
  kSouth = 2,
  kWest = 3,
};

const char* CardinalDirName(CardinalDir dir);
absl::StatusOr<CardinalDir> ParseCardinalDir(std::string_view text);
CardinalDir OppositeDir(CardinalDir dir);

enum TileBondFlag : uint32_t {
  kBondNone = 0,
  kExactEdgeTile8 = 1u << 0,
  kContinuedStripTile8 = 1u << 1,
  kMirrorClosureTile8 = 1u << 2,
  kEmpiricalMapSeam = 1u << 3,
  kTileTypeCompatible = 1u << 4,
};

std::vector<std::string> TileBondFlagNames(uint32_t bond_flags);

// Resolved Tile8 source and pixel signature for one Tile16 quadrant on a map.
struct ResolvedQuadChr {
  bool valid = false;
  OverworldMap::GraphicsCharacterSource::Kind source_kind =
      OverworldMap::GraphicsCharacterSource::Kind::kNone;
  int slot = 0;
  int sheet_id = -1;
  int local_chr = 0;
  int tile8_id = 0;
  uint8_t palette = 0;
  bool flip_x = false;
  bool flip_y = false;
  bool high_palette_half = false;
  bool sheet_override = false;
  uint8_t tile_type = 0;
  uint64_t pixel_hash = 0;
  uint64_t edge_north_hash = 0;
  uint64_t edge_east_hash = 0;
  uint64_t edge_south_hash = 0;
  uint64_t edge_west_hash = 0;
};

struct NeighborTileConstraints {
  std::optional<uint16_t> north;
  std::optional<uint16_t> east;
  std::optional<uint16_t> south;
  std::optional<uint16_t> west;

  bool empty() const {
    return !north.has_value() && !east.has_value() && !south.has_value() &&
           !west.has_value();
  }
};

struct TileConnectionCandidate {
  uint16_t tile_id = 0;
  bool is_page_override = false;
  gfx::Tile16 definition;
  float score = 0.0f;
  uint32_t bond_flags = kBondNone;
  int empirical_seam_count = 0;
  int same_area_seam_count = 0;
  int same_map_seam_count = 0;
  int seam_pixel_matches = 0;  // 0..16 per constrained direction (max/sum)
  std::array<ResolvedQuadChr, 4> quadrants{};
};

struct TileConnectionQueryResult {
  int map_id = 0;
  int source_map_id = 0;
  std::optional<uint16_t> anchor_tile_id;
  std::optional<CardinalDir> dir;
  NeighborTileConstraints constraints;
  std::optional<uint16_t> current_cell_tile_id;
  std::array<ResolvedQuadChr, 4> anchor_quadrants{};
  int candidates_evaluated = 0;
  int rejected_broken_slots = 0;
  std::vector<TileConnectionCandidate> candidates;
};

// Resolves all 4 quadrants of `tile_id` (page override on `map_id` when
// present, else global `tiles16_`) under `map_id`'s appearance screen.
absl::StatusOr<std::array<ResolvedQuadChr, 4>> ResolveTile16Quadrants(
    Overworld& overworld, int map_id, uint16_t tile_id);

absl::StatusOr<TileConnectionQueryResult> RankDirectionalConnections(
    Overworld& overworld, int map_id, uint16_t anchor_tile16, CardinalDir dir,
    int top_k = 16);

absl::StatusOr<TileConnectionQueryResult> SolveCellConnections(
    Overworld& overworld, int map_id, int area_x, int area_y, int top_k = 16);

absl::StatusOr<TileConnectionQueryResult> SolveCellConnections(
    Overworld& overworld, int map_id,
    const NeighborTileConstraints& constraints, int top_k = 16);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_TILE_CONNECTION_GRAPH_H
