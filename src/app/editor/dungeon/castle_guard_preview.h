#ifndef YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_PREVIEW_H_
#define YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_PREVIEW_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace yaze::editor::castle_guard {

// Oracle D3Prison_PatrolInit and D3Prison_Init14AGuard. Only the five-bit
// saved subtype crosses the editor boundary. $E3..$E7 belong to working RAM.
enum class Role { kOrdinary, kUpper, kLower, kWarden, kHorizontal, kVertical };
enum class Facing { kEast, kWest, kSouth, kNorth };
enum class Detection { kOutside, kDoor, kHidden, kSight, kContact, kUnknown };

struct Point {
  int x, y;
  bool operator==(const Point&) const = default;
};

struct Guard {
  int room;
  Role role;
  Point spawn;
  Point start;
  bool legacy;
  bool short_span;
  Facing facing;
  int layer;

  bool mobile() const {
    return role != Role::kOrdinary && role != Role::kWarden;
  }
  bool editable_span() const { return room == 0x64 && mobile() && !legacy; }
  bool vertical() const { return role == Role::kVertical; }
};

inline bool Eligible(int room, int id) {
  return (room == 0x64 && (id == 0x41 || id == 0x43)) ||
         (room == 0x14a && id >= 0x41 && id <= 0x43);
}

inline const char* RoleName(Role role) {
  switch (role) {
    case Role::kUpper:
      return "Upper patrol";
    case Role::kLower:
      return "Lower patrol";
    case Role::kWarden:
      return "Warden";
    case Role::kHorizontal:
      return "East-west patrol";
    case Role::kVertical:
      return "North-south patrol";
    default:
      return "No patrol";
  }
}

inline int SavedSubtype(Role role, bool short_span) {
  if (role == Role::kWarden)
    return 0x13;
  if (role == Role::kUpper)
    return short_span ? 0x13 : 0x11;
  if (role == Role::kLower)
    return short_span ? 0x14 : 0x12;
  return 0;
}

// Input positions are saved 16 px sprite units. All subsequent geometry is
// room-local pixels in the coordinate system used by the guard's origin.
inline Guard Resolve(int room, int id, int subtype, int x, int y, int slot,
                     int layer = 0) {
  const Point spawn{x * 16, y * 16};
  Guard g{room,  Role::kOrdinary, spawn,         spawn,
          false, false,           Facing::kEast, layer};
  if (!Eligible(room, id))
    return g;
  if (room == 0x14a) {
    if (subtype != 0)
      return g;
    if (id == 0x41) {
      g.role = Role::kHorizontal;
      g.facing = (slot & 1) ? Facing::kWest : Facing::kEast;
    } else if (id == 0x42) {
      g.role = Role::kVertical;
      g.facing = (slot & 1) ? Facing::kNorth : Facing::kSouth;
    } else {
      g.role = Role::kWarden;
    }
  } else if (id == 0x43) {
    if (subtype == 0x13 || (!subtype && x == 15 && y == 26))
      g.role = Role::kWarden;
  } else if (subtype == 0x11 || subtype == 0x13) {
    g.role = Role::kUpper;
    g.short_span = subtype == 0x13;
  } else if (subtype == 0x12 || subtype == 0x14) {
    g.role = Role::kLower;
    g.short_span = subtype == 0x14;
  } else if (!subtype && x == 15 && y == 6) {
    g.role = Role::kUpper;
    g.start.y = 128;
  } else if (!subtype && x == 8 && y == 22) {
    g.role = Role::kLower;
    g.start.y = 376;
  }
  g.legacy = room == 0x64 && !subtype && g.role != Role::kOrdinary;
  if (g.role == Role::kWarden)
    g.facing = Facing::kNorth;
  return g;
}

inline int MovedSubtype(int room, int id, int subtype, int x, int y, int next_x,
                        int next_y) {
  if (room != 0x64 || subtype != 0 || (x == next_x && y == next_y))
    return subtype;
  return SavedSubtype(Resolve(room, id, subtype, x, y, 0).role, false);
}

inline bool InBand(const Guard& g, Point p) {
  if (p.x < 0 || p.y < 0 || p.x >= 512 || p.y >= 512)
    return false;
  if (g.room == 0x14a)
    return true;
  if (p.x < 48 || p.x > 463)
    return false;
  return g.role == Role::kUpper ? p.y >= 48 && p.y <= 207
                                : p.y >= 304 && p.y <= 495;
}

