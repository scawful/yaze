#pragma once

#include <bitset>
#include <optional>
#include <vector>

#include "app/editor/overworld/overworld_graphics_context.h"
#include "app/editor/overworld/tile16/tile16_edit_types.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {

// A Graphics navigation step does not change the Overworld selection.
struct FocusedPaletteTarget {
  int bank;
  std::optional<int> page;
  bool operator==(const FocusedPaletteTarget&) const = default;
};

inline FocusedPaletteTarget PaletteTargetForMap(const zelda3::Overworld& model,
                                                int map, int tile) {
  const int world = zelda3::WorldForOverworldMap(map);
  return {model.HasDedicatedWorldTile16(world) ? world : 0,
          model.HasPageTile16Override(map, tile) ? std::optional<int>(map)
                                                 : std::nullopt};
}

// The page and bank can stay the same while a second edit replaces the
// quadrant. Other quadrants remain independent and come from the live tile.
inline bool FocusedPaletteStillMatches(const gfx::Tile16& reviewed,
                                       const gfx::Tile16& live, int quadrant) {
  return quadrant >= 0 && quadrant < 4 &&
         zelda3::Tile16QuadrantInfo(reviewed, quadrant) ==
             zelda3::Tile16QuadrantInfo(live, quadrant);
}

inline Tile16Commit FocusedPaletteCommit(FocusedPaletteTarget target, int tile,
                                         const gfx::Tile16& saved, int quadrant,
                                         int row) {
  return {tile, WithOverworldQuadrantPalette(saved, quadrant, row), target.page,
          target.bank};
}

struct PalettePlacements {
  int local = 0;
  int total = 0;
  int maps = 0;
  // Preserve exact positions. Counts alone miss a move within the same map.
  std::vector<std::bitset<1024>> cells;
  bool operator==(const PalettePlacements&) const = default;

  void Include(const std::vector<std::vector<uint16_t>>& grid, int map,
               int source, int tile) {
    const int page = map - zelda3::WorldForOverworldMap(map) * 64;
    const int x0 = (page % 8) * 32;
    const int y0 = (page / 8) * 32;
    auto& mask = cells.at(map);
    for (int x = 0; x < 32 && x0 + x < static_cast<int>(grid.size()); ++x) {
      const auto& column = grid[x0 + x];
      for (int y = 0; y < 32 && y0 + y < static_cast<int>(column.size()); ++y)
        if (column[y0 + y] == tile)
          mask.set(y * 32 + x);
    }
    const int hits = static_cast<int>(mask.count());
    if (map == source)
      local = hits;
    total += hits;
    maps += hits > 0;
  }
};

// Count static cells only. Index the page rows once per context change.
inline PalettePlacements CountPalettePlacements(zelda3::Overworld& model,
                                                int source, int tile,
                                                FocusedPaletteTarget target) {
  PalettePlacements result;
  const int count = model.materialized_map_count();
  result.cells.resize(count);
  std::vector<bool> overridden(count);
  for (const auto& row : model.page_tile16()) {
    if (row.tile_id == tile && row.map_id < count)
      overridden[row.map_id] = true;
  }
  for (int map = 0; map < count; ++map) {
    const int world = zelda3::WorldForOverworldMap(map);
    if (target.page
            ? map != *target.page
            : overridden[map] || &model.tiles16_for_world(world) !=
                                     &model.tiles16_for_world(target.bank))
      continue;
    result.Include(model.GetMapTiles(world), map, source, tile);
  }
  return result;
}

}  // namespace yaze::editor
