#ifndef YAZE_APP_EDITOR_DUNGEON_D4_SPILLWAY_MARKS_H_
#define YAZE_APP_EDITOR_DUNGEON_D4_SPILLWAY_MARKS_H_

#include "app/editor/dungeon/d4_water_preview.h"

namespace yaze::editor::d4_water {

// For a deep Tile8 at (x,y) in room pixels, mark only the foot centers
// whose corners touch a spike. The center can be in open water while one
// corner is over a spike. Adjacent rectangles never overlap.
template <typename Emit>
void VisitSpillwaySpikeMarks(int x, int y, const Preview& state, Attributes map,
                             Emit emit) {
  if (!state.diving || Lower(map, x, y) != 0x08)
    return;
  bool near_spike = false;
  for (int dy = -8; dy <= 8; dy += 8)
    for (int dx = -8; dx <= 8; dx += 8)
      near_spike |= Lower(map, x + dx, y + dy) == 0x44;
  if (!near_spike)
    return;
  // Foot center (+8,+12) relative to the origin. The four probes are
  // (-5 or +4, -4 or +3) from that center. Along either axis each probe
  // changes Tile8 only at offset 4 or 5. Keep the single-pixel middle band.
  constexpr int cuts[] = {0, 4, 5, 8};
  for (int row = 0; row < 3; ++row) {
    const int top = y + cuts[row];
    const int bottom = y + cuts[row + 1];
    if (top < 12)
      continue;
    int start = -1;
    for (int col = 0; col < 3; ++col) {
      const int left = x + cuts[col];
      const bool blocked =
          Sample(0x37, left - 8, top - 12, state, map).blocked_surface;
      if (blocked && start < 0)
        start = left;
      if (!blocked && start >= 0) {
        emit(Rect{start, top, left, bottom});
        start = -1;
      }
    }
    if (start >= 0)
      emit(Rect{start, top, x + 8, bottom});
  }
}

}  // namespace yaze::editor::d4_water
#endif  // YAZE_APP_EDITOR_DUNGEON_D4_SPILLWAY_MARKS_H_
