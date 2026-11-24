#ifndef YAZE_CORE_GUARDED_TILE_CELL_H_
#define YAZE_CORE_GUARDED_TILE_CELL_H_

#include <cstdint>

namespace yaze::editor {

/// One cell of a guarded stencil, in Tile16 cells local to its map (0..31).
struct GuardedTileCell {
  int x = 0;
  int y = 0;
  uint16_t expected = 0;
  uint16_t proposed = 0;
};

}  // namespace yaze::editor

#endif  // YAZE_CORE_GUARDED_TILE_CELL_H_
