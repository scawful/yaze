#pragma once

#include "app/editor/dungeon/d4_water_preview.h"

namespace yaze::editor::d4_water {

// The switch uses the player's upper-left origin. Dive and flow probes use
// a different point. Never use the lower water layer to infer a dry approach.
enum class SluiceHint { kNone, kReachable, kTooFar, kNoFooting, kDisconnected };

inline SluiceHint CheckSluiceApproach(const Sluice& star, int x, int y,
                                      Attributes map,
                                      const std::bitset<4096>& deck) {
  if (!star.valid() || x < 0 || y < 0 || x > 496 || y > 496)
    return SluiceHint::kNone;
  const bool near = star.activation.Contains(x, y);
  if (!Dry(x, y, map))
    return near ? SluiceHint::kNoFooting : SluiceHint::kNone;
  if (!deck.test((y / 8) * 64 + x / 8))
    return near ? SluiceHint::kDisconnected : SluiceHint::kNone;
  return near ? SluiceHint::kReachable : SluiceHint::kTooFar;
}

}  // namespace yaze::editor::d4_water
