#ifndef YAZE_ZELDA3_OVERWORLD_OVERWORLD_AREA_SPLIT_H_
#define YAZE_ZELDA3_OVERWORLD_OVERWORLD_AREA_SPLIT_H_

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_geometry.h"

namespace yaze::zelda3 {

// One entrance, hole or return exit that sits on a split area, with the
// stored values on both sides of the transaction.
struct OverworldAreaSplitEndpoint {
  enum class Kind { kEntrance, kHole, kReturn };
  struct Values {
    uint16_t map = 0;
    uint16_t position = 0;
    // Returns only.
    uint16_t x_scroll = 0;
    uint16_t y_scroll = 0;
    uint16_t x_camera = 0;
    uint16_t y_camera = 0;
    bool operator==(const Values&) const = default;
  };
  Kind kind = Kind::kEntrance;
  size_t row = 0;
  // Entrance id for entrances and holes, room id for returns.
  int id = 0;
  int world_x = 0;
  int world_y = 0;
  Values before;
  Values after;
};

struct OverworldAreaSplitActor {
  int phase = 0;
  size_t row = 0;
  uint8_t id = 0;
  OverworldSpriteArea before;
  OverworldSpriteArea after;
};

struct OverworldAreaSplitItem {
  size_t row = 0;
  uint8_t id = 0;
  OverworldItemArea before;
  OverworldItemArea after;
};

// A value the south half displayed as a child that differs once it is an
// owner. Native Save cannot edit the sprite sets of the original 128 screens,
// so there the new owner falls back to the sets stored in its own slots.
struct OverworldAreaSplitAppearance {
  enum class Field { kSpriteGraphics, kSpritePalette };
  Field field = Field::kSpriteGraphics;
  int phase = 0;
  uint8_t before = 0;
  uint8_t after = 0;
  // Sprites that move to the south owner in this phase and draw with it.
  int moved_sprites = 0;
};

// The complete record of one large-to-two-wides transaction. It is both the
// report for a dry run and the exact history entry for Undo.
struct OverworldAreaSplit {
  struct EndpointRows {
    std::vector<std::pair<size_t, OverworldEntrance>> entrances;
    std::vector<std::pair<size_t, OverworldEntrance>> holes;
    std::vector<std::pair<size_t, OverworldExit>> returns;
  };
  int north = -1;
  int south = -1;
  OverworldAreaSnapshot before;
  OverworldAreaSnapshot after;
  // Every live endpoint on the area, changed or not.
  std::vector<OverworldAreaSplitEndpoint> endpoints;
  // Sprites and items whose owner or area position changed.
  std::vector<OverworldAreaSplitActor> actors;
  std::vector<OverworldAreaSplitItem> items;
  // What the south half shows differently as an owner. Empty in the usual
  // case, where it keeps everything it displayed as a child.
  std::vector<OverworldAreaSplitAppearance> appearance;
  EndpointRows rows_before;
  EndpointRows rows_after;
};

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_OVERWORLD_AREA_SPLIT_H_
