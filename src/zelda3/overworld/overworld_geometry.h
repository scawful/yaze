#ifndef YAZE_ZELDA3_OVERWORLD_OVERWORLD_GEOMETRY_H_
#define YAZE_ZELDA3_OVERWORLD_OVERWORLD_GEOMETRY_H_

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {

// Compact topology and authoring values; no rendered buffers enter history.
struct OverworldAreaGeometry {
  int parent;
  AreaSizeEnum size;
  int quadrant;
  bool operator==(const OverworldAreaGeometry&) const = default;
};
struct OverworldAreaProfile {
  uint8_t graphics = 0;
  uint8_t palette = 0;
  std::array<uint8_t, 4> music{};
  std::array<uint8_t, 3> sprite_graphics{};
  std::array<uint8_t, 3> sprite_palettes{};
  bool operator==(const OverworldAreaProfile&) const = default;
};
struct OverworldSpriteArea {
  uint8_t owner;
  uint8_t x;
  uint8_t y;
  std::optional<uint32_t> placement_id = std::nullopt;
  bool operator==(const OverworldSpriteArea&) const = default;
};
struct OverworldItemArea {
  uint16_t owner = 0;
  uint8_t x = 0;
  uint8_t y = 0;
  bool operator==(const OverworldItemArea&) const = default;
};
// Splitting a parent-keyed entrance changes both the owner and its local
// position. The destination and world position identify the original row.
struct OverworldEntranceArea {
  uint16_t owner;
  uint16_t position;
  int local_x;
  int local_y;
  int x;
  int y;
  uint8_t target;
  bool deleted;
  bool hole;
  std::optional<uint32_t> placement_id;
  bool operator==(const OverworldEntranceArea&) const = default;
};
// Return-exit ownership and derived camera values (player position is never
// rewritten by area grouping, so it is not part of the snapshot).
struct OverworldExitArea {
  uint16_t map_id = 0;
  uint16_t map_pos = 0;
  uint16_t y_scroll = 0;
  uint16_t x_scroll = 0;
  uint16_t y_camera = 0;
  uint16_t x_camera = 0;
  int game_x = 0;
  int game_y = 0;
  // Reject reordered, moved or replaced exits before restoring any geometry.
  uint16_t room = 0;
  uint16_t player_x = 0;
  uint16_t player_y = 0;
  bool deleted = false;
  std::optional<uint32_t> placement;
  bool automatic = true;
  bool operator==(const OverworldExitArea&) const = default;
};
struct OverworldPageProperties {
  uint16_t background = 0;
  uint16_t overlay = 0;
  uint16_t message = 0;
  uint8_t main_palette = 0;
  uint8_t animated = 0;
  std::array<uint8_t, 8> graphics{};
  std::array<bool, 4> mosaic{};
  // Revision-4 native appearance (compact snapshots; no GPU buffers).
  uint8_t appearance_flags = 0;
  std::array<uint16_t, 128> appearance_bg_palette{};
  bool operator==(const OverworldPageProperties&) const = default;
};
struct OverworldAreaSnapshot {
  std::vector<OverworldAreaGeometry> geometry;
  std::vector<OverworldAreaProfile> profiles;
  std::vector<OverworldPageProperties> pages;
  std::array<std::vector<OverworldSpriteArea>, 3> sprites;
  std::array<std::vector<bool>, 3> loaded_sprite_maps;
  std::vector<OverworldItemArea> items;
  // Empty means "do not touch exits" (older callers); otherwise one per row.
  std::vector<OverworldExitArea> exits;
  std::vector<OverworldEntranceArea> entrances;
  bool operator==(const OverworldAreaSnapshot&) const = default;
};

// One physical screen's area owner and derived navigation values. Word order
// matches native directory tables 8..15: screen changes 1..4, transition Y/X,
// and north/west scroll targets. This is a value plan, not a ROM writer.
struct OverworldGeometryRow {
  uint8_t parent;
  AreaSizeEnum size;
  std::array<uint16_t, 8> words{};
  bool operator==(const OverworldGeometryRow&) const = default;
};

// Plan all materialized screens together: a changed area's neighbors can need
// different edge transitions even when their own parent and size do not change.
absl::StatusOr<std::vector<OverworldGeometryRow>> PlanExpandedOverworldGeometry(
    std::span<const OverworldMap> maps);
absl::StatusOr<std::vector<OverworldGeometryRow>> PlanExpandedOverworldGeometry(
    std::span<const OverworldAreaGeometry> maps);

// Regroups the complete large area owned by `parent` into a north wide area
// (parent, parent + 1) and a south wide area (parent + 8, parent + 9). Every
// other screen keeps its grouping. Refuses an incomplete or foreign footprint.
absl::StatusOr<std::vector<OverworldAreaGeometry>> SplitLargeAreaIntoWides(
    std::span<const OverworldAreaGeometry> maps, int parent);

}  // namespace yaze::zelda3
#endif