inline bool InDoor(int room, Point p) {
  return room == 0x64 ? p.x >= 444 : p.y >= 440;
}

inline bool ValidStart(const Guard& g) {
  // Off-band Y suppresses sight in $64 but does not suppress patrol steps.
  if (g.role == Role::kOrdinary)
    return false;
  if (g.room == 0x64)
    return g.start.x >= 48 && g.start.x <= 432;
  if (g.role == Role::kHorizontal)
    return g.start.x >= 40 && g.start.x <= 447;
  if (g.vertical())
    return g.start.y >= 56 && g.start.y <= 423;
  return true;
}

using Attributes = std::span<const uint8_t>;

inline uint8_t Sample(Attributes map, Point p) {
  // $7F2000 COLMAPA, where both source coordinates are masked to 9 bits.
  return map[((p.y & 511) >> 3) * 64 + ((p.x & 511) >> 3)];
}

inline bool ClearSight(uint8_t attr) {
  return attr == 0 || attr == 9 || attr == 10 || attr == 0x64 || attr == 0x65;
}

inline Point Midpoint(Point a, Point b) {
  return {(a.x + b.x) / 2, (a.y + b.y) / 2};
}

enum class SightRule { kThreeSamples, kStepped };

struct SightProfile {
  int reach, near_half = 24, far_half = 28;
  Facing facing;
  bool operator==(const SightProfile&) const = default;
};

inline SightProfile CurrentSight(const Guard& g) {
  return {g.role == Role::kWarden ? 88 : 80, 24, 28, g.facing};
}

inline Detection DetectProfile(const Guard& g, Point origin, Point link,
                               Attributes map, int link_layer, SightRule rule,
                               const SightProfile& profile) {
  const auto facing = profile.facing;
  if (link_layer != g.layer || g.role == Role::kOrdinary || !InBand(g, origin))
    return Detection::kOutside;
  if (InDoor(g.room, link))
    return Detection::kDoor;
  if (!InBand(g, link))
    return Detection::kOutside;
  const int dx = link.x - origin.x, dy = link.y - origin.y;
  const bool contact = std::abs(dx) <= 18 && std::abs(dy) <= 20;
  if (contact && rule == SightRule::kThreeSamples)
    return Detection::kContact;
  if (!contact) {
    const bool horizontal = facing == Facing::kEast || facing == Facing::kWest;
    int forward = horizontal ? dx : dy;
    if (facing == Facing::kWest || facing == Facing::kNorth)
      forward = -forward;
    if (forward < 0 || forward > profile.reach ||
        std::abs(horizontal ? dy : dx) >
            (forward <= 24 ? profile.near_half : profile.far_half))
      return Detection::kOutside;
  }
  if (map.size() < 4096)
    return Detection::kUnknown;
  if (rule == SightRule::kStepped) {
    // Beta's CheckLOS advances before sampling. Keep 12.4 precision until
    // indexing the room. Contact must clear cover too.
    const int step = std::abs(dx) <= 32 && std::abs(dy) <= 32 ? 2 : 1;
    for (int i = step; i < 16; i += step) {
      const Point probe{origin.x + 8 + ((dx * i) >> 4),
                        origin.y + 12 + ((dy * i) >> 4)};
      if (!ClearSight(Sample(map, probe)))
        return Detection::kHidden;
    }
    return contact ? Detection::kContact : Detection::kSight;
  }
  // D3Prison_CheckLOS computes the midpoint first, then halves each side.
  // Its integer truncation matters close to tile boundaries.
  const Point mid = Midpoint(origin, link);
  for (Point p : {mid, Midpoint(origin, mid), Midpoint(mid, link)}) {
    if (!ClearSight(Sample(map, {p.x + 8, p.y + 12})))
      return Detection::kHidden;
  }
  return Detection::kSight;
}

inline Detection Detect(const Guard& g, Point origin, Facing facing, Point link,
                        Attributes map, int link_layer = 0,
                        SightRule rule = SightRule::kThreeSamples) {
  auto current = CurrentSight(g);
  current.facing = facing;
  return DetectProfile(g, origin, link, map, link_layer, rule, current);
}

