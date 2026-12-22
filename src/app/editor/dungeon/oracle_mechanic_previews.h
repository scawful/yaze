#ifndef YAZE_APP_EDITOR_DUNGEON_ORACLE_MECHANIC_PREVIEWS_H_
#define YAZE_APP_EDITOR_DUNGEON_ORACLE_MECHANIC_PREVIEWS_H_

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"

namespace yaze::editor::oracle_mechanics {

struct Rect {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
  bool Contains(int x, int y) const {
    return x >= left && x < right && y >= top && y < bottom;
  }
};

struct MechanicMarker {
  Rect rect{};
  std::string label;
  std::string note;
  bool is_trigger = false;
  bool is_warning = false;
};

// Shared view-local preview toggle (never writes ROM, collision, or SRAM).
struct OverlayState {
  bool show_room_mechanics = false;
  bool show_gust_guide = false;
  int gust_tier = 1;  // 1=40px, 2=60px, 3=80px (Items/gust_jar.asm:7)
  int gust_dir = 1;   // 0=N, 1=S, 2=W, 3=E
};

// Roc's Cape frame budgets straight from Items/rocs_cape.asm:7,26-27.
inline constexpr int kRocsCapeFlipFrames = 29;
inline constexpr int kRocsCapeBaseFrames = 34;
inline constexpr int kRocsCapeBoostFrames = 52;

inline constexpr bool IsGlaciaGateRoom(int room_id) {
  return room_id == 0x00BB || room_id == 0x00CC || room_id == 0x00DC ||
         room_id == 0x012F;
}

inline constexpr bool IsShipSomariaRoom(int room_id) {
  return room_id == 0x00C3;
}

inline constexpr bool SupportsRoomOverlay(int room_id) {
  return IsGlaciaGateRoom(room_id) || IsShipSomariaRoom(room_id);
}

inline OverlayState& GetSharedOverlayState() {
  static OverlayState state;
  return state;
}

inline Rect TileRect(int tx0, int ty0, int tx1_incl, int ty1_incl) {
  return Rect{tx0 * 8, ty0 * 8, (tx1_incl + 1) * 8, (ty1_incl + 1) * 8};
}

// Dread Galleon (D7) Room $00C3 persistent Somaria teach plate
// (Dungeons/ship_c3_somaria_chest.asm:25-34,122-142).
struct ShipC3Status {
  bool plate_cells_ok = false;
  bool tags_ok = false;
  std::vector<std::string> warnings;
};

inline ShipC3Status InspectShipC3Plate(std::span<const uint8_t> map, int tag1,
                                       int tag2) {
  ShipC3Status status;
  status.tags_ok = (tag1 == 0 && tag2 == 0);
  if (!status.tags_ok) {
    status.warnings.push_back(absl::StrFormat(
        "Room $0C3 requires tag1=0, tag2=0 (got $%02X/$%02X; $24 is reserved "
        "for shutter doors)",
        tag1, tag2));
  }
  status.plate_cells_ok = true;
  if (map.size() < 4096) {
    status.plate_cells_ok = false;
    status.warnings.push_back("Upper collision unavailable for plate check");
    return status;
  }
  constexpr struct {
    int x, y;
  } kCells[4] = {{15, 16}, {16, 16}, {15, 17}, {16, 17}};
  for (const auto& c : kCells) {
    const uint8_t attr = map[c.y * 64 + c.x];
    if (attr != 0x24) {
      status.plate_cells_ok = false;
      status.warnings.push_back(absl::StrFormat(
          "Plate cell (%d,%d) is $%02X (expected $24)", c.x, c.y, attr));
    }
  }
  return status;
}

inline std::vector<MechanicMarker> ShipC3Markers(bool plate_ok, bool tags_ok) {
  std::vector<MechanicMarker> markers;
  markers.push_back({
      .rect = TileRect(15, 16, 16, 17),
      .label = plate_ok ? "Somaria plate ($24)" : "Plate attr != $24",
      .note = "Requires grounded Ancilla2C Somaria cube on (15,16)..(16,17)",
      .is_trigger = true,
      .is_warning = !plate_ok || !tags_ok,
  });
  markers.push_back({
      .rect = Rect{0x74, 0x7C, 0x8C, 0x94},
      .label = "Cube center [$74..$8C x $7C..$94]",
      .note = "Exact ASM center check in ship_c3_somaria_chest.asm:138-142",
      .is_trigger = true,
      .is_warning = !plate_ok,
  });
  markers.push_back({
      .rect = TileRect(20, 17, 21, 18),
      .label = "Chest reveal ($0017 PoH)",
      .note = "Reveals Piece of Heart chest at Tile8 (20,17) on solve",
      .is_trigger = false,
      .is_warning = !tags_ok,
  });
  return markers;
}

// Glacia Estate (D5) room-load gate geometry
// (Dungeons/glacia_proto_gates.asm:9-16,49-75,104-127).
inline std::vector<MechanicMarker> GlaciaGateMarkers(int room_id, int tag1,
                                                     int tag2) {
  std::vector<MechanicMarker> markers;
  const bool has_tag39 = (tag1 == 0x39 || tag2 == 0x39);
  if (room_id == 0x00BB) {
    markers.push_back({
        .rect = TileRect(14, 53, 17, 53),
        .label = "Curb seal (unsolved)",
        .note = "Stamped from (12,53) while $00BB is unsolved",
        .is_trigger = false,
        .is_warning = !has_tag39,
    });
    markers.push_back({
        .rect = TileRect(20, 50, 21, 51),
        .label = has_tag39 ? "Latch $011F (type $3B)" : "Needs tag $39",
        .note = "Marks $00BB solved and opens [14..17, 53]",
        .is_trigger = true,
        .is_warning = !has_tag39,
    });
  } else if (room_id == 0x00CC) {
    markers.push_back({
        .rect = TileRect(46, 36, 49, 43),
        .label = "Floor restore (solved)",
        .note = "Copies diamond stone from (42..43, 44..45) when solved",
        .is_trigger = false,
        .is_warning = !has_tag39,
    });
    markers.push_back({
        .rect = TileRect(51, 46, 52, 47),
        .label = has_tag39 ? "Brazier ($0540/$8000)" : "Needs tag $39",
        .note = "Lighting brazier marks $00CC solved",
        .is_trigger = true,
        .is_warning = !has_tag39,
    });
  } else if (room_id == 0x00DC) {
    markers.push_back({
        .rect = TileRect(44, 36, 45, 39),
        .label = "Crate seal ($00AF unsolved)",
        .note = "0x005E crates stamped from (30,43) until $00AF solved",
        .is_trigger = false,
        .is_warning = false,
    });
    markers.push_back({
        .rect = TileRect(52, 36, 55, 39),
        .label = "Wall seal over stair 0x0139",
        .note = "Copies north wall (48..51, 6..9) until $00AF solved",
        .is_trigger = false,
        .is_warning = false,
    });
  } else if (room_id == 0x012F) {
    markers.push_back({
        .rect = TileRect(14, 36, 15, 37),
        .label = has_tag39 ? "N6 gate ($0642 & $8000)" : "Needs tag $39",
        .note = "Option B1 AND-gate opens N6 (14,36) 0x38",
        .is_trigger = true,
        .is_warning = !has_tag39,
    });
  }
  return markers;
}

// 16x16px Ice Block ($D5) slide trace matching Sprites/Objects/ice_block.asm:
//   - Steps/snaps on the 8px (1 Tile8) grid (`IceBlock_StopAtWall` AND #$F8).
//   - Stops when the block's center hits switch tiles ($23, $24, $25, $3B).
//   - Stops flush against solid collision (attr != 0x00) or sibling $D5/$1C
//     rects passed in `blockers` (room-pixel coordinates).
struct IceSlideResult {
  int stop_tx = 0;
  int stop_ty = 0;
  int steps = 0;  // 8px Tile8 steps moved.
  bool blocked_immediately = false;
  bool hit_bounds = false;
  bool stopped_on_switch = false;
  bool stopped_on_blocker = false;
};

inline bool IsIceBlockSwitchTile(uint8_t attr) {
  return attr == 0x23 || attr == 0x24 || attr == 0x25 || attr == 0x3B;
}

inline IceSlideResult TraceIceSlide(std::span<const uint8_t> map, int start_tx,
                                    int start_ty, int dx, int dy,
                                    std::span<const Rect> blockers = {}) {
  IceSlideResult out{start_tx, start_ty, 0, false, false, false, false};
  if (map.size() < 4096 || (dx == 0 && dy == 0)) {
    out.blocked_immediately = true;
    return out;
  }
  const auto hits_blocker = [&](int tx, int ty) {
    const Rect box{tx * 8, ty * 8, tx * 8 + 16, ty * 8 + 16};
    for (const auto& b : blockers) {
      if (box.left < b.right && box.right > b.left && box.top < b.bottom &&
          box.bottom > b.top) {
        return true;
      }
    }
    return false;
  };
  const auto clear_2x2 = [&](int tx, int ty) {
    if (tx < 0 || ty < 0 || tx > 62 || ty > 62) {
      return false;
    }
    for (int ry = 0; ry < 2; ++ry) {
      for (int rx = 0; rx < 2; ++rx) {
        const uint8_t attr = map[(ty + ry) * 64 + (tx + rx)];
        if (attr != 0x00 && !IsIceBlockSwitchTile(attr)) {
          return false;
        }
      }
    }
    return true;
  };
  const auto hits_switch_center = [&](int tx, int ty) {
    // Center of 16x16 block at (tx*8 + 8, ty*8 + 8) -> Tile8 (tx+1, ty+1).
    if (tx + 1 < 0 || tx + 1 >= 64 || ty + 1 < 0 || ty + 1 >= 64) {
      return false;
    }
    return IsIceBlockSwitchTile(map[(ty + 1) * 64 + (tx + 1)]);
  };
  int tx = start_tx;
  int ty = start_ty;
  for (int i = 0; i < 64; ++i) {
    const int nx = tx + dx;
    const int ny = ty + dy;
    if (nx < 0 || ny < 0 || nx > 62 || ny > 62) {
      out.hit_bounds = true;
      break;
    }
    if (hits_blocker(nx, ny)) {
      out.stopped_on_blocker = true;
      break;
    }
    if (!clear_2x2(nx, ny)) {
      break;
    }
    tx = nx;
    ty = ny;
    ++out.steps;
    if (hits_switch_center(tx, ty)) {
      out.stopped_on_switch = true;
      break;
    }
  }
  out.stop_tx = tx;
  out.stop_ty = ty;
  out.blocked_immediately = (out.steps == 0);
  return out;
}

// Gust Jar 3-tier reach guide straight from Items/gust_jar.asm:7
// (40/60/80 px reach). `dir`: 0=N, 1=S, 2=W, 3=E.
inline constexpr int GustJarReachPx(int tier) {
  return tier <= 1 ? 40 : (tier == 2 ? 60 : 80);
}

inline Rect GustJarReachRect(int link_x, int link_y, int tier, int dir) {
  const int reach = GustJarReachPx(tier);
  const int cx = link_x + 8;
  const int cy = link_y + 8;
  const int half_w = 16;  // Visual envelope around Link's nozzle.
  switch (dir) {
    case 0:
      return Rect{cx - half_w, cy - reach, cx + half_w, cy};
    case 1:
      return Rect{cx - half_w, cy, cx + half_w, cy + reach};
    case 2:
      return Rect{cx - reach, cy - half_w, cx, cy + half_w};
    default:
      return Rect{cx, cy - half_w, cx + reach, cy + half_w};
  }
}

}  // namespace yaze::editor::oracle_mechanics

#endif  // YAZE_APP_EDITOR_DUNGEON_ORACLE_MECHANIC_PREVIEWS_H_
