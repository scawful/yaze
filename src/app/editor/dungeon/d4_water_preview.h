#ifndef YAZE_APP_EDITOR_DUNGEON_D4_WATER_PREVIEW_H_
#define YAZE_APP_EDITOR_DUNGEON_D4_WATER_PREVIEW_H_

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <span>

namespace yaze::editor::d4_water {

enum class Source { kUnchecked, kUnavailable, kDisabled, kFixed, kStar };

// These controls are view-local. They do not write Water Fill, a room state
// stream, or SRAM. Only the position of the ordinary $11F object is saved.
struct Preview {
  bool enabled = false;
  bool calm = false;
  bool diving = false;
  bool drained = false;
  bool surging = false;
  uint8_t steering = 0;
  bool star_selected = false;
  Source source = Source::kUnchecked;
};

enum class View { kFlow, kCalm, kDive };

// Preview changes never edit the fill mask, drain flag or steering input.
// Entering Dive keeps the sluice state so the same passage can be compared.
inline void SetView(Preview& state, View mode) {
  state.enabled = true;
  state.diving = mode == View::kDive;
  if (!state.diving) {
    state.calm = mode == View::kCalm;
    state.surging = false;
  }
}

inline bool Supports(int room) {
  return room == 0x36 || room == 0x37 || room == 0x38 || room == 0x44 ||
         room == 0x45;
}

struct Rect {
  int left, top, right, bottom;
  bool Contains(int x, int y) const {
    return x >= left && x < right && y >= top && y < bottom;
  }
};

// Hard-coded A-button control rectangles from Oracle
// Dungeons/d4_living_water.asm
// (.room36_controls lines 566-567 and 596-597). Moving visual art alone does
// not relocate these hitboxes.
enum class Room36ControlKind { kNone, kDrainPlug, kRimValve };

struct Room36Control {
  Room36ControlKind kind = Room36ControlKind::kNone;
  const char* label = "";
  Rect rect{};
  bool requires_dive = false;
  bool requires_drained = false;
};

inline constexpr std::array<Room36Control, 2> Room36Controls() {
  return {{
      {Room36ControlKind::kDrainPlug,
       "Drain plug [A] (dive)",
       {0x00D8, 0x0138, 0x0118, 0x0170},
       true,
       false},
      {Room36ControlKind::kRimValve,
       "Rim valve [A] (surface)",
       {0x00A0, 0x009C, 0x00D0, 0x00CC},
       false,
       true},
  }};
}

struct Room36ControlHit {
  Room36ControlKind kind = Room36ControlKind::kNone;
  bool active = false;
  const char* hint = "";
};

inline Room36ControlHit CheckRoom36Control(const Preview& state, int x, int y) {
  for (const auto& control : Room36Controls()) {
    if (!control.rect.Contains(x, y)) {
      continue;
    }
    if (control.kind == Room36ControlKind::kDrainPlug) {
      if (state.drained) {
        return {control.kind, false, "Drain already open"};
      }
      return state.diving ? Room36ControlHit{control.kind, true,
                                             "Drain plug [A] ready (drains)"}
                          : Room36ControlHit{control.kind, false,
                                             "Dive to pull drain plug [A]"};
    }
    if (control.kind == Room36ControlKind::kRimValve) {
      if (!state.drained) {
        return {control.kind, false, "Pull drain plug first"};
      }
      return state.diving ? Room36ControlHit{control.kind, false,
                                             "Surface to turn rim valve [A]"}
                          : Room36ControlHit{control.kind, true,
                                             "Rim valve [A] ready (refloods)"};
    }
  }
  return {};
}

enum class Binding { kMissing, kAmbiguous, kLower, kOutside, kReady };
struct Sluice {
  Binding binding = Binding::kMissing;
  size_t index = 0;
  int x = 0, y = 0;   // Tile8 object origin.
  Rect activation{};  // Link origin in room pixels, exclusive right/bottom.
  bool valid() const { return binding == Binding::kReady; }
};

// On the previous compiler A and the beacon are always at this location,
// even if the author has moved or deleted the room's star.
inline Sluice SwitchForSource(Source source, const Sluice& marker) {
  if (source == Source::kStar)
    return marker;
  if (source == Source::kFixed)
    return {Binding::kReady, 0, 51, 47, {376, 348, 440, 412}};
  return {};
}

// RoomDraw_EnabledStarSwitch appends one word to STARTILES per native
// enabled star. D4Water_SluiceBeacon requires exactly one on the upper map.
template <class Objects>
Sluice FindSluice(int room, const Objects& objects) {
  Sluice result;
  if (room != 0x38)
    return result;
  for (size_t i = 0; i < objects.size(); ++i) {
    const auto& obj = objects[i];
    if (obj.is_expanded_ || obj.id_ != 0x11F)
      continue;
    if (result.binding != Binding::kMissing)
      return {Binding::kAmbiguous};
    const int x = obj.x(), y = obj.y();
    result = {Binding::kReady,
              i,
              x,
              y,
              {x * 8 - 32, y * 8 - 28, x * 8 + 32, y * 8 + 36}};
    if (obj.GetLayerValue() == 1)
      result.binding = Binding::kLower;
    if (x >= 63 || y >= 63)
      result.binding = Binding::kOutside;
  }
  return result;
}

using Attributes = std::span<const uint8_t, 8192>;

// Upper collision only. This conservative 16px footprint deliberately does
// not count stairs, rails, wading or unknown collision as dry deck.
inline bool Dry(int x, int y, Attributes map) {
  if (x < 0 || y < 0 || x > 496 || y > 496)
    return false;
  for (int row = y / 8; row <= (y + 15) / 8; ++row) {
    for (int col = x / 8; col <= (x + 15) / 8; ++col) {
      const uint8_t attr = map[row * 64 + col];
      if (attr != 0 && attr != 0x3B)
        return false;
    }
  }
  return true;
}

inline bool Footing(const Sluice& star, int x, int y, Attributes map) {
  return star.valid() && star.activation.Contains(x, y) && Dry(x, y, map);
}

// Input is an aligned origin in DeckFromStairs. A 16px footprint covers
// two Tile8 columns at offset zero, three at offsets 1..7. Rows work the
// same way. Intersect each band with the exact (possibly unaligned) A box.
template <class Visit>
void VisitDryOrigins(const Sluice& star, int x, int y, Attributes map,
                     Visit visit) {
  if (!star.valid())
    return;
  const auto& box = star.activation;
  for (int dy : {0, 1}) {
    const int top = std::max(y + dy, box.top);
    const int bottom = std::min(y + (dy ? 8 : 1), box.bottom);
    if (top >= bottom || !Dry(x, y + dy, map))
      continue;
    const int left = std::max(x, box.left);
    const int width = Dry(x + 1, y + dy, map) ? 8 : 1;
    const int right = std::min(x + width, box.right);
    if (left < right)
      visit(Rect{left, top, right, bottom});
  }
}

// Flood from the dry end of each south swim stair across 2x2 clear cells.
// This checks a static approach, not traversal or a successful player action.
template <class Objects>
std::bitset<4096> DeckFromStairs(const Objects& objects, Attributes map) {
  std::bitset<4096> seen;
  std::array<uint16_t, 4096> queue;
  size_t head = 0, tail = 0;
  const auto visit = [&](int x, int y) {
    if (!Dry(x * 8, y * 8, map))
      return;
    const int cell = y * 64 + x;
    if (seen.test(cell))
      return;
    seen.set(cell);
    queue[tail++] = static_cast<uint16_t>(cell);
  };
  for (const auto& obj : objects) {
    if (!obj.is_expanded_ && obj.id_ == 0xFB3 && obj.GetLayerValue() != 1) {
      visit(obj.x() + 1, obj.y() + 4);
    }
  }
  while (head < tail) {
    const int cell = queue[head++];
    const int x = cell % 64, y = cell / 64;
    visit(x + 1, y);
    visit(x - 1, y);
    visit(x, y + 1);
    visit(x, y - 1);
  }
  return seen;
}

enum class Flow { kStill, kWest, kSouth };
struct Effect {
  Flow flow = Flow::kStill;
  bool blocked_surface = false;
  bool in_undertow = false;
  bool sheltered = false;
  bool shallow = false;
  bool deep = false;
  bool barrier = false;
};

// Map B probes use the same 512px wrapping as the room collision code.
inline uint8_t Lower(Attributes map, int x, int y) {
  return map[4096 + ((y & 511) >> 3) * 64 + ((x & 511) >> 3)];
}

// D4LivingWater_SpillwaySheltered runs on plane 1 only. The southern bank
// changes how it probes the wall when Link steers into or along the shore.
inline bool Sheltered(int x, int y, uint8_t steering, Attributes map) {
  if (x < 112 && y >= 288 && y < 312)
    return true;
  if (Rect{152, 384, 185, 433}.Contains(x, y) && (steering & 9))
    return true;
  const auto solid = [&](int dx, int dy) {
    const auto attr = Lower(map, x + dx, y + dy);
    return attr == 1 || attr == 2;
  };
  if (y >= 400) {
    if ((steering & 15) == 1 || (steering & 4)) {
      if (solid(-2, 24) || solid(16, 24))
        return true;
    } else if ((steering & 8) && (solid(16, 16) || solid(16, 24))) {
      return true;
    }
  }
  return solid(-2, 8) || solid(-2, 15);
}

// Origin, not the center of the sprite: surface zones use $22/$20 directly.
// DiveGate and D4DiveZone instead sample the foot center at (+8,+12).
// The overlay predicts deep-water swimming on plane 1, not a walking push.
inline Effect Sample(int room, int x, int y, const Preview& view,
                     Attributes map, bool deck_tag = false) {
  Effect effect;
  if (!Supports(room) || x < 0 || y < 0 || x >= 512 || y >= 512)
    return effect;
  const int fx = (x + 8) & 511, fy = (y + 12) & 511;
  const uint8_t upper = map[(fy / 8) * 64 + fx / 8];
  effect.deep = Lower(map, fx, fy) == 0x08;
  effect.shallow = upper == 0x09;
  if (view.diving) {
    if (room == 0x37) {
      effect.blocked_surface = !effect.deep ||
                               Lower(map, x + 3, y + 8) == 0x44 ||
                               Lower(map, x + 12, y + 8) == 0x44 ||
                               Lower(map, x + 3, y + 15) == 0x44 ||
                               Lower(map, x + 12, y + 15) == 0x44;
      effect.in_undertow = Rect{64, 280, 312, 456}.Contains(fx, fy);
      if (!view.calm && effect.in_undertow)
        effect.flow = Flow::kWest;
    } else if (room == 0x36) {
      effect.barrier =
          !view.drained && Rect{208, 256, 296, 280}.Contains(fx, fy);
    } else if (room == 0x44) {
      effect.barrier = Rect{328, 352, 392, 462}.Contains(fx, fy);
      effect.blocked_surface = deck_tag && !effect.deep;
    } else if (room == 0x45) {
      effect.barrier = Rect{240, 320, 352, 416}.Contains(fx, fy);
    }
    effect.blocked_surface |= effect.barrier;
    return effect;
  }
  if (!effect.deep || view.calm || view.surging)
    return effect;
  if (room == 0x38 && Rect{400, 64, 456, 328}.Contains(x, y)) {
    effect.flow = Flow::kSouth;
  } else if (room == 0x37 && Rect{48, 272, 464, 464}.Contains(x, y)) {
    effect.sheltered = Sheltered(x, y, view.steering, map);
    if (!effect.sheltered)
      effect.flow = Flow::kWest;
  }
  return effect;
}

struct WaterComparison {
  Effect flowing, calm, dive;
};

inline WaterComparison CompareAtFoot(int room, int fx, int fy, Preview state,
                                     Attributes map, bool deck_tag) {
  const auto sample = [&](View mode) {
    auto copy = state;
    SetView(copy, mode);
    return Sample(room, fx - 8, fy - 12, copy, map, deck_tag);
  };
  return {sample(View::kFlow), sample(View::kCalm), sample(View::kDive)};
}
}  // namespace yaze::editor::d4_water

#endif  // YAZE_APP_EDITOR_DUNGEON_D4_WATER_PREVIEW_H_