struct Span {
  int min, max;     // Authored endpoints before collision.
  int first, last;  // Actual turns on the static map.
  bool known;
};

inline Span Travel(const Guard& g, Attributes map) {
  const int anchor = g.vertical() ? g.start.y : g.start.x;
  if (!g.mobile() || !ValidStart(g))
    return {anchor, anchor, anchor, anchor, false};
  if (g.legacy) {
    // Original $64 patrols do not probe walls while walking.
    const bool upper = g.role == Role::kUpper;
    return {upper ? 64 : 128, upper ? 384 : 432, upper ? 64 : 128,
            upper ? 384 : 432, true};
  }
  int low = g.vertical() ? 56 : 40;
  int high = g.vertical() ? 423 : 447;
  if (g.editable_span()) {
    const int radius = g.short_span ? 64 : 160;
    low = std::max(48, anchor - radius);
    high = std::min(432, anchor + radius);
  }
  if (map.size() < 4096)
    return {low, high, anchor, anchor, false};
  auto stop = [&](int pos, int step, int limit) {
    while (pos != limit) {
      const Point probe =
          g.vertical()
              ? Point{g.start.x + 8, pos + step + (step > 0 ? 20 : 4)}
              : Point{pos + step + (step > 0 ? 14 : -2), g.start.y + 12};
      const auto attr = Sample(map, probe);
      if (attr != 0 && attr != 9)
        break;
      pos += step;
    }
    return pos;
  };
  // Walk in initial facing first, then turn back from there. A spawn at
  // the edge of a wall can walk out but its return probe turns short.
  if (g.facing == Facing::kWest || g.facing == Facing::kNorth) {
    const int first = stop(anchor, -1, low);
    return {low, high, first, stop(first, 1, high), true};
  }
  const int last = stop(anchor, 1, high);
  return {low, high, stop(last, -1, low), last, true};
}

inline int LongRadius(int anchor, bool east) {
  return std::min(160, east ? 432 - anchor : anchor - 48);
}

inline bool ShortSpanForHandle(int anchor, int endpoint, bool east) {
  // Snap to whichever endpoint is closer on the grabbed side. Near the
  // corridor edge the long choice may be considerably less than ten tiles.
  const int radius = east ? endpoint - anchor : anchor - endpoint;
  return radius * 2 < 64 + LongRadius(anchor, east);
}

// Underworld_LoadSingleSprite ($09C327) cancels the slot increment for
// overlords and hidden key markers. The latter have already been folded
// into their carriers by Room::LoadSprites. Defeated actors keep their slots.
template <class Sprites>
inline int RuntimeSlot(const Sprites& sprites, size_t index) {
  int slot = 0;
  for (size_t i = 0; i < index && i < sprites.size(); ++i) {
    if (sprites[i].id() == 0xe4 || (sprites[i].subtype() & 7) != 7)
      ++slot;
  }
  return slot;
}

// ---- Roster delta: what a replacement or deletion does to guard jobs. ----
// A guard's job comes from its id, saved subtype, tile and (in $14A) its
// runtime slot, so changing one actor can retag it or turn its neighbours.
struct Actor {
  int type = 0, sub = 0, x = 0, y = 0, layer = 0;
  int id() const { return type; }
  int subtype() const { return sub; }
  bool operator==(const Actor&) const = default;
};

struct Job {
  Role role = Role::kOrdinary;
  Facing facing = Facing::kEast;
  bool short_span = false;
  bool operator==(const Job&) const = default;
};

struct JobChange {
  size_t index = 0;  // position in the roster BEFORE the edit
  Point tile{0, 0};  // saved sprite tile of that actor
  Job from, to;
  bool edited = false;  // the replaced actor itself, not a survivor
  bool from_legacy = false;
  bool to_legacy = false;
};

inline const char* GuardChangeFacingName(Facing f) {
  switch (f) {
    case Facing::kEast:
      return "east";
    case Facing::kWest:
      return "west";
    case Facing::kSouth:
      return "south";
    default:
      return "north";
  }
}

// "East-west patrol, facing west" / "No patrol".
inline std::string JobText(const Job& job) {
  std::string out = RoleName(job.role);
  if (job.role == Role::kHorizontal || job.role == Role::kVertical) {
    out += ", facing ";
    out += GuardChangeFacingName(job.facing);
  }
  return out;
}

