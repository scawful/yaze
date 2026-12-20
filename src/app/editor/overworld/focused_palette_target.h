#pragma once

#include <optional>
#include <vector>

#include "app/editor/overworld/overworld_graphics_context.h"
#include "app/editor/overworld/tile16/tile16_edit_types.h"
#include "zelda3/overworld/overworld.h"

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
};

// Count static cells only. Index the page rows once per context change.
inline PalettePlacements CountPalettePlacements(zelda3::Overworld& model,
                                                int source, int tile,
                                                FocusedPaletteTarget target) {
  PalettePlacements result;
  const int count = model.materialized_map_count();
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
    const int hits = CountTile16UsesOnMap(model.GetMapTiles(world), map, tile);
    if (map == source)
      result.local = hits;
    result.total += hits;
    result.maps += hits > 0;
  }
  return result;
}

}  // namespace yaze::editor
