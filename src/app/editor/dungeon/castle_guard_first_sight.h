#ifndef YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_FIRST_SIGHT_H_
#define YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_FIRST_SIGHT_H_

#include "app/editor/dungeon/castle_guard_preview.h"

namespace yaze::editor::castle_guard {

// GuardMain steps before PatrolCanSee. The first endpoint computed by
// Travel already accounts for a blocked movement probe or clipped span.
// Keep the saved sprite, selection and endpoint anchors where they are.
inline Guard SightPose(Guard g, const Span& span, Phase phase,
                       bool step_before_check) {
  PreviewPose(g, span, phase);
  if (phase != Phase::kStart || !step_before_check || !g.mobile() ||
      !span.known || !ValidStart(g))
    return g;

  const bool vertical = g.vertical();
  const bool positive = g.facing == Facing::kEast || g.facing == Facing::kSouth;
  int& pos = vertical ? g.start.y : g.start.x;
  const int limit = positive ? span.last : span.first;
  if (pos == limit) {
    g.facing = vertical ? (positive ? Facing::kNorth : Facing::kSouth)
                        : (positive ? Facing::kWest : Facing::kEast);
  } else {
    pos += positive ? 1 : -1;
  }
  return g;
}

}  // namespace yaze::editor::castle_guard

#endif  // YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_FIRST_SIGHT_H_