inline Job JobOf(int room, std::span<const Actor> roster, size_t i) {
  const Actor& a = roster[i];
  const Guard g =
      Resolve(room, a.type, a.sub, a.x, a.y, RuntimeSlot(roster, i), a.layer);
  Job job{g.role, g.facing, g.short_span};
  if (g.role == Role::kOrdinary)
    job = {};
  return job;
}

// Compare every actor that survives `after` against its job `before`.
// `after_of[i]` is the index in `after` for before-actor i, or npos if the
// actor was removed. Removed actors are not reported: deleting a guard is the
// request itself; what matters is who else changes.
inline std::vector<JobChange> RosterDelta(int room,
                                          std::span<const Actor> before,
                                          std::span<const Actor> after,
                                          const std::vector<size_t>& after_of,
                                          std::optional<size_t> edited) {
  std::vector<JobChange> out;
  if (room != 0x64 && room != 0x14a)
    return out;
  for (size_t i = 0; i < before.size() && i < after_of.size(); ++i) {
    if (after_of[i] >= after.size())
      continue;
    const Job from = JobOf(room, before, i);
    const Job to = JobOf(room, after, after_of[i]);
    if (from == to)
      continue;
    out.push_back({i,
                   {before[i].x, before[i].y},
                   from,
                   to,
                   edited && *edited == i,
                   room == 0x64 && before[i].sub == 0,
                   room == 0x64 && after[after_of[i]].sub == 0});
  }
  return out;
}

inline std::vector<JobChange> ReplacementDelta(int room,
                                               std::span<const Actor> roster,
                                               size_t index,
                                               const Actor& next) {
  if (index >= roster.size())
    return {};
  std::vector<Actor> after(roster.begin(), roster.end());
  after[index] = next;
  std::vector<size_t> map(roster.size());
  for (size_t i = 0; i < map.size(); ++i)
    map[i] = i;
  return RosterDelta(room, roster, after, map, index);
}

inline std::vector<JobChange> DeletionDelta(int room,
                                            std::span<const Actor> roster,
                                            size_t index) {
  if (index >= roster.size())
    return {};
  std::vector<Actor> after(roster.begin(), roster.end());
  after.erase(after.begin() + index);
  std::vector<size_t> map(roster.size());
  for (size_t i = 0; i < map.size(); ++i)
    map[i] = i == index ? static_cast<size_t>(-1) : (i < index ? i : i - 1);
  return RosterDelta(room, roster, after, map, std::nullopt);
}

// One line per change, e.g. "Guard at (15, 6): Upper patrol -> No patrol".
inline std::string DescribeChange(const JobChange& c) {
  const std::string prefix = "Guard at (" + std::to_string(c.tile.x) + ", " +
                             std::to_string(c.tile.y) + "): ";
  if (c.from.role == c.to.role && c.from.short_span != c.to.short_span) {
    const auto span = [](const Job& job, bool legacy) {
      if (legacy)
        return "original route";
      return job.short_span ? "4 tiles" : "10 tiles";
    };
    return prefix + RoleName(c.from.role) + ", " + span(c.from, c.from_legacy) +
           " -> " + span(c.to, c.to_legacy);
  }
  return prefix + JobText(c.from) + " -> " + JobText(c.to);
}

enum class Phase { kStart, kOutbound, kReverse, kFirstTurn, kLastTurn };

inline void PreviewPose(Guard& g, const Span& span, Phase phase) {
  if (phase == Phase::kStart)
    return;
  if (g.role == Role::kWarden) {
    if (phase == Phase::kOutbound)
      g.facing = Facing::kEast;
    if (phase == Phase::kReverse)
      g.facing = Facing::kWest;
    return;
  }
  if (!g.mobile())
    return;
  const bool turn = phase == Phase::kFirstTurn || phase == Phase::kLastTurn;
  if (turn && !span.known)
    return;
  const bool positive = phase == Phase::kFirstTurn || phase == Phase::kOutbound;
  g.facing = g.vertical() ? (positive ? Facing::kSouth : Facing::kNorth)
                          : (positive ? Facing::kEast : Facing::kWest);
  if (turn) {
    (g.vertical() ? g.start.y : g.start.x) = positive ? span.first : span.last;
  }
}

}  // namespace yaze::editor::castle_guard

#endif  // YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_PREVIEW_H_
