#include "zelda3/dungeon/dungeon_path_audit.h"
#include "zelda3/dungeon/dungeon_kit_route.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/types/snes_palette.h"
#include "rom/rom.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/door_position.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/game_tilemap_comparison.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/dungeon/track_collision_generator.h"
#include "zelda3/game_data.h"

namespace yaze::zelda3 {
namespace {

constexpr int kGrid = 64;
constexpr int kGridCells = kGrid * kGrid;
// States per room: 0..4095 upper foot, 4096..8191 lower foot, 8192..12287 cart.
constexpr int kStatesPerRoom = 3 * kGridCells;
constexpr int kLowerOffset = kGridCells;
constexpr int kCartOffset = 2 * kGridCells;

constexpr int kDirN = 0;
constexpr int kDirS = 1;
constexpr int kDirW = 2;
constexpr int kDirE = 3;

struct DirDelta {
  int dir;
  uint8_t mc_dir;
  int dx;
  int dy;
  const char* name;
};

constexpr std::array<DirDelta, 4> kDirs = {{
    {kDirN, kMinecartDirNorth, 0, -1, "north"},
    {kDirS, kMinecartDirSouth, 0, 1, "south"},
    {kDirW, kMinecartDirWest, -1, 0, "west"},
    {kDirE, kMinecartDirEast, 1, 0, "east"},
}};

int OppositeDir(int dir) {
  return dir ^ 1;
}

uint8_t DoorDirToMinecartDir(int dir) {
  switch (dir) {
    case kDirN:
      return kMinecartDirNorth;
    case kDirS:
      return kMinecartDirSouth;
    case kDirW:
      return kMinecartDirWest;
    case kDirE:
      return kMinecartDirEast;
    default:
      return kMinecartDirNone;
  }
}

const char* DirShortName(int dir) {
  switch (dir) {
    case kDirN:
      return "N";
    case kDirS:
      return "S";
    case kDirW:
      return "W";
    case kDirE:
      return "E";
    default:
      return "?";
  }
}

bool InBounds(int x, int y) {
  return x >= 0 && x < kGrid && y >= 0 && y < kGrid;
}

bool InFootBounds(int x, int y) {
  return x >= 0 && x <= kGrid - 2 && y >= 0 && y <= kGrid - 2;
}

// The outer two rows/columns of the 64x64 grid. Their cells are often attr
// 0x00 (nothing drawn outside the walls), but in game Link reaching the room
// edge starts a transition, so Link never walks along that ring. A 2x2
// footprint touching a band may be entered or left across the edge (border
// seams, open doorways) but not moved along it.
constexpr int kEdgeBand = 2;

bool FootprintInLowBand(int v) {
  return v < kEdgeBand;
}
bool FootprintInHighBand(int v) {
  return v + 1 >= kGrid - kEdgeBand;
}

// True when a step (walk or jump) from footprint (x,y) to (nx,ny) moves along
// an edge band, i.e. both footprints touch the same band and the step has a
// component parallel to it.
bool StepRunsAlongEdge(int x, int y, int nx, int ny) {
  if (nx != x && ((FootprintInLowBand(y) && FootprintInLowBand(ny)) ||
                  (FootprintInHighBand(y) && FootprintInHighBand(ny)))) {
    return true;
  }
  if (ny != y && ((FootprintInLowBand(x) && FootprintInLowBand(nx)) ||
                  (FootprintInHighBand(x) && FootprintInHighBand(nx)))) {
    return true;
  }
  return false;
}

uint8_t RawDoorType(const Room::Door& door) {
  const uint8_t t = static_cast<uint8_t>(door.type);
  if (t == 0 && door.byte2 != 0) {
    return door.byte2;
  }
  return t;
}

bool IsOuterDoorPosition(int direction, int position) {
  if (position < 0 || position >= 12) {
    return false;
  }
  return (direction == kDirN || direction == kDirW) ? position < 6
                                                    : position >= 6;
}

bool IsLowerLayerDoorType(uint8_t raw_type) {
  switch (static_cast<DoorType>(raw_type)) {
    case DoorType::NormalDoorLower:
    case DoorType::ExitLower:
    case DoorType::UnusedCaveExit:
    case DoorType::FancyDungeonExitLower:
    case DoorType::LitCaveExitLower:
    case DoorType::SmallKeyStairsUpLower:
    case DoorType::SmallKeyStairsDownLower:
    case DoorType::NormalDoorOneSidedShutter:
    case DoorType::DoubleSidedShutterLower:
    case DoorType::BottomShutterLower:
    case DoorType::TopShutterLower:
      return true;
    default:
      return false;
  }
}

// True if a door allows walking through immediately without a key/switch/cart.
bool IsImmediatelyOpenFootDoor(uint8_t raw_type, int direction) {
  if (raw_type == kOosdMinecartPortalOpenDoorType) {
    return true;
  }
  if (raw_type == kOosdMinecartPortalShutterDoorType) {
    return false;
  }
  switch (static_cast<DoorType>(raw_type)) {
    case DoorType::NormalDoor:
    case DoorType::NormalDoorLower:
    case DoorType::ExitLower:
    case DoorType::UnusedCaveExit:
    case DoorType::WaterfallDoor:
    case DoorType::FancyDungeonExit:
    case DoorType::FancyDungeonExitLower:
    case DoorType::CaveExit:
    case DoorType::LitCaveExitLower:
    case DoorType::ExitMarker:
    case DoorType::CurtainDoor:
    case DoorType::NormalDoorOneSidedShutter:
    case DoorType::ExplicitRoomDoor:
      return true;
    case DoorType::BottomSidedShutter:
    case DoorType::BottomShutterLower:
      // Open from S/E side, closed from N/W side (room_collision.cc:545-595).
      return direction == kDirS || direction == kDirE;
    case DoorType::TopSidedShutter:
    case DoorType::TopShutterLower:
      // Open from N/W side, closed from S/E side.
      return direction == kDirN || direction == kDirW;
    default:
      return false;
  }
}

bool IsPitVisualTrackObject(int id, int subtype) {
  if (id == 0x31) {
    return (subtype >= 0 && subtype <= 5) || subtype == 14;
  }
  if (id == 0x32) {
    return subtype >= 7 && subtype <= 10;
  }
  return id == 0x57 || id == 0x58;
}

bool IsHeaderStairObjectId(int id) {
  return id == 0x12D || id == 0x12E || id == 0x12F ||
         (id >= 0x138 && id <= 0x13B) || (id >= 0xF9E && id <= 0xFA1) ||
         (id >= 0xFA6 && id <= 0xFA9);
}

bool IsChestObjectId(int id) {
  return id == 0xF99 || id == 0xFB1;
}

bool IsLayerTransitionAttr(uint8_t attr) {
  if (attr >= 0x1D && attr <= 0x1F) {
    return true;  // North multi-layer / merged stairs
  }
  if (attr >= 0x3D && attr <= 0x3F) {
    return true;  // South multi-layer / merged stairs
  }
  if (attr >= 0x90 && attr <= 0xAF) {
    return true;  // Layer / dungeon toggle doorway
  }
  return false;
}

// Classifies a single tile attribute for foot walkability vs Feather-jumpable
// hazard vs tall solid obstacle.
enum class TerrainKind : uint8_t {
  kWalkable = 0,
  kJumpableHazard = 1,  // Pit (0x20), deep water (0x08/0x09), low peg
  kSolid = 2,           // Walls, blocks, statues, closed shutters/doors
};

TerrainKind ClassifyTerrainAttr(uint8_t attr) {
  if (attr == 0x20 || attr == 0x08 || attr == 0x09) {
    return TerrainKind::kJumpableHazard;
  }
  // Crystal pegs at dungeon entry ($7EC172 == 0):
  // - 0x66 (Crystal peg down / Orange 0x00B9) starts lowered -> walkable.
  // - 0x67 (Crystal peg up / Blue 0x00B8) starts raised -> low obstacle
  //   blocked on foot and jumpable only within feather_span_tiles.
  if (attr == 0x66) {
    return TerrainKind::kWalkable;
  }
  if (attr == 0x67) {
    return TerrainKind::kJumpableHazard;
  }
  // Solid walls, diagonal slopes, blocks, statues, boulders, pots, torches,
  // chests, closed/locked doors.
  if (IsSolidMinecartBumperTileAttribute(attr)) {
    return TerrainKind::kSolid;
  }
  // Diagonal / angled wall ranges not already covered.
  if (attr >= 0x14 && attr <= 0x17) {
    return TerrainKind::kSolid;
  }
  // Stairs, open doorways, toggle doorways, floor variants, conveyors.
  return TerrainKind::kWalkable;
}

struct TrackPieceBox {
  int x = 0;
  int y = 0;
  int w = 2;
  int h = 2;
  uint8_t ports = kMinecartDirNone;
  bool is_pit_track = false;

  bool Contains(int cx, int cy) const {
    return cx >= x && cx < x + w && cy >= y && cy < y + h;
  }
};

struct DoorSpec {
  size_t index = 0;
  uint8_t raw_type = 0;
  int direction = 0;
  int position = 0;
  bool is_outer = false;
  int target = -1;
  bool grid_crossing = false;
  int anchor_x = 0;
  int anchor_y = 0;
  // Exact aperture bounds along the door's opening axis (2 tiles wide).
  int ap_x0 = 0;
  int ap_x1 = 0;  // inclusive
  int ap_y0 = 0;
  int ap_y1 = 0;  // inclusive
  int layer = 0;
  bool is_minecart_portal = false;
  bool is_minecart_shutter = false;
};

struct CartDoorBridge {
  int from_room_idx = -1;
  int from_x = -1;
  int from_y = -1;
  int to_room_idx = -1;
  int to_x = -1;
  int to_y = -1;
  bool bidirectional = true;
  bool crosses_shutter = false;
};

struct FootPortalEdge {
  int from_room_idx = -1;
  int from_layer = 0;
  int from_x = -1;
  int from_y = -1;
  int to_room_idx = -1;
  int to_layer = 0;
  int to_x = -1;
  int to_y = -1;
  bool bidirectional = true;
  std::string mode;
};

struct PreparedRoom {
  int room_id = 0;
  bool has_collision_maps = false;
  // Effective terrain for foot/feather on upper (0) and lower (1) layers.
  std::array<TerrainKind, kGridCells> terrain_upper{};
  std::array<TerrainKind, kGridCells> terrain_lower{};
  std::array<uint8_t, kGridCells> attr_upper{};
  std::array<uint8_t, kGridCells> attr_lower{};
  // Effective minecart rail collision tile ($B0..$BE, $D0..$D3; 0 otherwise).
  std::array<uint8_t, kGridCells> rail{};
  // Effective rideable directional port mask per cell: collision ports where
  // custom collision / resizable tracks exist, plus straight-run coasting ports
  // from visual track pieces (0x31/0x32/0x57-0x5A) where custom collision is
  // intentionally sparse (matching Oracle's minecart.asm runtime physics).
  std::array<uint8_t, kGridCells> rail_ports{};
  std::array<bool, kGridCells> rail_over_hazard{};
  std::vector<TrackPieceBox> visual_pieces;
  std::vector<DoorSpec> doors;
  std::vector<DungeonPathPortal> portals;
  // Per-cell cached 2x2 Link walkability on layer 0 and layer 1.
  std::array<bool, kGridCells> foot_ok_upper{};
  std::array<bool, kGridCells> foot_ok_lower{};
  // Intra-room cart door bridges (e.g. inner 0x80/0x81 doors).
  std::vector<CartDoorBridge> local_cart_bridges;
  // Intra-room stair/door edges if any.
  std::array<int, 4> stair_targets = {-1, -1, -1, -1};
  int walkable_cells_upper = 0;
  int walkable_cells_lower = 0;
  int pit_cells_upper = 0;
  int rail_cells = 0;
  int stop_tiles = 0;

  bool FootWalkable(int layer, int x, int y) const {
    if (!InFootBounds(x, y)) {
      return false;
    }
    const size_t idx = static_cast<size_t>(y * kGrid + x);
    return layer == 0 ? foot_ok_upper[idx] : foot_ok_lower[idx];
  }

  TerrainKind CellTerrain(int layer, int x, int y) const {
    if (!InBounds(x, y)) {
      return TerrainKind::kSolid;
    }
    const size_t idx = static_cast<size_t>(y * kGrid + x);
    return layer == 0 ? terrain_upper[idx] : terrain_lower[idx];
  }

  uint8_t CellAttr(int layer, int x, int y) const {
    if (!InBounds(x, y)) {
      return 0x01;
    }
    const size_t idx = static_cast<size_t>(y * kGrid + x);
    return layer == 0 ? attr_upper[idx] : attr_lower[idx];
  }

  // True if none of the 4 cells in the 2x2 footprint at (x,y) is solid.
  bool FootprintClearOfSolid(int layer, int x, int y) const {
    if (!InFootBounds(x, y)) {
      return false;
    }
    for (int dy = 0; dy < 2; ++dy) {
      for (int dx = 0; dx < 2; ++dx) {
        if (CellTerrain(layer, x + dx, y + dy) == TerrainKind::kSolid) {
          return false;
        }
      }
    }
    return true;
  }

  // True if any cell of the 2x2 footprint at (x,y) is a jumpable hazard.
  bool FootprintTouchesHazard(int layer, int x, int y) const {
    if (!InFootBounds(x, y)) {
      return false;
    }
    for (int dy = 0; dy < 2; ++dy) {
      for (int dx = 0; dx < 2; ++dx) {
        if (CellTerrain(layer, x + dx, y + dy) ==
            TerrainKind::kJumpableHazard) {
          return true;
        }
      }
    }
    return false;
  }
};

void RecomputeFootWalkable(PreparedRoom& room) {
  room.walkable_cells_upper = 0;
  room.walkable_cells_lower = 0;
  room.pit_cells_upper = 0;
  room.foot_ok_upper.fill(false);
  room.foot_ok_lower.fill(false);

  for (int y = 0; y < kGrid; ++y) {
    for (int x = 0; x < kGrid; ++x) {
      const size_t idx = static_cast<size_t>(y * kGrid + x);
      if (room.terrain_upper[idx] == TerrainKind::kJumpableHazard) {
        ++room.pit_cells_upper;
      }
      if (!InFootBounds(x, y)) {
        continue;
      }
      bool ok_u = true;
      bool ok_l = true;
      for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
          const size_t c = static_cast<size_t>((y + dy) * kGrid + (x + dx));
          if (room.terrain_upper[c] != TerrainKind::kWalkable) {
            ok_u = false;
          }
          if (room.terrain_lower[c] != TerrainKind::kWalkable) {
            ok_l = false;
          }
        }
      }
      room.foot_ok_upper[idx] = ok_u;
      room.foot_ok_lower[idx] = ok_l;
      if (ok_u) {
        ++room.walkable_cells_upper;
      }
      if (ok_l) {
        ++room.walkable_cells_lower;
      }
    }
  }
}

std::optional<std::pair<int, int>> FindNearestWalkableFootprint(
    const PreparedRoom& room, int layer, int cx, int cy, int max_radius,
    int bias_dx = 0, int bias_dy = 0, bool inward_only = false) {
  int best_dist = std::numeric_limits<int>::max();
  std::optional<std::pair<int, int>> best;
  for (int dy = -max_radius; dy <= max_radius; ++dy) {
    for (int dx = -max_radius; dx <= max_radius; ++dx) {
      const int fx = cx + dx;
      const int fy = cy + dy;
      if (!room.FootWalkable(layer, fx, fy)) {
        continue;
      }
      // Prefer footprints in the interior bias direction when equidistant.
      const int manhattan = std::abs(dx) + std::abs(dy);
      const int dot = dx * bias_dx + dy * bias_dy;
      if (inward_only && dot < 0) {
        continue;
      }
      const int score = manhattan * 4 - dot;
      if (score < best_dist) {
        best_dist = score;
        best = {fx, fy};
      }
    }
  }
  return best;
}

// Find a walkable boarding/dismounting apron next to a minecart stop tile.
std::optional<std::pair<int, int>> FindStopBoardingApron(
    const PreparedRoom& room, int sx, int sy) {
  // First check footprints overlapping or immediately adjacent (within 2 tiles
  // to accommodate 2x2 even-anchor visual stations) without crossing solid walls
  // or pits.
  int best_dist = std::numeric_limits<int>::max();
  std::optional<std::pair<int, int>> best;
  for (int fy = std::max(0, sy - 3); fy <= std::min(kGrid - 2, sy + 2); ++fy) {
    for (int fx = std::max(0, sx - 3); fx <= std::min(kGrid - 2, sx + 2);
         ++fx) {
      if (!room.FootWalkable(0, fx, fy)) {
        continue;
      }
      // Distance from 2x2 footprint [fx..fx+1] x [fy..fy+1] to (sx, sy).
      const int dx = (sx < fx) ? (fx - sx) : (sx > fx + 1 ? sx - (fx + 1) : 0);
      const int dy = (sy < fy) ? (fy - sy) : (sy > fy + 1 ? sy - (fy + 1) : 0);
      if (std::max(dx, dy) > 2) {
        continue;
      }
      // Ensure the intermediate tile between footprint and stop isn't a solid
      // wall or pit.
      const int mid_x = (fx + sx) / 2;
      const int mid_y = (fy + sy) / 2;
      if (room.CellTerrain(0, mid_x, mid_y) == TerrainKind::kSolid) {
        continue;
      }
      const int score = dx + dy;
      if (score < best_dist) {
        best_dist = score;
        best = {fx, fy};
      }
    }
  }
  return best;
}

// Check if two rail tiles at (x,y) and (nx,ny) in direction `mc_dir` connect.
bool RailCellsConnect(const PreparedRoom& room, int x, int y, int nx, int ny,
                      uint8_t mc_dir) {
  if (!InBounds(x, y) || !InBounds(nx, ny)) {
    return false;
  }
  const uint8_t ports_a = room.rail_ports[static_cast<size_t>(y * kGrid + x)];
  const uint8_t ports_b = room.rail_ports[static_cast<size_t>(ny * kGrid + nx)];
  if (ports_a == kMinecartDirNone || ports_b == kMinecartDirNone) {
    return false;
  }
  const uint8_t opp = OppositeMinecartDir(mc_dir);
  return (ports_a & mc_dir) != 0 && (ports_b & opp) != 0;
}

// Allow a 2-tile stride across an even-anchored 2x2 visual track piece when
// sparse collision omits the inner half (e.g. CornerBL (8,48) -> (10,48)).
bool RailCellsConnectSparse2(const PreparedRoom& room, int x, int y, int dx,
                             int dy, uint8_t mc_dir) {
  const int mx = x + dx;
  const int my = y + dy;
  const int nx = x + 2 * dx;
  const int ny = y + 2 * dy;
  if (!InBounds(mx, my) || !InBounds(nx, ny)) {
    return false;
  }
  // Only bridge when the middle cell has NO rideable rail port of its own (if
  // it does, normal 1-step handles it) and is covered by a visual piece
  // carrying this axis.
  if (room.rail_ports[static_cast<size_t>(my * kGrid + mx)] !=
      kMinecartDirNone) {
    return false;
  }
  if (!RailCellsConnect(room, x, y, nx, ny, mc_dir)) {
    return false;
  }
  const uint8_t needed_mask = mc_dir | OppositeMinecartDir(mc_dir);
  for (const auto& p : room.visual_pieces) {
    if (p.Contains(mx, my) && (p.ports & needed_mask) != 0 &&
        (p.Contains(x, y) || p.Contains(nx, ny))) {
      return true;
    }
  }
  return false;
}

DoorSpec BuildDoorSpec(size_t index, const Room::Door& door) {
  DoorSpec spec;
  spec.index = index;
  spec.raw_type = RawDoorType(door);
  spec.direction = static_cast<int>(door.direction) & 0x03;
  spec.position = door.position & 0x0F;
  spec.is_outer = IsOuterDoorPosition(spec.direction, spec.position);
  spec.layer = IsLowerLayerDoorType(spec.raw_type) ? 1 : 0;
  spec.is_minecart_portal = IsOosdMinecartPortalDoorType(spec.raw_type);
  spec.is_minecart_shutter = IsOosdMinecartShutterDoorType(spec.raw_type);

  const auto [ax, ay] = DoorPositionManager::PositionToTileCoords(
      static_cast<uint8_t>(spec.position),
      static_cast<DoorDirection>(spec.direction));
  spec.anchor_x = ax;
  spec.anchor_y = ay;

  // Exact ALTTP aperture coordinates (per MINECART_DOORS_AND_SHUTTERS_SPEC):
  //   N/S: anchor x in {14,30,46} -> aperture x in [ax+1, ax+2]
  //   W/E: anchor y in {15,31,47} -> aperture y in [ay+1, ay+2]
  if (spec.direction == kDirN || spec.direction == kDirS) {
    spec.ap_x0 = ax + 1;
    spec.ap_x1 = ax + 2;
    if (spec.direction == kDirN) {
      spec.ap_y0 = std::max(0, ay - 2);
      spec.ap_y1 = std::min(kGrid - 1, ay + 2);
    } else {
      spec.ap_y0 = std::max(0, ay);
      spec.ap_y1 = std::min(kGrid - 1, ay + 4);
    }
  } else {
    spec.ap_y0 = ay + 1;
    spec.ap_y1 = ay + 2;
    if (spec.direction == kDirW) {
      spec.ap_x0 = std::max(0, ax - 2);
      spec.ap_x1 = std::min(kGrid - 1, ax + 2);
    } else {
      spec.ap_x0 = std::max(0, ax);
      spec.ap_x1 = std::min(kGrid - 1, ax + 4);
    }
  }
  return spec;
}

// Find a rail tile approaching `door` along its required axis, within the valid
// aperture tolerance from MINECART_DOORS_AND_SHUTTERS_SPEC:
//   N/S doors: x in [anchor_x, anchor_x+2], rail has N|S port
//   W/E doors: y in [anchor_y, anchor_y+2], rail has W|E port
struct DoorRailProbe {
  bool has_on_axis_rail = false;
  bool has_off_axis_rail = false;
  int rail_x = -1;
  int rail_y = -1;
  int far_rail_x = -1;
  int far_rail_y = -1;
};

DoorRailProbe ProbeDoorRailAlignment(const PreparedRoom& room,
                                     const DoorSpec& door) {
  DoorRailProbe probe;
  const bool ns = (door.direction == kDirN || door.direction == kDirS);
  const uint8_t on_axis_mask = ns ? (kMinecartDirNorth | kMinecartDirSouth)
                                  : (kMinecartDirWest | kMinecartDirEast);
  const uint8_t off_axis_mask = ns ? (kMinecartDirWest | kMinecartDirEast)
                                   : (kMinecartDirNorth | kMinecartDirSouth);

  // Define search window along the door's normal vector.
  auto scan_band = [&](int y0, int y1, int x0, int x1, int* out_rx,
                       int* out_ry) {
    bool found_on = false;
    bool found_off = false;
    int best_dist = std::numeric_limits<int>::max();
    const int cx = (door.ap_x0 + door.ap_x1) / 2;
    const int cy = (door.ap_y0 + door.ap_y1) / 2;
    for (int y = std::max(0, y0); y <= std::min(kGrid - 1, y1); ++y) {
      for (int x = std::max(0, x0); x <= std::min(kGrid - 1, x1); ++x) {
        const uint8_t r = room.rail[static_cast<size_t>(y * kGrid + x)];
        if (!IsMinecartTrackCollisionTile(r)) {
          continue;
        }
        const uint8_t ports = MinecartCollisionTileDirMask(r);
        const bool in_aligned_slot =
            ns ? (x >= door.anchor_x && x <= door.anchor_x + 2)
               : (y >= door.anchor_y && y <= door.anchor_y + 2);
        const int dist = std::abs(x - cx) + std::abs(y - cy);
        if (in_aligned_slot && (ports & on_axis_mask) != 0) {
          found_on = true;
          if (dist < best_dist) {
            best_dist = dist;
            *out_rx = x;
            *out_ry = y;
          }
        } else if ((ports & off_axis_mask) != 0 || !in_aligned_slot) {
          found_off = true;
        }
      }
    }
    return std::pair<bool, bool>{found_on, found_off};
  };

  if (ns) {
    // Search on-axis band + 1-tile wider off-axis check along X.
    const int x0 = door.anchor_x - 1;
    const int x1 = door.anchor_x + 3;
    if (door.is_outer) {
      const int y0 =
          (door.direction == kDirN) ? 0 : std::max(0, door.anchor_y - 4);
      const int y1 = (door.direction == kDirN)
                         ? std::min(kGrid - 1, door.anchor_y + 6)
                         : kGrid - 1;
      const auto [on, off] =
          scan_band(y0, y1, x0, x1, &probe.rail_x, &probe.rail_y);
      probe.has_on_axis_rail = on;
      probe.has_off_axis_rail = !on && off;
    } else {
      // Inner N/S seam: scan near side (south of seam) and far side (north of
      // seam).
      const int seam_y =
          (door.direction == kDirN) ? door.anchor_y : (door.anchor_y + 3);
      const auto [on_s, off_s] =
          scan_band(seam_y, std::min(kGrid - 1, seam_y + 6), x0, x1,
                    &probe.rail_x, &probe.rail_y);
      const auto [on_n, off_n] =
          scan_band(std::max(0, seam_y - 10), std::max(0, seam_y - 1), x0, x1,
                    &probe.far_rail_x, &probe.far_rail_y);
      probe.has_on_axis_rail = on_s || on_n;
      probe.has_off_axis_rail = !probe.has_on_axis_rail && (off_s || off_n);
      if (probe.rail_x < 0 && probe.far_rail_x >= 0) {
        probe.rail_x = probe.far_rail_x;
        probe.rail_y = probe.far_rail_y;
        probe.far_rail_x = -1;
        probe.far_rail_y = -1;
      }
    }
  } else {
    const int y0 = door.anchor_y - 1;
    const int y1 = door.anchor_y + 3;
    if (door.is_outer) {
      const int x0 =
          (door.direction == kDirW) ? 0 : std::max(0, door.anchor_x - 4);
      const int x1 = (door.direction == kDirW)
                         ? std::min(kGrid - 1, door.anchor_x + 6)
                         : kGrid - 1;
      const auto [on, off] =
          scan_band(y0, y1, x0, x1, &probe.rail_x, &probe.rail_y);
      probe.has_on_axis_rail = on;
      probe.has_off_axis_rail = !on && off;
    } else {
      const int seam_x =
          (door.direction == kDirW) ? door.anchor_x : (door.anchor_x + 3);
      const auto [on_e, off_e] =
          scan_band(y0, y1, seam_x, std::min(kGrid - 1, seam_x + 6),
                    &probe.rail_x, &probe.rail_y);
      const auto [on_w, off_w] =
          scan_band(y0, y1, std::max(0, seam_x - 10), std::max(0, seam_x - 1),
                    &probe.far_rail_x, &probe.far_rail_y);
      probe.has_on_axis_rail = on_e || on_w;
      probe.has_off_axis_rail = !probe.has_on_axis_rail && (off_e || off_w);
      if (probe.rail_x < 0 && probe.far_rail_x >= 0) {
        probe.rail_x = probe.far_rail_x;
        probe.rail_y = probe.far_rail_y;
        probe.far_rail_x = -1;
        probe.far_rail_y = -1;
      }
    }
  }
  return probe;
}

void ApplyOosdDoorOverrides(PreparedRoom& room) {
  for (const auto& door : room.doors) {
    if (!door.is_minecart_portal) {
      continue;
    }
    const bool ns = (door.direction == kDirN || door.direction == kDirS);
    // For inner seam doors, span the full wall thickness (~8-10 tiles across
    // quadrant seam); for outer doors, span from wall edge to interior.
    int x0 = door.ap_x0;
    int x1 = door.ap_x1;
    int y0 = door.ap_y0;
    int y1 = door.ap_y1;
    if (!door.is_outer) {
      if (ns) {
        y0 = std::max(0, door.anchor_y - 8);
        y1 = std::min(kGrid - 1, door.anchor_y + 5);
      } else {
        x0 = std::max(0, door.anchor_x - 8);
        x1 = std::min(kGrid - 1, door.anchor_x + 5);
      }
    } else {
      if (door.direction == kDirN) {
        y0 = 0;
        y1 = std::min(kGrid - 1, door.anchor_y + 3);
      } else if (door.direction == kDirS) {
        y0 = std::max(0, door.anchor_y);
        y1 = kGrid - 1;
      } else if (door.direction == kDirW) {
        x0 = 0;
        x1 = std::min(kGrid - 1, door.anchor_x + 3);
      } else {
        x0 = std::max(0, door.anchor_x);
        x1 = kGrid - 1;
      }
    }

    auto& target_terrain =
        (door.layer == 0) ? room.terrain_upper : room.terrain_lower;
    auto& target_attr = (door.layer == 0) ? room.attr_upper : room.attr_lower;

    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        const size_t idx = static_cast<size_t>(y * kGrid + x);
        if (door.is_minecart_shutter) {
          // OOSD 0x81: strictly solid ($01) for foot and foot+feather!
          target_attr[idx] = 0x01;
          target_terrain[idx] = TerrainKind::kSolid;
        } else {
          // OOSD 0x80: open archway ($80/$81) -> foot & feather passable,
          // UNLESS the cell is already a pit/hazard outside the masonry wall.
          if (target_terrain[idx] == TerrainKind::kSolid) {
            target_attr[idx] = ns ? 0x80 : 0x81;
            target_terrain[idx] = TerrainKind::kWalkable;
          }
        }
      }
    }
  }
}

// Doorway tile types written by Underworld_LoadSingleDoorAttribute.
bool IsOpenDoorwayAttr(uint8_t attr) {
  return attr >= 0x80 && attr <= 0x8F;
}

// Kit door frames (Oracle EstateDoor_RestoreTerrain) keep the wall's own tile
// type under the frame, so one solid row can sit between a door's doorway
// run and the room floor (e.g. $DB grand exit: 8E rows 59-63, 01 at row 58).
// In game Link walks through that row in the doorway (LakeSnes, d32de420
// $DB: entrance spawn at tile (31,59) walks north to row 45). Treat one
// solid cell straight inward of the doorway run as passable when both
// aperture lanes show it and the next cell inward is walkable.
void ApplyDoorFrameThroats(PreparedRoom& room) {
  for (const auto& door : room.doors) {
    if (door.is_minecart_portal) {
      continue;
    }
    auto& attr = door.layer == 0 ? room.attr_upper : room.attr_lower;
    auto& terrain = door.layer == 0 ? room.terrain_upper : room.terrain_lower;
    const bool ns = door.direction == kDirN || door.direction == kDirS;
    // Inward step along the door axis.
    const int step =
        (door.direction == kDirN || door.direction == kDirW) ? 1 : -1;
    const int anchor = ns ? door.anchor_y : door.anchor_x;
    // Window that holds the doorway run (N: +1..+6, S: +1..+5, W/E alike).
    const int lo = std::max(0, anchor - 2);
    const int hi = std::min(kGrid - 1, anchor + 8);
    const int lane0 = ns ? door.ap_x0 : door.ap_y0;
    const int lane1 = ns ? door.ap_x1 : door.ap_y1;
    auto cell = [&](int lane, int along) {
      return ns ? static_cast<size_t>(along * kGrid + lane)
                : static_cast<size_t>(lane * kGrid + along);
    };
    std::vector<size_t> carve;
    bool ok = true;
    for (int lane = lane0; lane <= lane1 && ok; ++lane) {
      // Inward-most doorway cell in the window.
      int last = -1;
      for (int i = 0; i <= hi - lo; ++i) {
        const int along = step > 0 ? lo + i : hi - i;
        if (IsOpenDoorwayAttr(attr[cell(lane, along)])) {
          last = along;
        }
      }
      const int wall = last + step;
      const int floor = last + 2 * step;
      ok = last >= 0 && floor >= 0 && floor < kGrid &&
           terrain[cell(lane, wall)] == TerrainKind::kSolid &&
           terrain[cell(lane, floor)] == TerrainKind::kWalkable;
      if (ok) {
        carve.push_back(cell(lane, wall));
      }
    }
    if (!ok) {
      continue;
    }
    for (size_t idx : carve) {
      terrain[idx] = TerrainKind::kWalkable;
    }
  }
}

PreparedRoom PrepareRoom(const DungeonPathRoomInput& input,
                         const DungeonPathAuditOptions& options, int room_idx) {
  PreparedRoom room;
  room.room_id = input.room_id;
  room.has_collision_maps = input.has_collision_maps;
  room.stair_targets = input.stair_targets;

  // 1. Initialize base terrain from COLMAPA/COLMAPB.
  for (size_t i = 0; i < kGridCells; ++i) {
    room.attr_upper[i] =
        input.has_collision_maps ? input.upper_collision[i] : 0x00;
    room.attr_lower[i] =
        input.has_collision_maps ? input.lower_collision[i] : 0x00;
    room.terrain_upper[i] = ClassifyTerrainAttr(room.attr_upper[i]);
    room.terrain_lower[i] = ClassifyTerrainAttr(room.attr_lower[i]);
  }

  // 2. Scan visual track objects (0x31, 0x32 T-junctions, 0x57-0x5A resizable).
  std::array<bool, kGridCells> pit_track_visual{};
  for (const auto& obj : input.objects) {
    const int subtype = obj.size_ & 0x1F;
    if (!IsMinecartTrackVisualObject(obj.id_, subtype,
                                     options.track_object_id)) {
      continue;
    }
    TrackPieceBox piece;
    piece.x = obj.x_;
    piece.y = obj.y_;
    piece.ports =
        MinecartTrackVisualDirMask(obj.id_, subtype, options.track_object_id);
    piece.is_pit_track = IsPitVisualTrackObject(obj.id_, subtype);
    if (IsResizableMinecartTrackObject(obj.id_)) {
      const int span = ((obj.size_ & 0x0F) + 1) * 2;
      if (IsResizableHorizontalMinecartTrack(obj.id_)) {
        piece.w = span;
        piece.h = 2;
      } else {
        piece.w = 2;
        piece.h = span;
      }
      if (obj.GetLayerValue() != 1) {
        const uint8_t stamp =
            IsResizableHorizontalMinecartTrack(obj.id_) ? 0xB0 : 0xB1;
        for (int dy = 0; dy < piece.h; ++dy) {
          for (int dx = 0; dx < piece.w; ++dx) {
            const int gx = piece.x + dx;
            const int gy = piece.y + dy;
            if (InBounds(gx, gy)) {
              room.rail[static_cast<size_t>(gy * kGrid + gx)] = stamp;
            }
          }
        }
      }
    }
    if (piece.is_pit_track) {
      for (int dy = 0; dy < piece.h; ++dy) {
        for (int dx = 0; dx < piece.w; ++dx) {
          const int gx = piece.x + dx;
          const int gy = piece.y + dy;
          if (InBounds(gx, gy)) {
            pit_track_visual[static_cast<size_t>(gy * kGrid + gx)] = true;
          }
        }
      }
    }
    room.visual_pieces.push_back(piece);
  }

  // 3. Overlay custom collision map.
  //    - Rail bytes ($B0..$BE, $D0..$D3) populate `room.rail` while preserving
  //      underlying COLMAPA floor/pit terrain for foot walking.
  //    - Non-rail overrides (e.g. explicit pit 0x20, wall 0x01, floor 0x00)
  //      override `terrain_upper` directly.
  if (input.custom_collision.has_data) {
    for (size_t idx = 0; idx < kGridCells; ++idx) {
      if (!input.custom_collision.HasOverride(idx)) {
        continue;
      }
      const uint8_t tile = input.custom_collision.tiles[idx];
      if (IsMinecartTrackCollisionTile(tile)) {
        room.rail[idx] = tile;
      } else {
        room.attr_upper[idx] = tile;
        room.terrain_upper[idx] = ClassifyTerrainAttr(tile);
      }
    }
  }

  // On synthetic rooms without COLMAPA, treat pit-variant track objects as
  // running over pits so pit-bridging semantics remain accurate.
  if (!input.has_collision_maps) {
    for (size_t idx = 0; idx < kGridCells; ++idx) {
      if (pit_track_visual[idx] &&
          room.terrain_upper[idx] == TerrainKind::kWalkable) {
        room.attr_upper[idx] = 0x20;
        room.terrain_upper[idx] = TerrainKind::kJumpableHazard;
      }
    }
  }

  for (size_t idx = 0; idx < kGridCells; ++idx) {
    if (IsMinecartTrackCollisionTile(room.rail[idx])) {
      ++room.rail_cells;
      if (IsMinecartStopTile(room.rail[idx])) {
        ++room.stop_tiles;
      }
      room.rail_ports[idx] = MinecartCollisionTileDirMask(room.rail[idx]);
      room.rail_over_hazard[idx] =
          (room.terrain_upper[idx] == TerrainKind::kJumpableHazard) ||
          pit_track_visual[idx];
    }
  }

  // Oracle's minecart runtime coasts straight across visual track segments
  // (0x31/0x32/0x57-0x5A) where custom collision is intentionally sparse,
  // stopping only at stop bumpers ($B7..$BA). Populate rideable ports from
  // visual track pieces on cells lacking explicit collision bytes, while
  // never punching through behind a stop bumper.
  std::array<bool, kGridCells> behind_stop_bumper{};
  for (int y = 0; y < kGrid; ++y) {
    for (int x = 0; x < kGrid; ++x) {
      const uint8_t t = room.rail[static_cast<size_t>(y * kGrid + x)];
      if (!IsMinecartStopTile(t)) {
        continue;
      }
      const uint8_t bdir = MinecartStopBumperDir(t);
      for (const auto& d : kDirs) {
        if (d.mc_dir == bdir && InBounds(x + d.dx, y + d.dy)) {
          behind_stop_bumper[static_cast<size_t>((y + d.dy) * kGrid +
                                                 (x + d.dx))] = true;
        }
      }
    }
  }
  for (const auto& p : room.visual_pieces) {
    // Only straight/all-way visual track pieces provide sparse straight-run
    // coasting ports; 2x2 corners/T-junctions keep their explicit collision
    // anchor so RailCellsConnectSparse2 bridges cleanly across their far half.
    const bool is_straight_or_any =
        (p.ports == (kMinecartDirWest | kMinecartDirEast)) ||
        (p.ports == (kMinecartDirNorth | kMinecartDirSouth)) ||
        (p.ports == kMinecartDirAll);
    if (!is_straight_or_any) {
      continue;
    }
    for (int dy = 0; dy < p.h; ++dy) {
      for (int dx = 0; dx < p.w; ++dx) {
        const int gx = p.x + dx;
        const int gy = p.y + dy;
        if (!InBounds(gx, gy)) {
          continue;
        }
        const size_t idx = static_cast<size_t>(gy * kGrid + gx);
        if (room.rail[idx] != 0 || behind_stop_bumper[idx]) {
          continue;
        }
        // Only fill rideable visual track where the room actually uses minecart
        // rails (at least one collision rail/stop/switch cell) so purely
        // decorative rooms without collision stay unaffected.
        if (room.rail_cells > 0) {
          room.rail_ports[idx] |= p.ports;
          room.rail_over_hazard[idx] =
              room.rail_over_hazard[idx] ||
              (room.terrain_upper[idx] == TerrainKind::kJumpableHazard) ||
              p.is_pit_track;
        }
      }
    }
  }

  // 4. Parse doors and apply OOSD 0x80/0x81 collision overrides before computing
  //    walkable 2x2 footprints.
  for (size_t i = 0; i < input.doors.size(); ++i) {
    const uint8_t raw = RawDoorType(input.doors[i]);
    if (raw == static_cast<uint8_t>(DoorType::LayerSwapMarker) ||
        raw == static_cast<uint8_t>(DoorType::DungeonSwapMarker)) {
      continue;
    }
    const bool exit_pair = IsPairedExitSlot(input.doors[i], input.doors);
    if (exit_pair && raw == static_cast<uint8_t>(DoorType::ExitMarker))
      continue;
    auto spec = BuildDoorSpec(i, input.doors[i]);
    if (spec.is_outer && !exit_pair &&
        IsRoomConnectionDoorType(static_cast<DoorType>(raw))) {
      const int grid = DungeonNeighborRoom(input.room_id, spec.direction,
                                           options.room_count);
      const auto redirect = input.door_targets.find(i);
      const int target =
          redirect == input.door_targets.end() ? grid : redirect->second;
      if (IsDungeonRoomId(target, options.room_count)) {
        spec.target = target;
        spec.grid_crossing = target == grid;
      }
    }
    room.doors.push_back(spec);
  }
  ApplyOosdDoorOverrides(room);
  ApplyDoorFrameThroats(room);
  RecomputeFootWalkable(room);

  // 5. Build intra-room cart bridges for inner 0x80/0x81 doors.
  for (const auto& door : room.doors) {
    if (!door.is_minecart_portal || door.is_outer) {
      continue;
    }
    const auto probe = ProbeDoorRailAlignment(room, door);
    if (probe.rail_x >= 0 && probe.far_rail_x >= 0) {
      CartDoorBridge bridge;
      bridge.from_room_idx = room_idx;
      bridge.from_x = probe.rail_x;
      bridge.from_y = probe.rail_y;
      bridge.to_room_idx = room_idx;
      bridge.to_x = probe.far_rail_x;
      bridge.to_y = probe.far_rail_y;
      bridge.bidirectional = true;
      bridge.crosses_shutter = door.is_minecart_shutter;
      room.local_cart_bridges.push_back(bridge);
    }
  }

  // 6. Collect room portals:
  //    (a) Explicit entrance spawn if this room is the --entrance room.
  if (options.start_room_id == room.room_id && options.start_x >= 0 &&
      options.start_y >= 0) {
    DungeonPathPortal p;
    p.id = absl::StrFormat("0x%02X:entrance(%d,%d)", room.room_id,
                           options.start_x, options.start_y);
    p.kind = "entrance";
    p.room_id = room.room_id;
    p.x = options.start_x;
    p.y = options.start_y;
    p.layer = options.start_layer;
    p.approach_layer = options.start_layer;
    if (auto app = FindNearestWalkableFootprint(
            room, options.start_layer, options.start_x, options.start_y, 6)) {
      p.approach_x = app->first;
      p.approach_y = app->second;
    }
    p.label = "Entrance Spawn";
    room.portals.push_back(std::move(p));
  }

  //    (b) Doors (outer & inner).
  std::array<std::vector<std::pair<int, int>>, 4> door_covered_edge_spans;
  for (const auto& door : room.doors) {
    DungeonPathPortal p;
    const int cx = (door.ap_x0 + door.ap_x1) / 2;
    const int cy = (door.ap_y0 + door.ap_y1) / 2;
    p.id = absl::StrFormat("0x%02X:door_%s_pos%d_0x%02X(%d,%d)", room.room_id,
                           DirShortName(door.direction), door.position,
                           door.raw_type, door.anchor_x, door.anchor_y);
    p.kind = "door";
    p.room_id = room.room_id;
    p.x = cx;
    p.y = cy;
    p.layer = door.layer;
    p.approach_layer = door.layer;
    p.door_type = door.raw_type;
    p.door_direction = door.direction;
    p.door_position = door.position;
    p.is_outer = door.is_outer;
    p.is_minecart_portal = door.is_minecart_portal;
    p.is_minecart_shutter = door.is_minecart_shutter;
    p.target_room_id = door.target;

    // Interior bias vector points inward from the wall.
    int in_dx = 0;
    int in_dy = 0;
    if (door.direction == kDirN)
      in_dy = 1;
    else if (door.direction == kDirS)
      in_dy = -1;
    else if (door.direction == kDirW)
      in_dx = 1;
    else
      in_dx = -1;

    // OOSD 0x81 (minecart.portal_shutter) is a cart-only shutter: Link cannot
    // enter or traverse it on foot or with Roc's Feather, so it exposes only
    // its on-axis rail connection (no foot approach).
    if (!door.is_minecart_shutter) {
      // A door is approached from the side it faces into (its own room or
      // quadrant). For N/W doors the nearest footprint is often the 0x00
      // ring outside the walls or the far side of an inner door, where
      // Link never stands to use it (a locked door's or closed shutter's
      // F0+ cells block the throat until opened).
      auto app = FindNearestWalkableFootprint(room, door.layer, cx, cy, 8,
                                              in_dx, in_dy,
                                              /*inward_only=*/true);
      if (!app) {
        app = FindNearestWalkableFootprint(room, door.layer, cx, cy, 8, in_dx,
                                           in_dy);
      }
      if (app) {
        p.approach_x = app->first;
        p.approach_y = app->second;
        if (!door.is_outer) {
          auto far = FindNearestWalkableFootprint(room, door.layer, cx, cy, 8,
                                                  -in_dx, -in_dy,
                                                  /*inward_only=*/true);
          if (far && *far != *app) {
            p.far_approach_x = far->first;
            p.far_approach_y = far->second;
          }
        }
      } else if (door.layer == 1) {
        // Lower-layer doors in rooms without a walkable BG2 apron are
        // approached on BG1 (e.g. merged/split-layer dungeon doors).
        if (auto app0 = FindNearestWalkableFootprint(room, 0, cx, cy, 8, in_dx,
                                                     in_dy)) {
          p.approach_x = app0->first;
          p.approach_y = app0->second;
          p.approach_layer = 0;
        }
      }
    }
    const auto probe = ProbeDoorRailAlignment(room, door);
    if (probe.has_on_axis_rail) {
      p.rail_x = probe.rail_x;
      p.rail_y = probe.rail_y;
    }

    if (door.raw_type == kOosdMinecartPortalOpenDoorType) {
      p.label = "minecart.portal_open";
    } else if (door.raw_type == kOosdMinecartPortalShutterDoorType) {
      p.label = "minecart.portal_shutter";
    } else {
      p.label =
          std::string(GetDoorTypeName(static_cast<DoorType>(door.raw_type)));
    }

    if (door.is_outer) {
      const int lo = (door.direction == kDirN || door.direction == kDirS)
                         ? door.anchor_x - 1
                         : door.anchor_y - 1;
      const int hi = (door.direction == kDirN || door.direction == kDirS)
                         ? door.anchor_x + 4
                         : door.anchor_y + 4;
      door_covered_edge_spans[door.direction].push_back({lo, hi});
    }
    room.portals.push_back(std::move(p));
  }

  //    (c) Open walkable border crossings NOT covered by an outer Door object
  //        (e.g. $097 N[9..20], $088 E[32..37], $089 N[9..22], $089 S[42..49]).
  auto is_covered_by_door = [&](int dir, int lo, int hi) {
    for (const auto& [dlo, dhi] : door_covered_edge_spans[dir]) {
      if (lo <= dhi && dlo <= hi) {
        return true;
      }
    }
    return false;
  };
  for (int dir = 0; dir < 4; ++dir) {
    std::vector<int> open_coords;
    for (int along = 0; along <= kGrid - 2; ++along) {
      int fx = 0;
      int fy = 0;
      if (dir == kDirN) {
        fx = along;
        fy = 0;
      } else if (dir == kDirS) {
        fx = along;
        fy = kGrid - 2;
      } else if (dir == kDirW) {
        fx = 0;
        fy = along;
      } else {
        fx = kGrid - 2;
        fy = along;
      }
      // Link cannot walk along the edge band (StepRunsAlongEdge), so a run
      // is an opening only where the footprints straight in from the edge
      // to the first one past the band are walkable. The 0x00 ring outside
      // a room's walls is not.
      const int in_dx = (dir == kDirW) ? 1 : (dir == kDirE) ? -1 : 0;
      const int in_dy = (dir == kDirN) ? 1 : (dir == kDirS) ? -1 : 0;
      // A corner footprint lies in the perpendicular band too, so moving
      // inward from it would run along that band.
      bool open = !FootprintInLowBand(along) && !FootprintInHighBand(along);
      for (int depth = 0; depth <= kEdgeBand && open; ++depth) {
        open = room.FootWalkable(0, fx + in_dx * depth, fy + in_dy * depth);
      }
      if (open) {
        open_coords.push_back(along);
      }
    }
    // Collapse contiguous runs into border_opening portals.
    size_t idx = 0;
    while (idx < open_coords.size()) {
      const int lo = open_coords[idx];
      int hi = lo;
      while (idx + 1 < open_coords.size() && open_coords[idx + 1] == hi + 1) {
        hi = open_coords[++idx];
      }
      ++idx;
      if (is_covered_by_door(dir, lo, hi + 1)) {
        continue;
      }
      const int mid = (lo + hi) / 2;
      DungeonPathPortal p;
      p.kind = "border_opening";
      p.room_id = room.room_id;
      p.door_direction = dir;
      p.is_outer = true;
      p.target_room_id =
          DungeonNeighborRoom(room.room_id, dir, options.room_count);
      if (dir == kDirN) {
        p.x = mid;
        p.y = 0;
        p.approach_x = mid;
        p.approach_y = 0;
      } else if (dir == kDirS) {
        p.x = mid;
        p.y = kGrid - 2;
        p.approach_x = mid;
        p.approach_y = kGrid - 2;
      } else if (dir == kDirW) {
        p.x = 0;
        p.y = mid;
        p.approach_x = 0;
        p.approach_y = mid;
      } else {
        p.x = kGrid - 2;
        p.y = mid;
        p.approach_x = kGrid - 2;
        p.approach_y = mid;
      }
      p.id = absl::StrFormat("0x%02X:border_%s[%d..%d]", room.room_id,
                             DirShortName(dir), lo, hi + 1);
      p.label = absl::StrFormat("Open %s border [%d..%d]", DirShortName(dir),
                                lo, hi + 1);
      room.portals.push_back(std::move(p));
    }
  }

  //    (d) Border minecart rail seams NOT covered by an outer minecart door.
  for (int dir = 0; dir < 4; ++dir) {
    const uint8_t mc_dir = DoorDirToMinecartDir(dir);
    std::vector<std::pair<int, int>> seam_rails;
    for (int along = 0; along < kGrid; ++along) {
      int best_depth = -1;
      for (int depth = 0; depth <= 2; ++depth) {
        const int gx = (dir == kDirW)   ? depth
                       : (dir == kDirE) ? (kGrid - 1 - depth)
                                        : along;
        const int gy = (dir == kDirN)   ? depth
                       : (dir == kDirS) ? (kGrid - 1 - depth)
                                        : along;
        const uint8_t r = room.rail[static_cast<size_t>(gy * kGrid + gx)];
        if (IsMinecartTrackCollisionTile(r) &&
            (MinecartCollisionTileDirMask(r) & mc_dir) != 0) {
          best_depth = depth;
          break;
        }
      }
      if (best_depth >= 0) {
        const int gx = (dir == kDirW)   ? best_depth
                       : (dir == kDirE) ? (kGrid - 1 - best_depth)
                                        : along;
        const int gy = (dir == kDirN)   ? best_depth
                       : (dir == kDirS) ? (kGrid - 1 - best_depth)
                                        : along;
        seam_rails.push_back({gx, gy});
      }
    }
    // Group adjacent cells (2-wide seams) into one rail_seam portal.
    size_t idx = 0;
    while (idx < seam_rails.size()) {
      const auto [sx, sy] = seam_rails[idx];
      const int start_along = (dir == kDirN || dir == kDirS) ? sx : sy;
      int end_along = start_along;
      while (idx + 1 < seam_rails.size()) {
        const int next_along = (dir == kDirN || dir == kDirS)
                                   ? seam_rails[idx + 1].first
                                   : seam_rails[idx + 1].second;
        if (next_along <= end_along + 2) {
          end_along = next_along;
          ++idx;
        } else {
          break;
        }
      }
      ++idx;
      // Skip if an outer minecart portal door already covers this seam.
      bool covered_by_mc_door = false;
      for (const auto& door : room.doors) {
        if (!door.is_outer || !door.is_minecart_portal ||
            door.direction != dir) {
          continue;
        }
        const int d_anchor =
            (dir == kDirN || dir == kDirS) ? door.anchor_x : door.anchor_y;
        if (start_along <= d_anchor + 3 && end_along >= d_anchor - 1) {
          covered_by_mc_door = true;
          break;
        }
      }
      if (covered_by_mc_door) {
        continue;
      }
      DungeonPathPortal p;
      p.kind = "rail_seam";
      p.room_id = room.room_id;
      p.x = sx;
      p.y = sy;
      p.rail_x = sx;
      p.rail_y = sy;
      p.door_direction = dir;
      p.is_outer = true;
      p.target_room_id =
          DungeonNeighborRoom(room.room_id, dir, options.room_count);
      // Only attach a foot approach if there is dry walkable floor right at the
      // seam (not over a pit).
      if (auto app = FindNearestWalkableFootprint(room, 0, sx, sy, 2)) {
        p.approach_x = app->first;
        p.approach_y = app->second;
      }
      p.id = absl::StrFormat("0x%02X:rail_seam_%s(%d,%d)", room.room_id,
                             DirShortName(dir), sx, sy);
      p.label =
          absl::StrFormat("%s rail seam (%d,%d)", DirShortName(dir), sx, sy);
      room.portals.push_back(std::move(p));
    }
  }

  //    (e) Deduplicated minecart stops ($B7..$BA).
  std::array<bool, kGridCells> stop_visited{};
  for (int y = 0; y < kGrid; ++y) {
    for (int x = 0; x < kGrid; ++x) {
      const size_t idx = static_cast<size_t>(y * kGrid + x);
      const uint8_t tile = room.rail[idx];
      if (!IsMinecartStopTile(tile) || stop_visited[idx]) {
        continue;
      }
      // Flood-fill contiguous identical stop tiles into one station portal.
      std::deque<std::pair<int, int>> q;
      q.push_back({x, y});
      stop_visited[idx] = true;
      while (!q.empty()) {
        const auto [cx, cy] = q.front();
        q.pop_front();
        for (const auto& d : kDirs) {
          const int nx = cx + d.dx;
          const int ny = cy + d.dy;
          if (!InBounds(nx, ny)) {
            continue;
          }
          const size_t nidx = static_cast<size_t>(ny * kGrid + nx);
          if (!stop_visited[nidx] && room.rail[nidx] == tile) {
            stop_visited[nidx] = true;
            q.push_back({nx, ny});
          }
        }
      }

      DungeonPathPortal p;
      p.kind = "cart_stop";
      p.room_id = room.room_id;
      p.x = x;
      p.y = y;
      p.rail_x = x;
      p.rail_y = y;
      if (auto app = FindStopBoardingApron(room, x, y)) {
        p.approach_x = app->first;
        p.approach_y = app->second;
      }
      p.id = absl::StrFormat("0x%02X:stop_0x%02X(%d,%d)", room.room_id, tile, x,
                             y);
      p.label = absl::StrFormat("Cart Stop 0x%02X (%d,%d)", tile, x, y);
      room.portals.push_back(std::move(p));
    }
  }

  //    (f) Inter-room staircases and chests.
  int stair_index = 0;
  int chest_index = 0;
  for (size_t object_index = 0; object_index < input.objects.size();
       ++object_index) {
    const auto& obj = input.objects[object_index];
    if (!UsesRoomObjectStream(obj)) {
      continue;
    }
    const int layer = (obj.GetLayerValue() == 1) ? 1 : 0;
    if (IsHeaderStairObjectId(obj.id_)) {
      DungeonPathPortal p;
      p.kind = "stair";
      p.room_id = room.room_id;
      p.x = obj.x_ + 1;
      p.y = obj.y_ + 1;
      p.layer = layer;
      p.approach_layer = layer;
      int slot = stair_index;
      if (!input.stair_slots_by_object.empty()) {
        slot = object_index < input.stair_slots_by_object.size()
                   ? input.stair_slots_by_object[object_index]
                   : -1;
      }
      if (slot >= 0 && slot < 4) {
        p.target_room_id = room.stair_targets[slot];
      }
      if (auto app = FindNearestWalkableFootprint(room, layer, p.x, p.y, 4)) {
        p.approach_x = app->first;
        p.approach_y = app->second;
      }
      p.id = absl::StrFormat("0x%02X:stair_%d(%d,%d)", room.room_id,
                             stair_index, obj.x_, obj.y_);
      p.label = p.target_room_id >= 0
                    ? absl::StrFormat("Stair -> 0x%02X", p.target_room_id)
                    : "Stair";
      ++stair_index;
      room.portals.push_back(std::move(p));
    } else if (IsChestObjectId(obj.id_)) {
      DungeonPathPortal p;
      p.kind = "chest";
      p.room_id = room.room_id;
      p.x = obj.x_;
      p.y = obj.y_;
      p.layer = layer;
      p.approach_layer = layer;
      // Chests are opened from in front (south) or beside them.
      if (auto app = FindNearestWalkableFootprint(room, layer, obj.x_,
                                                  obj.y_ + 2, 3, 0, 1)) {
        p.approach_x = app->first;
        p.approach_y = app->second;
      }
      p.id = absl::StrFormat("0x%02X:chest_%d(%d,%d)", room.room_id,
                             chest_index, obj.x_, obj.y_);
      p.label = (obj.id_ == 0xFB1) ? "Big Chest" : "Chest";
      ++chest_index;
      room.portals.push_back(std::move(p));
    }
  }

  return room;
}

// ---------------------------------------------------------------------------
// State-space BFS engine (works for both single-room and multi-room graphs)
// ---------------------------------------------------------------------------

int EncodeFootState(int room_idx, int layer, int x, int y) {
  return room_idx * kStatesPerRoom + (layer == 0 ? 0 : kLowerOffset) +
         y * kGrid + x;
}

int EncodeCartState(int room_idx, int x, int y) {
  return room_idx * kStatesPerRoom + kCartOffset + y * kGrid + x;
}

void DecodeState(int state, int* room_idx, bool* on_cart, int* layer, int* x,
                 int* y) {
  *room_idx = state / kStatesPerRoom;
  const int rem = state % kStatesPerRoom;
  if (rem >= kCartOffset) {
    *on_cart = true;
    *layer = 0;
    const int off = rem - kCartOffset;
    *x = off % kGrid;
    *y = off / kGrid;
  } else if (rem >= kLowerOffset) {
    *on_cart = false;
    *layer = 1;
    const int off = rem - kLowerOffset;
    *x = off % kGrid;
    *y = off / kGrid;
  } else {
    *on_cart = false;
    *layer = 0;
    *x = rem % kGrid;
    *y = rem / kGrid;
  }
}

struct GraphContext {
  const std::vector<PreparedRoom>& rooms;
  int feather_span_tiles = 3;
  // Indexed by source state -> outgoing extra edges (inter-room doors, border
  // openings, stairs, cart seams, cart portals).
  std::unordered_map<int, std::vector<std::pair<int, std::string>>>
      foot_extra_edges;
  std::unordered_map<int, std::vector<std::pair<int, std::string>>>
      cart_extra_edges;
  // Precomputed boarding/dismounting adjacency per room.
  // room_idx -> (stop_state -> list of foot states), and inverse.
  std::vector<std::unordered_map<int, std::vector<int>>> stop_to_foot;
  std::vector<std::unordered_map<int, std::vector<int>>> foot_to_stop;
};

void BuildBoardingTables(GraphContext& ctx) {
  ctx.stop_to_foot.resize(ctx.rooms.size());
  ctx.foot_to_stop.resize(ctx.rooms.size());
  for (size_t ri = 0; ri < ctx.rooms.size(); ++ri) {
    const auto& room = ctx.rooms[ri];
    for (int sy = 0; sy < kGrid; ++sy) {
      for (int sx = 0; sx < kGrid; ++sx) {
        if (!IsMinecartStopTile(
                room.rail[static_cast<size_t>(sy * kGrid + sx)])) {
          continue;
        }
        const int cart_s = EncodeCartState(static_cast<int>(ri), sx, sy);
        for (int fy = std::max(0, sy - 2); fy <= std::min(kGrid - 2, sy + 2);
             ++fy) {
          for (int fx = std::max(0, sx - 2); fx <= std::min(kGrid - 2, sx + 2);
               ++fx) {
            if (!room.FootWalkable(0, fx, fy)) {
              continue;
            }
            const int dx =
                (sx < fx) ? (fx - sx) : (sx > fx + 1 ? sx - (fx + 1) : 0);
            const int dy =
                (sy < fy) ? (fy - sy) : (sy > fy + 1 ? sy - (fy + 1) : 0);
            if (std::max(dx, dy) > 2) {
              continue;
            }
            const int mid_x = (fx + sx) / 2;
            const int mid_y = (fy + sy) / 2;
            if (room.CellTerrain(0, mid_x, mid_y) == TerrainKind::kSolid) {
              continue;
            }
            const int foot_s = EncodeFootState(static_cast<int>(ri), 0, fx, fy);
            ctx.stop_to_foot[ri][cart_s].push_back(foot_s);
            ctx.foot_to_stop[ri][foot_s].push_back(cart_s);
          }
        }
      }
    }
  }
}

void AddGraphEdge(
    std::unordered_map<int, std::vector<std::pair<int, std::string>>>& table,
    int from, int to, const std::string& mode, bool bidirectional) {
  table[from].push_back({to, mode});
  if (bidirectional) {
    table[to].push_back({from, mode});
  }
}

void BuildExtraEdges(GraphContext& ctx, bool include_inter_room, int room_count,
                     bool exact_stairs = false) {
  std::unordered_map<int, int> room_id_to_idx;
  for (size_t i = 0; i < ctx.rooms.size(); ++i) {
    room_id_to_idx[ctx.rooms[i].room_id] = static_cast<int>(i);
  }

  // 1. Intra-room cart bridges (inner 0x80 / 0x81 doors).
  for (const auto& room : ctx.rooms) {
    for (const auto& b : room.local_cart_bridges) {
      const int s0 = EncodeCartState(b.from_room_idx, b.from_x, b.from_y);
      const int s1 = EncodeCartState(b.to_room_idx, b.to_x, b.to_y);
      AddGraphEdge(ctx.cart_extra_edges, s0, s1,
                   b.crosses_shutter ? "cart_portal" : "cart", b.bidirectional);
    }
  }

  if (!include_inter_room || ctx.rooms.size() <= 1) {
    return;
  }

  // 2. Inter-room open border crossings (foot), outer doors (foot + cart),
  //    aligned rail seams (cart), and staircases (foot).
  for (size_t ri = 0; ri < ctx.rooms.size(); ++ri) {
    const auto& room_a = ctx.rooms[ri];

    // (a) Walkable border crossings on South and East (avoid duplicate pairs).
    for (int dir : {kDirS, kDirE}) {
      const int neighbor_id =
          DungeonNeighborRoom(room_a.room_id, dir, room_count);
      auto it = room_id_to_idx.find(neighbor_id);
      if (it == room_id_to_idx.end()) {
        continue;
      }
      const int rj = it->second;
      const auto& room_b = ctx.rooms[static_cast<size_t>(rj)];

      // A walkable exit aperture leaves the dungeon. Do not bypass it with a
      // generic border edge into the adjacent grid room.
      auto blocks_crossing = [](const PreparedRoom& r, int d, int along) {
        for (const auto& door : r.doors) {
          if (!door.is_outer || door.direction != d) {
            continue;
          }
          const int anchor =
              (d == kDirN || d == kDirS) ? door.anchor_x : door.anchor_y;
          if (along >= anchor - 1 && along <= anchor + 3 &&
              (!door.grid_crossing ||
               !IsImmediatelyOpenFootDoor(door.raw_type, door.direction))) {
            return true;
          }
        }
        return false;
      };

      const int opp = OppositeDir(dir);
      for (int along = 0; along <= kGrid - 2; ++along) {
        const int ax = (dir == kDirE) ? (kGrid - 2) : along;
        const int ay = (dir == kDirS) ? (kGrid - 2) : along;
        const int bx = (dir == kDirE) ? 0 : along;
        const int by = (dir == kDirS) ? 0 : along;
        if (blocks_crossing(room_a, dir, along) ||
            blocks_crossing(room_b, opp, along)) {
          continue;
        }
        if (room_a.FootWalkable(0, ax, ay) && room_b.FootWalkable(0, bx, by)) {
          AddGraphEdge(ctx.foot_extra_edges,
                       EncodeFootState(static_cast<int>(ri), 0, ax, ay),
                       EncodeFootState(rj, 0, bx, by), "seam",
                       /*bidirectional=*/true);
        }
      }

      // (b) Inter-room aligned minecart border seams.
      const uint8_t mc_dir = DoorDirToMinecartDir(dir);
      const uint8_t mc_opp = OppositeMinecartDir(mc_dir);
      for (int along = 0; along < kGrid; ++along) {
        int ax = -1;
        int ay = -1;
        for (int depth = 0; depth <= 2; ++depth) {
          const int gx = (dir == kDirE) ? (kGrid - 1 - depth) : along;
          const int gy = (dir == kDirS) ? (kGrid - 1 - depth) : along;
          const uint8_t r = room_a.rail[static_cast<size_t>(gy * kGrid + gx)];
          if (IsMinecartTrackCollisionTile(r) &&
              (MinecartCollisionTileDirMask(r) & mc_dir) != 0) {
            ax = gx;
            ay = gy;
            break;
          }
        }
        if (ax < 0) {
          continue;
        }
        for (int delta = -1; delta <= 1; ++delta) {
          const int b_along = along + delta;
          if (b_along < 0 || b_along >= kGrid) {
            continue;
          }
          for (int depth = 0; depth <= 2; ++depth) {
            const int gx = (dir == kDirE) ? depth : b_along;
            const int gy = (dir == kDirS) ? depth : b_along;
            const uint8_t r = room_b.rail[static_cast<size_t>(gy * kGrid + gx)];
            if (IsMinecartTrackCollisionTile(r) &&
                (MinecartCollisionTileDirMask(r) & mc_opp) != 0) {
              AddGraphEdge(ctx.cart_extra_edges,
                           EncodeCartState(static_cast<int>(ri), ax, ay),
                           EncodeCartState(rj, gx, gy), "seam",
                           /*bidirectional=*/true);
              break;
            }
          }
        }
      }
    }

    // (c) Explicit outer doors (including one-way shutters and OOSD 0x80/0x81).
    for (const auto& door_a : room_a.doors) {
      if (door_a.target < 0) {
        continue;
      }
      auto it = room_id_to_idx.find(door_a.target);
      if (it == room_id_to_idx.end()) {
        continue;
      }
      const int rj = it->second;
      const auto& room_b = ctx.rooms[static_cast<size_t>(rj)];
      const int opp = OppositeDir(door_a.direction);
      const int along_a =
          (door_a.direction <= kDirS) ? door_a.anchor_x : door_a.anchor_y;

      for (const auto& door_b : room_b.doors) {
        if (door_b.target != room_a.room_id || door_b.direction != opp) {
          continue;
        }
        const int along_b =
            (door_b.direction <= kDirS) ? door_b.anchor_x : door_b.anchor_y;
        if (std::abs(along_a - along_b) > 2) {
          continue;
        }
        // Foot transition if both sides are open (note: 0x81 returns false).
        if (IsImmediatelyOpenFootDoor(door_a.raw_type, door_a.direction) &&
            IsImmediatelyOpenFootDoor(door_b.raw_type, door_b.direction)) {
          auto app_a = FindNearestWalkableFootprint(
              room_a, door_a.layer, (door_a.ap_x0 + door_a.ap_x1) / 2,
              (door_a.ap_y0 + door_a.ap_y1) / 2, 6);
          auto app_b = FindNearestWalkableFootprint(
              room_b, door_b.layer, (door_b.ap_x0 + door_b.ap_x1) / 2,
              (door_b.ap_y0 + door_b.ap_y1) / 2, 6);
          if (app_a.has_value() && app_b.has_value()) {
            AddGraphEdge(
                ctx.foot_extra_edges,
                EncodeFootState(static_cast<int>(ri), door_a.layer,
                                app_a->first, app_a->second),
                EncodeFootState(rj, door_b.layer, app_b->first, app_b->second),
                "door", /*bidirectional=*/false);
          }
        }
        // Cart transition if BOTH doors are OOSD minecart portals/shutters
        // (0x80<->0x80, 0x81<->0x81, 0x81<->0x80) and both have on-axis rails.
        if (door_a.is_minecart_portal && door_b.is_minecart_portal) {
          const auto probe_a = ProbeDoorRailAlignment(room_a, door_a);
          const auto probe_b = ProbeDoorRailAlignment(room_b, door_b);
          if (probe_a.has_on_axis_rail && probe_b.has_on_axis_rail) {
            AddGraphEdge(ctx.cart_extra_edges,
                         EncodeCartState(static_cast<int>(ri), probe_a.rail_x,
                                         probe_a.rail_y),
                         EncodeCartState(rj, probe_b.rail_x, probe_b.rail_y),
                         "cart_portal", /*bidirectional=*/false);
          }
        }
      }
    }

    // (d) Inter-room staircases.
    for (const auto& p : room_a.portals) {
      if (p.kind != "stair" || p.approach_x < 0 || p.target_room_id < 0) {
        continue;
      }
      auto it = room_id_to_idx.find(p.target_room_id);
      if (it == room_id_to_idx.end()) {
        continue;
      }
      const int rj = it->second;
      const auto& room_b = ctx.rooms[static_cast<size_t>(rj)];
      // Connect to a reciprocal stair in room_b if found, else nearest walkable
      // stair/portal in room_b.
      int dst_x = -1;
      int dst_y = -1;
      int dst_layer = 0;
      int reciprocal_count = 0;
      for (const auto& q : room_b.portals) {
        if (q.kind == "stair" && q.target_room_id == room_a.room_id &&
            q.approach_x >= 0) {
          dst_x = q.approach_x;
          dst_y = q.approach_y;
          dst_layer = q.approach_layer;
          ++reciprocal_count;
          if (!exact_stairs)
            break;
        }
      }
      if (exact_stairs && reciprocal_count != 1)
        continue;
      if (dst_x < 0) {
        for (const auto& q : room_b.portals) {
          if (q.kind == "stair" && q.approach_x >= 0) {
            dst_x = q.approach_x;
            dst_y = q.approach_y;
            dst_layer = q.approach_layer;
            break;
          }
        }
      }
      if (dst_x >= 0) {
        AddGraphEdge(ctx.foot_extra_edges,
                     EncodeFootState(static_cast<int>(ri), p.approach_layer,
                                     p.approach_x, p.approach_y),
                     EncodeFootState(rj, dst_layer, dst_x, dst_y), "stair",
                     /*bidirectional=*/false);
      }
    }
  }
}

struct BfsResult {
  std::vector<int> parent;
  std::vector<std::string> via_mode;
  std::vector<int> dist;
};

BfsResult RunBfs(const GraphContext& ctx, const std::vector<int>& start_states,
                 bool allow_feather, bool allow_cart, int restrict_room_idx) {
  const int total_states = static_cast<int>(ctx.rooms.size()) * kStatesPerRoom;
  BfsResult res;
  res.parent.assign(static_cast<size_t>(total_states), -1);
  res.via_mode.resize(static_cast<size_t>(total_states));
  res.dist.assign(static_cast<size_t>(total_states), -1);

  std::deque<int> q;
  for (int s : start_states) {
    if (s < 0 || s >= total_states || res.dist[static_cast<size_t>(s)] >= 0) {
      continue;
    }
    res.dist[static_cast<size_t>(s)] = 0;
    res.via_mode[static_cast<size_t>(s)] = "start";
    q.push_back(s);
  }

  auto try_visit = [&](int cur, int nxt, const std::string& mode) {
    if (nxt < 0 || nxt >= total_states) {
      return;
    }
    if (restrict_room_idx >= 0 && (nxt / kStatesPerRoom) != restrict_room_idx) {
      return;
    }
    if (res.dist[static_cast<size_t>(nxt)] >= 0) {
      return;
    }
    res.dist[static_cast<size_t>(nxt)] = res.dist[static_cast<size_t>(cur)] + 1;
    res.parent[static_cast<size_t>(nxt)] = cur;
    res.via_mode[static_cast<size_t>(nxt)] = mode;
    q.push_back(nxt);
  };

  // Cardinal jump reach k_max = feather_span + 2 (so 2x2 Link hitbox clears up
  // to `feather_span` pit tiles, e.g. span=3 => clears 3-tile pit, blocked by
  // 4-tile pit). Diagonal step length is sqrt(2) tiles, so cap diagonal k by
  // floor((feather_span + 2) / sqrt(2)).
  const int max_cardinal_k = std::max(2, ctx.feather_span_tiles + 2);
  const int max_diag_k = std::max(
      2,
      static_cast<int>(std::floor((ctx.feather_span_tiles + 2) / 1.41421356)));

  while (!q.empty()) {
    const int cur = q.front();
    q.pop_front();

    int ri = 0;
    bool on_cart = false;
    int layer = 0;
    int x = 0;
    int y = 0;
    DecodeState(cur, &ri, &on_cart, &layer, &x, &y);
    const auto& room = ctx.rooms[static_cast<size_t>(ri)];

    if (!on_cart) {
      // 1. Cardinal 1-tile walking steps.
      for (const auto& d : kDirs) {
        const int nx = x + d.dx;
        const int ny = y + d.dy;
        if (room.FootWalkable(layer, nx, ny) &&
            !StepRunsAlongEdge(x, y, nx, ny)) {
          try_visit(cur, EncodeFootState(ri, layer, nx, ny), "foot");
        }
      }

      // 2. Layer-stairs / layer-toggle doorway transitions (BG1 <-> BG2).
      bool on_layer_trans = false;
      for (int dy = 0; dy < 2 && !on_layer_trans; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
          if (IsLayerTransitionAttr(room.CellAttr(layer, x + dx, y + dy))) {
            on_layer_trans = true;
            break;
          }
        }
      }
      if (on_layer_trans) {
        const int other_layer = 1 - layer;
        if (room.FootWalkable(other_layer, x, y)) {
          try_visit(cur, EncodeFootState(ri, other_layer, x, y),
                    "layer_stairs");
        }
      }

      // 3. Roc's Feather jump edges (cardinal + diagonal over hazards only,
      //    never through tall solid walls/shutters).
      if (allow_feather && ctx.feather_span_tiles > 0) {
        for (int uy = -1; uy <= 1; ++uy) {
          for (int ux = -1; ux <= 1; ++ux) {
            if (ux == 0 && uy == 0) {
              continue;
            }
            const bool is_diag = (ux != 0 && uy != 0);
            const int k_max = is_diag ? max_diag_k : max_cardinal_k;
            bool saw_hazard = false;
            for (int k = 1; k <= k_max; ++k) {
              const int nx = x + ux * k;
              const int ny = y + uy * k;
              if (!room.FootprintClearOfSolid(layer, nx, ny)) {
                break;  // Blocked by solid wall/block/shutter.
              }
              if (room.FootprintTouchesHazard(layer, nx, ny)) {
                saw_hazard = true;
              }
              if (k >= 2 && saw_hazard && room.FootWalkable(layer, nx, ny) &&
                  !StepRunsAlongEdge(x, y, nx, ny)) {
                try_visit(cur, EncodeFootState(ri, layer, nx, ny),
                          "feather_jump");
              }
            }
          }
        }
      }

      // 4. Extra foot edges (inter-room doors, open seams, stairs).
      if (auto it = ctx.foot_extra_edges.find(cur);
          it != ctx.foot_extra_edges.end()) {
        for (const auto& [nxt, mode] : it->second) {
          try_visit(cur, nxt, mode);
        }
      }

      // 5. Board a minecart at an adjacent stop tile.
      if (allow_cart && layer == 0) {
        if (auto it = ctx.foot_to_stop[static_cast<size_t>(ri)].find(cur);
            it != ctx.foot_to_stop[static_cast<size_t>(ri)].end()) {
          for (int cart_s : it->second) {
            try_visit(cur, cart_s, "board_cart");
          }
        }
      }
    } else {
      // On minecart:
      // 1. Directional rail movement (1-tile contiguous + 2-tile sparse over
      //    matching visual 2x2 piece).
      for (const auto& d : kDirs) {
        const int nx = x + d.dx;
        const int ny = y + d.dy;
        if (RailCellsConnect(room, x, y, nx, ny, d.mc_dir)) {
          try_visit(cur, EncodeCartState(ri, nx, ny), "cart");
        } else if (RailCellsConnectSparse2(room, x, y, d.dx, d.dy, d.mc_dir)) {
          try_visit(cur, EncodeCartState(ri, x + 2 * d.dx, y + 2 * d.dy),
                    "cart");
        }
      }

      // 2. Extra cart edges (inner/outer 0x80/0x81 doors, cross-room seams).
      if (auto it = ctx.cart_extra_edges.find(cur);
          it != ctx.cart_extra_edges.end()) {
        for (const auto& [nxt, mode] : it->second) {
          try_visit(cur, nxt, mode);
        }
      }

      // 3. Dismount onto any walkable dry apron adjacent to a stop tile.
      if (auto it = ctx.stop_to_foot[static_cast<size_t>(ri)].find(cur);
          it != ctx.stop_to_foot[static_cast<size_t>(ri)].end()) {
        for (int foot_s : it->second) {
          try_visit(cur, foot_s, "dismount_cart");
        }
      }
    }
  }

  return res;
}

BfsResult RunBfs(const GraphContext& ctx, const std::vector<int>& starts,
                 PathCapability cap, int restrict_room_idx = -1) {
  return RunBfs(ctx, starts,
                cap == PathCapability::kFootFeather ||
                    cap == PathCapability::kFootFeatherCart,
                cap == PathCapability::kFootFeatherCart, restrict_room_idx);
}

std::vector<PathWitnessStep> ReconstructWitness(const GraphContext& ctx,
                                                const BfsResult& bfs,
                                                int target_state) {
  std::vector<PathWitnessStep> steps;
  if (target_state < 0 ||
      static_cast<size_t>(target_state) >= bfs.dist.size() ||
      bfs.dist[static_cast<size_t>(target_state)] < 0) {
    return steps;
  }
  int cur = target_state;
  while (cur >= 0) {
    int ri = 0;
    bool on_cart = false;
    int layer = 0;
    int x = 0;
    int y = 0;
    DecodeState(cur, &ri, &on_cart, &layer, &x, &y);
    PathWitnessStep step;
    step.room_id = ctx.rooms[static_cast<size_t>(ri)].room_id;
    step.x = x;
    step.y = y;
    step.layer = layer;
    step.mode = bfs.via_mode[static_cast<size_t>(cur)];
    steps.push_back(std::move(step));
    cur = bfs.parent[static_cast<size_t>(cur)];
  }
  std::reverse(steps.begin(), steps.end());
  return steps;
}

// Compute rail-only shortest path between two rail coordinates to check whether
// a cart route connects two portals and whether that cart route crosses a
// pit/hazard or cart-only shutter.
struct RailPathInfo {
  bool connected = false;
  bool crosses_hazard_or_shutter = false;
  int steps = 0;
};

RailPathInfo FindRailOnlyConnection(const GraphContext& ctx, int start_room_idx,
                                    int start_rx, int start_ry,
                                    int end_room_idx, int end_rx, int end_ry,
                                    int restrict_room_idx) {
  RailPathInfo info;
  if (start_rx < 0 || start_ry < 0 || end_rx < 0 || end_ry < 0) {
    return info;
  }
  const int start_s = EncodeCartState(start_room_idx, start_rx, start_ry);
  const int end_s = EncodeCartState(end_room_idx, end_rx, end_ry);
  if (start_s == end_s) {
    info.connected = true;
    return info;
  }

  std::unordered_map<int, int> dist;
  std::unordered_map<int, int> parent;
  std::unordered_map<int, bool> edge_hazard;
  std::deque<int> q;
  dist[start_s] = 0;
  parent[start_s] = -1;
  q.push_back(start_s);

  auto push = [&](int cur, int nxt, bool haz) {
    if (restrict_room_idx >= 0 && (nxt / kStatesPerRoom) != restrict_room_idx) {
      return;
    }
    if (dist.count(nxt) > 0) {
      return;
    }
    dist[nxt] = dist[cur] + 1;
    parent[nxt] = cur;
    edge_hazard[nxt] = haz;
    q.push_back(nxt);
  };

  while (!q.empty()) {
    const int cur = q.front();
    q.pop_front();
    if (cur == end_s) {
      info.connected = true;
      info.steps = dist[cur];
      int walk = cur;
      while (walk >= 0) {
        int ri = 0;
        bool on_cart = false;
        int layer = 0;
        int x = 0;
        int y = 0;
        DecodeState(walk, &ri, &on_cart, &layer, &x, &y);
        if (ctx.rooms[static_cast<size_t>(ri)]
                .rail_over_hazard[static_cast<size_t>(y * kGrid + x)] ||
            edge_hazard[walk]) {
          info.crosses_hazard_or_shutter = true;
        }
        walk = parent[walk];
      }
      return info;
    }
    int ri = 0;
    bool on_cart = false;
    int layer = 0;
    int x = 0;
    int y = 0;
    DecodeState(cur, &ri, &on_cart, &layer, &x, &y);
    const auto& room = ctx.rooms[static_cast<size_t>(ri)];
    for (const auto& d : kDirs) {
      const int nx = x + d.dx;
      const int ny = y + d.dy;
      if (RailCellsConnect(room, x, y, nx, ny, d.mc_dir)) {
        push(cur, EncodeCartState(ri, nx, ny), false);
      } else if (RailCellsConnectSparse2(room, x, y, d.dx, d.dy, d.mc_dir)) {
        const bool mid_haz = room.rail_over_hazard[static_cast<size_t>(
            (y + d.dy) * kGrid + (x + d.dx))];
        push(cur, EncodeCartState(ri, x + 2 * d.dx, y + 2 * d.dy), mid_haz);
      }
    }
    if (auto it = ctx.cart_extra_edges.find(cur);
        it != ctx.cart_extra_edges.end()) {
      for (const auto& [nxt, mode] : it->second) {
        push(cur, nxt, mode == "cart_portal" || mode == "seam");
      }
    }
  }
  return info;
}

std::vector<int> PortalEntryStates(int room_idx, const DungeonPathPortal& p,
                                   bool include_cart) {
  std::vector<int> states;
  if (p.approach_x >= 0 && p.approach_y >= 0) {
    states.push_back(EncodeFootState(room_idx, p.approach_layer, p.approach_x,
                                     p.approach_y));
  }
  if (p.far_approach_x >= 0 && p.far_approach_y >= 0) {
    states.push_back(EncodeFootState(room_idx, p.approach_layer,
                                     p.far_approach_x, p.far_approach_y));
  }
  if (include_cart && p.rail_x >= 0 && p.rail_y >= 0) {
    states.push_back(EncodeCartState(room_idx, p.rail_x, p.rail_y));
  }
  return states;
}

int PickBestTargetState(const BfsResult& bfs,
                        const std::vector<int>& candidates) {
  int best = -1;
  int best_dist = std::numeric_limits<int>::max();
  for (int s : candidates) {
    if (s >= 0 && static_cast<size_t>(s) < bfs.dist.size() &&
        bfs.dist[static_cast<size_t>(s)] >= 0 &&
        bfs.dist[static_cast<size_t>(s)] < best_dist) {
      best_dist = bfs.dist[static_cast<size_t>(s)];
      best = s;
    }
  }
  return best;
}

void FinalizeFinding(DungeonPathAuditFinding& f) {
  if (f.location.empty()) {
    if (f.x >= 0 && f.y >= 0) {
      f.location = absl::StrFormat("room 0x%02X (%d,%d)", f.room_id, f.x, f.y);
    } else {
      f.location = absl::StrFormat("room 0x%02X", f.room_id);
    }
  }
  if (f.finding_key.empty()) {
    if (!f.from_portal_id.empty() && !f.to_portal_id.empty()) {
      f.finding_key = absl::StrFormat("path.%s.%s->%s", f.code,
                                      f.from_portal_id, f.to_portal_id);
    } else {
      f.finding_key =
          absl::StrFormat("path.%s.0x%02X.%d.%d", f.code, f.room_id, f.x, f.y);
    }
  }
}

void RunDoorCartMismatchChecks(const std::vector<PreparedRoom>& rooms,
                               std::vector<RoomPathAudit>& room_audits) {
  std::unordered_map<int, size_t> room_id_to_idx;
  for (size_t i = 0; i < rooms.size(); ++i) {
    room_id_to_idx[rooms[i].room_id] = i;
  }

  for (size_t ri = 0; ri < rooms.size(); ++ri) {
    const auto& room = rooms[ri];
    auto& out = room_audits[ri];

    for (const auto& door : room.doors) {
      const auto probe = ProbeDoorRailAlignment(room, door);
      const int cx = (door.ap_x0 + door.ap_x1) / 2;
      const int cy = (door.ap_y0 + door.ap_y1) / 2;
      const std::string door_pid =
          absl::StrFormat("0x%02X:door_%s_pos%d_0x%02X(%d,%d)", room.room_id,
                          DirShortName(door.direction), door.position,
                          door.raw_type, door.anchor_x, door.anchor_y);

      if (door.is_minecart_portal) {
        if (!probe.has_on_axis_rail) {
          DungeonPathAuditFinding f;
          f.code = "door_cart_mismatch";
          f.severity = MinecartAuditSeverity::kError;
          f.room_id = room.room_id;
          f.x = cx;
          f.y = cy;
          f.from_portal_id = door_pid;
          f.message =
              probe.has_off_axis_rail
                  ? absl::StrFormat(
                        "Minecart door 0x%02X (%s pos %d at (%d,%d)) has an "
                        "off-axis or misaligned rail approaching its aperture.",
                        door.raw_type, DirShortName(door.direction),
                        door.position, door.anchor_x, door.anchor_y)
                  : absl::StrFormat(
                        "Minecart door 0x%02X (%s pos %d at (%d,%d)) has no "
                        "aligned minecart rail connecting to its aperture.",
                        door.raw_type, DirShortName(door.direction),
                        door.position, door.anchor_x, door.anchor_y);
          FinalizeFinding(f);
          out.findings.push_back(std::move(f));
        }

        // Check outer partner compatibility when neighbor room is also audited.
        if (door.is_outer) {
          const int neighbor_id = door.target;
          auto it = room_id_to_idx.find(neighbor_id);
          if (it != room_id_to_idx.end()) {
            const auto& nb = rooms[it->second];
            const int opp = OppositeDir(door.direction);
            bool found_partner = false;
            bool compatible_partner = false;
            for (const auto& nd : nb.doors) {
              if (nd.target != room.room_id || nd.direction != opp) {
                continue;
              }
              if ((nd.position % 6) == (door.position % 6)) {
                found_partner = true;
                compatible_partner = nd.is_minecart_portal;
                break;
              }
            }
            if (!found_partner || !compatible_partner) {
              DungeonPathAuditFinding f;
              f.code = "door_cart_mismatch";
              f.severity = MinecartAuditSeverity::kError;
              f.room_id = room.room_id;
              f.target_room_id = neighbor_id;
              f.x = cx;
              f.y = cy;
              f.from_portal_id = door_pid;
              f.message =
                  found_partner
                      ? absl::StrFormat(
                            "Outer minecart door 0x%02X (%s pos %d) pairs with "
                            "non-minecart door in neighbor room 0x%02X.",
                            door.raw_type, DirShortName(door.direction),
                            door.position, neighbor_id)
                      : absl::StrFormat(
                            "Outer minecart door 0x%02X (%s pos %d) has no "
                            "matching opposite partner door in neighbor room "
                            "0x%02X.",
                            door.raw_type, DirShortName(door.direction),
                            door.position, neighbor_id);
              FinalizeFinding(f);
              out.findings.push_back(std::move(f));
            }
          }
        }
      } else {
        // Non-minecart door (`b1 < 0x80`): flag if a minecart rail runs
        // directly into the door aperture (within 1 tile of the doorway frame).
        const bool ns = (door.direction == kDirN || door.direction == kDirS);
        const uint8_t axis_mask = ns ? (kMinecartDirNorth | kMinecartDirSouth)
                                     : (kMinecartDirWest | kMinecartDirEast);
        bool rail_hits_frame = false;
        int hit_x = cx;
        int hit_y = cy;
        for (int y = door.ap_y0; y <= door.ap_y1 && !rail_hits_frame; ++y) {
          for (int x = door.ap_x0; x <= door.ap_x1; ++x) {
            if (!InBounds(x, y)) {
              continue;
            }
            const uint8_t r = room.rail[static_cast<size_t>(y * kGrid + x)];
            if (IsMinecartTrackCollisionTile(r) && !IsMinecartStopTile(r) &&
                (MinecartCollisionTileDirMask(r) & axis_mask) != 0) {
              rail_hits_frame = true;
              hit_x = x;
              hit_y = y;
              break;
            }
          }
        }
        if (rail_hits_frame) {
          DungeonPathAuditFinding f;
          f.code = "door_cart_mismatch";
          f.severity = MinecartAuditSeverity::kError;
          f.room_id = room.room_id;
          f.x = hit_x;
          f.y = hit_y;
          f.from_portal_id = door_pid;
          f.message = absl::StrFormat(
              "Minecart rail at (%d,%d) runs directly into non-minecart door "
              "0x%02X (%s pos %d); use OOSD 0x80 (portal_open) or 0x81 "
              "(portal_shutter) or cap the rail with a stop tile.",
              hit_x, hit_y, door.raw_type, DirShortName(door.direction),
              door.position);
          FinalizeFinding(f);
          out.findings.push_back(std::move(f));
        }
      }
    }
  }
}

bool ShouldFlagCartBypass(const DungeonPathPortal& a,
                          const DungeonPathPortal& b,
                          const RailPathInfo& rail_info, PathCapability min_cap,
                          int witness_steps) {
  if (min_cap != PathCapability::kFoot &&
      min_cap != PathCapability::kFootFeather) {
    return false;
  }
  if (!rail_info.connected) {
    return false;
  }
  // Ignore trivial <=4-step co-located portals (e.g. a border_opening and
  // rail_seam occupying the same opening).
  if (witness_steps <= 4) {
    return false;
  }
  // If the cart rail crosses a pit/hazard or a cart shutter/border seam, ANY
  // foot or Feather route between A and B bypasses the intended cart barrier!
  if (rail_info.crosses_hazard_or_shutter) {
    return true;
  }
  // Even without pits (e.g. un-pitted dry-sand rail rooms like $099), flag a
  // foot bypass when a substantial track run (>=10 rail tiles) connects two
  // distinct rail stations/seams that are >=8 walk steps apart. Avoid flagging
  // a dry approach lead-in between a station and a doorway on the same side of
  // a pit/wall.
  const bool a_rail_endpoint = (a.kind == "cart_stop" || a.kind == "rail_seam");
  const bool b_rail_endpoint = (b.kind == "cart_stop" || b.kind == "rail_seam");
  if (a_rail_endpoint && b_rail_endpoint && rail_info.steps >= 10 &&
      witness_steps >= 8) {
    return true;
  }
  return false;
}

uint16_t TraceToTileWord(const ObjectDrawer::TileTrace& trace) {
  uint16_t word = trace.tile_id & 0x03FF;
  word |= static_cast<uint16_t>((trace.flags >> 3) & 0x7) << 10;
  if (trace.flags & 0x4) {
    word |= 0x2000;
  }
  if (trace.flags & 0x1) {
    word |= 0x4000;
  }
  if (trace.flags & 0x2) {
    word |= 0x8000;
  }
  return word;
}

RoomTilemaps BuildTraceOnlyTilemaps(Rom* rom, const Room& room) {
  RoomTilemaps tilemaps;
  tilemaps.bg1.assign(kRoomTilemapWords, 0);
  tilemaps.bg2.assign(kRoomTilemapWords, 0);
  if (rom == nullptr || !rom->is_loaded()) {
    return tilemaps;
  }

  ObjectDrawer drawer(rom, room.id(), nullptr, nullptr);
  drawer.SetRoomGraphics(room);
  drawer.SetRoomTag2(static_cast<int>(room.tag2()));
  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);
  gfx::BackgroundBuffer buffer1(512, 512);
  gfx::BackgroundBuffer buffer2(512, 512);
  gfx::PaletteGroup palette_group;

  auto apply_trace = [&]() {
    for (const auto& t : trace) {
      if (t.x_tile < 0 || t.x_tile >= kGrid || t.y_tile < 0 ||
          t.y_tile >= kGrid) {
        continue;
      }
      const size_t pos = static_cast<size_t>(t.y_tile * kGrid + t.x_tile);
      const uint16_t word = TraceToTileWord(t);
      if (t.layer == RoomObject::BG2) {
        tilemaps.bg2[pos] = word;
      } else {
        tilemaps.bg1[pos] = word;
      }
    }
  };

  RoomLayout layout(rom);
  if (layout.LoadLayout(room.layout_id()).ok()) {
    for (auto obj : layout.GetObjects()) {
      obj.SetRom(rom);
      obj.layer_ = RoomObject::LayerType::BG1;
      trace.clear();
      if (drawer.DrawObject(obj, buffer1, buffer2, palette_group).ok()) {
        apply_trace();
      }
    }
  }
  for (int list = 0; list < 3; ++list) {
    for (auto obj : room.GetTileObjects()) {
      if (!UsesRoomObjectStream(obj)) {
        continue;
      }
      const int list_index = std::min<int>(obj.GetLayerValue(), 2);
      if (list_index != list) {
        continue;
      }
      obj.SetRom(rom);
      obj.layer_ =
          MapRoomObjectListIndexToDrawLayer(static_cast<uint8_t>(list));
      trace.clear();
      if (drawer.DrawObject(obj, buffer1, buffer2, palette_group).ok()) {
        apply_trace();
      }
    }
  }
  int door_idx = 0;
  for (const auto& door : room.GetDoors()) {
    ObjectDrawer::DoorDef def;
    def.type = door.type;
    def.direction = door.direction;
    def.position = door.position;
    trace = drawer.TraceDoorTiles(def, door_idx++);
    apply_trace();
  }
  return tilemaps;
}

bool HasNonZeroTileAttributes(const Rom& rom, uint8_t blockset) {
  const auto table = LoadUnderworldTileAttributeTable(rom, blockset);
  for (uint8_t v : table) {
    if (v != 0) {
      return true;
    }
  }
  return false;
}

}  // namespace

bool IsDungeonFootTerrain(uint8_t attribute) {
  return ClassifyTerrainAttr(attribute) == TerrainKind::kWalkable;
}

const char* PathCapabilityName(PathCapability capability) {
  switch (capability) {
    case PathCapability::kFoot:
      return "foot";
    case PathCapability::kFootFeather:
      return "feather";
    case PathCapability::kFootFeatherCart:
      return "cart";
    case PathCapability::kUnreachable:
      return "unreachable";
  }
  return "unreachable";
}

DungeonPathAuditReport AuditDungeonPaths(
    const std::vector<DungeonPathRoomInput>& room_inputs,
    const DungeonPathAuditOptions& options) {
  DungeonPathAuditReport report;
  report.feather_span_tiles = options.feather_span_tiles;

  std::vector<PreparedRoom> rooms;
  rooms.reserve(room_inputs.size());
  for (size_t i = 0; i < room_inputs.size(); ++i) {
    rooms.push_back(PrepareRoom(room_inputs[i], options, static_cast<int>(i)));
  }

  GraphContext ctx{rooms, options.feather_span_tiles};
  BuildBoardingTables(ctx);
  BuildExtraEdges(ctx, options.include_inter_room, options.room_count);

  report.rooms.resize(rooms.size());
  for (size_t ri = 0; ri < rooms.size(); ++ri) {
    const auto& room = rooms[ri];
    auto& out = report.rooms[ri];
    out.room_id = room.room_id;
    out.has_collision_maps = room.has_collision_maps;
    out.has_minecart_rails = room.rail_cells > 0;
    out.walkable_cells_upper = room.walkable_cells_upper;
    out.walkable_cells_lower = room.walkable_cells_lower;
    out.pit_cells_upper = room.pit_cells_upper;
    out.rail_cells = room.rail_cells;
    out.stop_tiles = room.stop_tiles;
    out.portals = room.portals;
  }

  // 1. Door <-> cart axis/type mismatch checks.
  RunDoorCartMismatchChecks(rooms, report.rooms);

  // 2. Intra-room portal-pair reachability & bypass checks.
  for (size_t ri = 0; ri < rooms.size(); ++ri) {
    const auto& room = rooms[ri];
    auto& out = report.rooms[ri];
    const size_t n_portals = room.portals.size();
    if (n_portals == 0) {
      continue;
    }

    // Track whether each portal is reachable from any other portal in the room.
    std::vector<bool> portal_has_any_connection(n_portals, false);

    // Precompute BFS from each portal (restricted to this room) for the 3
    // capability tiers.
    std::vector<BfsResult> bfs_foot(n_portals);
    std::vector<BfsResult> bfs_feather(n_portals);
    std::vector<BfsResult> bfs_cart(n_portals);
    for (size_t a = 0; a < n_portals; ++a) {
      const auto starts_foot =
          PortalEntryStates(static_cast<int>(ri), room.portals[a], false);
      const auto starts_cart =
          PortalEntryStates(static_cast<int>(ri), room.portals[a], true);
      bfs_foot[a] =
          RunBfs(ctx, starts_foot, PathCapability::kFoot, static_cast<int>(ri));
      bfs_feather[a] = RunBfs(ctx, starts_foot, PathCapability::kFootFeather,
                              static_cast<int>(ri));
      bfs_cart[a] = RunBfs(ctx, starts_cart, PathCapability::kFootFeatherCart,
                           static_cast<int>(ri));
    }

    for (size_t a = 0; a < n_portals; ++a) {
      for (size_t b = a + 1; b < n_portals; ++b) {
        const auto& pa = room.portals[a];
        const auto& pb = room.portals[b];

        const auto targets_foot =
            PortalEntryStates(static_cast<int>(ri), pb, false);
        const auto targets_cart =
            PortalEntryStates(static_cast<int>(ri), pb, true);

        DungeonPortalPairSummary pair;
        pair.from_room_id = room.room_id;
        pair.to_room_id = room.room_id;
        pair.from_portal_id = pa.id;
        pair.to_portal_id = pb.id;

        int hit_foot = PickBestTargetState(bfs_foot[a], targets_foot);
        int hit_feather = PickBestTargetState(bfs_feather[a], targets_foot);
        int hit_cart = PickBestTargetState(bfs_cart[a], targets_cart);

        if (hit_foot >= 0) {
          pair.min_capability = PathCapability::kFoot;
          pair.witness_path = ReconstructWitness(ctx, bfs_foot[a], hit_foot);
        } else if (hit_feather >= 0) {
          pair.min_capability = PathCapability::kFootFeather;
          pair.witness_path =
              ReconstructWitness(ctx, bfs_feather[a], hit_feather);
        } else if (hit_cart >= 0) {
          pair.min_capability = PathCapability::kFootFeatherCart;
          pair.witness_path = ReconstructWitness(ctx, bfs_cart[a], hit_cart);
        } else {
          pair.min_capability = PathCapability::kUnreachable;
        }

        if (pair.min_capability != PathCapability::kUnreachable) {
          portal_has_any_connection[a] = true;
          portal_has_any_connection[b] = true;
        }

        // Check direct rail connection between pa and pb (or via nearest
        // foot-reachable cart stop if one endpoint is a door/stair/chest).
        RailPathInfo rail_info;
        if (pa.rail_x >= 0 && pb.rail_x >= 0) {
          rail_info = FindRailOnlyConnection(
              ctx, static_cast<int>(ri), pa.rail_x, pa.rail_y,
              static_cast<int>(ri), pb.rail_x, pb.rail_y, static_cast<int>(ri));
        } else if (room.rail_cells > 0 && (pa.rail_x >= 0 || pb.rail_x >= 0)) {
          // One endpoint is a rail portal/stop and the other is a
          // door/stair/chest: check if any other stop reachable on foot from
          // the non-rail endpoint connects by rail over a hazard to the rail
          // endpoint.
          const int rail_end_x = (pa.rail_x >= 0) ? pa.rail_x : pb.rail_x;
          const int rail_end_y = (pa.rail_x >= 0) ? pa.rail_y : pb.rail_y;
          const size_t non_rail_idx = (pa.rail_x >= 0) ? b : a;
          for (size_t s = 0; s < n_portals; ++s) {
            if (s == a || s == b || room.portals[s].rail_x < 0 ||
                room.portals[s].approach_x < 0) {
              continue;
            }
            const int stop_foot_s = EncodeFootState(static_cast<int>(ri), 0,
                                                    room.portals[s].approach_x,
                                                    room.portals[s].approach_y);
            if (bfs_foot[non_rail_idx].dist[static_cast<size_t>(stop_foot_s)] >=
                0) {
              const auto candidate = FindRailOnlyConnection(
                  ctx, static_cast<int>(ri), rail_end_x, rail_end_y,
                  static_cast<int>(ri), room.portals[s].rail_x,
                  room.portals[s].rail_y, static_cast<int>(ri));
              if (candidate.connected && candidate.crosses_hazard_or_shutter) {
                rail_info = candidate;
                break;
              }
            }
          }
        }
        pair.cart_connected = rail_info.connected;
        pair.cart_crosses_hazard = rail_info.crosses_hazard_or_shutter;
        pair.cart_rail_steps = rail_info.steps;

        if (ShouldFlagCartBypass(pa, pb, rail_info, pair.min_capability,
                                 static_cast<int>(pair.witness_path.size()))) {
          DungeonPathAuditFinding f;
          f.code = (pair.min_capability == PathCapability::kFoot)
                       ? "cart_bypass_on_foot"
                       : "cart_bypass_with_feather";
          f.severity = MinecartAuditSeverity::kWarning;
          f.room_id = room.room_id;
          f.target_room_id = room.room_id;
          f.x = pa.x;
          f.y = pa.y;
          f.from_portal_id = pa.id;
          f.to_portal_id = pb.id;
          f.min_capability = pair.min_capability;
          f.witness_path = pair.witness_path;
          f.message = absl::StrFormat(
              "%s -> %s is bridged by a minecart track (%d rail tiles%s) but "
              "also has a modeled %s route (%zu witness samples). Review the "
              "intended entry and protected goal.",
              pa.id, pb.id, rail_info.steps,
              rail_info.crosses_hazard_or_shutter ? ", crossing pit/shutter"
                                                  : ", over dry floor",
              PathCapabilityName(pair.min_capability),
              pair.witness_path.size());
          FinalizeFinding(f);
          out.findings.push_back(std::move(f));
        }

        out.portal_pairs.push_back(std::move(pair));
      }
    }

    // Flag unreachable portals (either no walkable/rail approach at all, or
    // isolated from all other portals in a multi-portal room).
    for (size_t i = 0; i < n_portals; ++i) {
      const auto& p = room.portals[i];
      const bool no_entry = (p.approach_x < 0 && p.rail_x < 0);
      const bool isolated = (n_portals > 1 && !portal_has_any_connection[i]);
      if (no_entry || isolated) {
        // When auditing multiple rooms, skip flagging a portal as isolated if
        // it is an outer border portal that may only connect via another room
        // (checked below in inter-room pass).
        if (!no_entry && options.include_inter_room && rooms.size() > 1 &&
            p.is_outer) {
          continue;
        }
        DungeonPathAuditFinding f;
        f.code = "unreachable_portal";
        f.severity = MinecartAuditSeverity::kError;
        f.room_id = room.room_id;
        f.x = p.x;
        f.y = p.y;
        f.from_portal_id = p.id;
        f.min_capability = PathCapability::kUnreachable;
        f.message =
            no_entry
                ? absl::StrFormat(
                      "Portal %s (%s) has no walkable or rail approach tile.",
                      p.id, p.label)
                : absl::StrFormat(
                      "Portal %s (%s) is isolated and unreachable from all "
                      "other portals in room 0x%02X even with "
                      "foot+feather+cart.",
                      p.id, p.label, room.room_id);
        FinalizeFinding(f);
        out.findings.push_back(std::move(f));
      }
    }
  }

  // 3. Inter-room multi-room reachability & cross-room bypass analysis.
  if (options.include_inter_room && rooms.size() > 1) {
    // Choose start room/portal (from --entrance if set, else first portal of
    // first room).
    int start_ri = 0;
    int start_pi = -1;
    if (options.start_room_id >= 0) {
      for (size_t ri = 0; ri < rooms.size(); ++ri) {
        if (rooms[ri].room_id == options.start_room_id) {
          start_ri = static_cast<int>(ri);
          break;
        }
      }
    }
    const auto& start_room = rooms[static_cast<size_t>(start_ri)];
    for (size_t pi = 0; pi < start_room.portals.size(); ++pi) {
      if (start_room.portals[pi].kind == "entrance") {
        start_pi = static_cast<int>(pi);
        break;
      }
    }
    if (start_pi < 0 && !start_room.portals.empty()) {
      start_pi = 0;
    }

    if (start_pi >= 0) {
      const auto& anchor = start_room.portals[static_cast<size_t>(start_pi)];
      const auto starts_foot = PortalEntryStates(start_ri, anchor, false);
      const auto starts_cart = PortalEntryStates(start_ri, anchor, true);
      const BfsResult global_foot =
          RunBfs(ctx, starts_foot, PathCapability::kFoot);
      const BfsResult global_feather =
          RunBfs(ctx, starts_foot, PathCapability::kFootFeather);
      const BfsResult global_cart =
          RunBfs(ctx, starts_cart, PathCapability::kFootFeatherCart);

      for (size_t ri = 0; ri < rooms.size(); ++ri) {
        if (static_cast<int>(ri) == start_ri) {
          continue;
        }
        const auto& target_room = rooms[ri];
        for (const auto& tp : target_room.portals) {
          // Summarize room-entry / landmark portals (doors, border openings,
          // rail seams, stairs, chests) to keep cross-room output focused.
          if (tp.kind == "cart_stop") {
            continue;
          }
          const auto t_foot =
              PortalEntryStates(static_cast<int>(ri), tp, false);
          const auto t_cart = PortalEntryStates(static_cast<int>(ri), tp, true);
          int hf = PickBestTargetState(global_foot, t_foot);
          int hj = PickBestTargetState(global_feather, t_foot);
          int hc = PickBestTargetState(global_cart, t_cart);

          DungeonPortalPairSummary pair;
          pair.from_room_id = anchor.room_id;
          pair.to_room_id = tp.room_id;
          pair.from_portal_id = anchor.id;
          pair.to_portal_id = tp.id;
          if (hf >= 0) {
            pair.min_capability = PathCapability::kFoot;
            pair.witness_path = ReconstructWitness(ctx, global_foot, hf);
          } else if (hj >= 0) {
            pair.min_capability = PathCapability::kFootFeather;
            pair.witness_path = ReconstructWitness(ctx, global_feather, hj);
          } else if (hc >= 0) {
            pair.min_capability = PathCapability::kFootFeatherCart;
            pair.witness_path = ReconstructWitness(ctx, global_cart, hc);
          } else {
            pair.min_capability = PathCapability::kUnreachable;
          }
          report.inter_room_pairs.push_back(std::move(pair));
        }
      }
    }

    // Cross-room cart-seam bypass check: for each adjacent pair (A, B) linked
    // by a minecart rail seam or OOSD 0x80/0x81 portal, check whether foot or
    // feather can cross from A's rail station/portal into B's rail
    // station/portal without riding the cart!
    std::unordered_map<int, size_t> room_id_to_idx;
    for (size_t i = 0; i < rooms.size(); ++i) {
      room_id_to_idx[rooms[i].room_id] = i;
    }
    std::set<std::pair<int, int>> checked_adj;
    for (size_t ri = 0; ri < rooms.size(); ++ri) {
      const auto& room_a = rooms[ri];
      for (int dir : {kDirS, kDirE}) {
        const int nb_id =
            DungeonNeighborRoom(room_a.room_id, dir, options.room_count);
        auto it = room_id_to_idx.find(nb_id);
        if (it == room_id_to_idx.end()) {
          continue;
        }
        const size_t rj = it->second;
        const auto& room_b = rooms[rj];
        if (!checked_adj.insert({room_a.room_id, room_b.room_id}).second) {
          continue;
        }
        // Look for a rail_seam or minecart_portal linking room_a -> room_b.
        const DungeonPathPortal* seam_a = nullptr;
        const DungeonPathPortal* seam_b = nullptr;
        for (const auto& p : room_a.portals) {
          if (p.is_outer && p.door_direction == dir && p.rail_x >= 0 &&
              (p.kind == "rail_seam" || p.is_minecart_portal)) {
            seam_a = &p;
            break;
          }
        }
        for (const auto& p : room_b.portals) {
          if (p.is_outer && p.door_direction == OppositeDir(dir) &&
              p.rail_x >= 0 &&
              (p.kind == "rail_seam" || p.is_minecart_portal)) {
            seam_b = &p;
            break;
          }
        }
        if (seam_a == nullptr || seam_b == nullptr) {
          continue;
        }
        // Check if A and B are actually rail-connected across this seam.
        const auto rail_info = FindRailOnlyConnection(
            ctx, static_cast<int>(ri), seam_a->rail_x, seam_a->rail_y,
            static_cast<int>(rj), seam_b->rail_x, seam_b->rail_y,
            /*restrict_room_idx=*/-1);
        if (!rail_info.connected) {
          continue;
        }
        // Find a walkable foot anchor near seam_a (or a cart stop on A's side)
        // and near seam_b (or a cart stop on B's side).
        auto find_foot_anchor =
            [&](size_t r_idx,
                const DungeonPathPortal* s) -> std::optional<int> {
          if (s->approach_x >= 0) {
            return EncodeFootState(static_cast<int>(r_idx), s->approach_layer,
                                   s->approach_x, s->approach_y);
          }
          for (const auto& p : rooms[r_idx].portals) {
            if (p.kind == "cart_stop" && p.approach_x >= 0) {
              const auto r = FindRailOnlyConnection(
                  ctx, static_cast<int>(r_idx), s->rail_x, s->rail_y,
                  static_cast<int>(r_idx), p.rail_x, p.rail_y,
                  static_cast<int>(r_idx));
              if (r.connected) {
                return EncodeFootState(static_cast<int>(r_idx), 0, p.approach_x,
                                       p.approach_y);
              }
            }
          }
          return std::nullopt;
        };
        const auto foot_a = find_foot_anchor(ri, seam_a);
        const auto foot_b = find_foot_anchor(rj, seam_b);
        if (!foot_a.has_value() || !foot_b.has_value()) {
          continue;
        }
        const BfsResult bf = RunBfs(ctx, {*foot_a}, PathCapability::kFoot);
        const BfsResult bj =
            RunBfs(ctx, {*foot_a}, PathCapability::kFootFeather);
        if (bf.dist[static_cast<size_t>(*foot_b)] >= 0 ||
            bj.dist[static_cast<size_t>(*foot_b)] >= 0) {
          const bool on_foot = bf.dist[static_cast<size_t>(*foot_b)] >= 0;
          DungeonPathAuditFinding f;
          f.code = on_foot ? "cart_bypass_on_foot" : "cart_bypass_with_feather";
          f.severity = MinecartAuditSeverity::kWarning;
          f.room_id = room_a.room_id;
          f.target_room_id = room_b.room_id;
          f.x = seam_a->x;
          f.y = seam_a->y;
          f.from_portal_id = seam_a->id;
          f.to_portal_id = seam_b->id;
          f.min_capability =
              on_foot ? PathCapability::kFoot : PathCapability::kFootFeather;
          f.witness_path = ReconstructWitness(ctx, on_foot ? bf : bj, *foot_b);
          f.message = absl::StrFormat(
              "Cross-room rail seam %s -> %s (0x%02X -> 0x%02X) has a modeled "
              "%s route "
              "(%zu witness samples). Review the intended entry and protected "
              "goal.",
              seam_a->id, seam_b->id, room_a.room_id, room_b.room_id,
              PathCapabilityName(f.min_capability), f.witness_path.size());
          FinalizeFinding(f);
          report.inter_room_findings.push_back(std::move(f));
        }
      }
    }
  }

  for (const auto& r : report.rooms) {
    for (const auto& f : r.findings) {
      report.all_findings.push_back(f);
    }
  }
  for (const auto& f : report.inter_room_findings) {
    report.all_findings.push_back(f);
  }
  return report;
}

namespace {
std::vector<DungeonPathRoomInput> LoadPathInputs(
    Rom* rom, const std::vector<int>& room_ids, int room_count,
    bool require_complete_input = false) {
  std::unique_ptr<GameData> game_data;
  bool game_data_loaded = false;
  if (rom != nullptr && rom->is_loaded() && HasNonZeroTileAttributes(*rom, 0)) {
    game_data = std::make_unique<GameData>();
    if (LoadGameData(*rom, *game_data).ok()) {
      game_data_loaded = true;
    }
  }

  std::vector<DungeonPathRoomInput> inputs;
  inputs.reserve(room_ids.size());
  for (int room_id : room_ids) {
    DungeonPathRoomInput input;
    input.room_id = room_id;
    if (rom == nullptr || !rom->is_loaded()) {
      inputs.push_back(std::move(input));
      continue;
    }

    Room room = LoadRoomHeaderFromRom(rom, room_id);
    room.LoadObjects();
    input.objects = room.GetTileObjects();
    input.doors = room.GetDoors();
    const auto links = CollectLoadedRoomLinkFacts(room, nullptr);
    for (const auto& door : links.doors) {
      if (door.cardinal) {
        input.door_targets[door.source_index] = door.cardinal->destination;
      } else if (door.role == RoomDoorRole::kTeleport && links.transitions) {
        input.door_targets[door.source_index] =
            door.direction == kDirE ? links.transitions->east_door.destination
                                    : links.transitions->west_door.destination;
      }
    }
    input.stair_slots_by_object.assign(input.objects.size(), -1);

    auto cmap = LoadCustomCollisionMap(rom, room_id);
    // A vanilla-size ROM has no Oracle pointer table. When the table exists,
    // a decoding error must not silently turn a corrupt override into dry floor.
    if (require_complete_input &&
        (!room.object_load_status().ok() ||
         (!cmap.ok() && rom->size() > kCustomCollisionRoomPointers))) {
      inputs.push_back(std::move(input));
      continue;
    }
    if (cmap.ok() && cmap.value().has_data) {
      input.custom_collision = std::move(cmap.value());
    }

    const bool has_attrs = HasNonZeroTileAttributes(*rom, room.blockset());
    if (has_attrs) {
      RoomTilemaps tilemaps;
      if (game_data_loaded) {
        room.SetGameData(game_data.get());
        room.LoadRoomGraphics();
        room.RenderRoomGraphics();
        tilemaps = ComposeYazeRoomTilemaps(room);
      } else {
        tilemaps = BuildTraceOnlyTilemaps(rom, room);
      }
      const RoomCollisionMaps maps = ComputeRoomCollisionMaps(
          *rom, MakeRoomCollisionInput(room, tilemaps));
      std::copy(maps.attributes.begin(), maps.attributes.begin() + kGridCells,
                input.upper_collision.begin());
      std::copy(maps.attributes.begin() + kGridCells,
                maps.attributes.begin() + 2 * kGridCells,
                input.lower_collision.begin());
      input.has_collision_maps = true;

      // Resolve header staircase targets using the same replay as
      // CollectRoomLinkFacts.
      RoomLayout layout(rom);
      if (layout.LoadLayout(room.layout_id()).ok()) {
        auto col_in = MakeRoomCollisionInput(room, tilemaps);
        const auto& layout_objs = layout.GetObjects();
        col_in.objects.insert(col_in.objects.begin(), layout_objs.begin(),
                              layout_objs.end());
        const size_t prefix = layout_objs.size();
        const auto resolutions = ResolveVanillaStaircaseSlots(*rom, col_in);
        for (const auto& res : resolutions) {
          if (res.object_index < prefix ||
              res.object_index - prefix >= input.objects.size()) {
            continue;
          }
          if (res.slot &&
              !StaircaseTouchesCustomCollision(col_in.objects[res.object_index],
                                               input.custom_collision)) {
            const int slot = *res.slot;
            input.stair_slots_by_object[res.object_index - prefix] = slot;
            const auto transition = ResolveDungeonTransition(
                *rom, room_id, slot + 1, room.staircase_room(slot));
            if (IsDungeonRoomId(transition.destination, room_count)) {
              input.stair_targets[slot] = transition.destination;
            }
          }
        }
      }
    }

    inputs.push_back(std::move(input));
  }

  return inputs;
}
}  // namespace

DungeonPathAuditReport AuditDungeonPathsFromRom(
    Rom* rom, const std::vector<int>& room_ids,
    const DungeonPathAuditOptions& options) {
  auto resolved = options;
  if (rom && rom->is_loaded())
    resolved.room_count = ResolveRoomCount(rom->vector());
  return AuditDungeonPaths(LoadPathInputs(rom, room_ids, resolved.room_count),
                           resolved);
}

namespace {
absl::StatusOr<std::vector<int>> ResolveKitEndpoint(
    const std::vector<PreparedRoom>& rooms, const KitRouteEndpoint& endpoint,
    bool start) {
  std::vector<int> states;
  int matches = 0;
  for (size_t i = 0; i < rooms.size(); ++i) {
    const auto& room = rooms[i];
    if (endpoint.portal.empty()) {
      if (room.room_id != endpoint.room)
        continue;
      ++matches;
      if (endpoint.layer < 0 || endpoint.layer > 1 ||
          !InFootBounds(endpoint.x, endpoint.y))
        return absl::InvalidArgumentError(
            "Anchor must fit a 2x2 footprint on layer 0 or 1");
      if (room.FootWalkable(endpoint.layer, endpoint.x, endpoint.y))
        states.push_back(
            EncodeFootState(i, endpoint.layer, endpoint.x, endpoint.y));
    } else {
      for (const auto& portal : room.portals) {
        if (portal.id != endpoint.portal)
          continue;
        ++matches;
        states = PortalEntryStates(i, portal, /*include_cart=*/false);
      }
    }
  }
  if (matches != 1)
    return absl::InvalidArgumentError(
        "Endpoint must identify exactly one portal or selected room");
  if (start && states.size() > 1)
    return absl::InvalidArgumentError(
        "Start portal has two faces; specify its room@x,y,layer anchor");
  return states;
}
}  // namespace

absl::StatusOr<DungeonKitRouteResult> FindDungeonKitRoute(
    const std::vector<DungeonPathRoomInput>& inputs,
    const DungeonKitRouteQuery& query, const DungeonPathAuditOptions& options) {
  if (inputs.empty() || inputs.size() > kMaxKitRouteRooms ||
      options.feather_span_tiles < 0 || options.feather_span_tiles > 16 ||
      query.withheld.count("foot"))
    return absl::InvalidArgumentError(
        "Kit routes require 1..16 rooms, foot traversal, and feather span "
        "0..16");
  std::set<int> room_ids;
  DungeonKitRouteResult result;
  for (const auto& input : inputs) {
    if (!IsDungeonRoomId(input.room_id, options.room_count) ||
        !room_ids.insert(input.room_id).second)
      return absl::InvalidArgumentError("Invalid or duplicate kit route room");
    if (!input.has_collision_maps)
      result.missing_collision_rooms.push_back(input.room_id);
  }
  const auto active = [&](const std::string& name) {
    return query.inventory.count(name) && !query.withheld.count(name);
  };
  for (const auto& name : query.inventory)
    if (active(name) && name != "cart" && name != "feather" && name != "foot")
      result.unmodeled_inventory.insert(name);
  if (!result.missing_collision_rooms.empty()) {
    result.reason = "Collision maps are missing for selected rooms";
    return result;
  }

  std::vector<PreparedRoom> rooms;
  rooms.reserve(inputs.size());
  for (const auto& input : inputs)
    rooms.push_back(PrepareRoom(input, options, rooms.size()));
  auto starts = ResolveKitEndpoint(rooms, query.from, true);
  if (!starts.ok())
    return starts.status();
  auto targets = ResolveKitEndpoint(rooms, query.to, false);
  if (!targets.ok())
    return targets.status();
  if (starts->empty() || targets->empty()) {
    result.reason = "Endpoint has no walkable 2x2 foot anchor";
    return result;
  }
  GraphContext ctx{rooms, options.feather_span_tiles};
  BuildBoardingTables(ctx);
  BuildExtraEdges(ctx, options.include_inter_room, options.room_count,
                  /*exact_stairs=*/true);
  const auto bfs = RunBfs(ctx, *starts, active("feather"), active("cart"), -1);
  result.states_reached =
      std::count_if(bfs.dist.begin(), bfs.dist.end(),
                    [](int distance) { return distance >= 0; });
  int hit = PickBestTargetState(bfs, *targets);
  if (hit >= 0) {
    result.status = KitRouteStatus::kPotentialRoute;
    result.reason =
        "A modeled route reaches the goal foot anchor with the admitted "
        "actions";
    result.witness = ReconstructWitness(ctx, bfs, hit);
  } else if (!result.unmodeled_inventory.empty()) {
    result.reason =
        "No modeled witness; active inventory contains unmodeled mechanics";
  } else {
    result.status = KitRouteStatus::kAbsentInModel;
    result.reason =
        "The finite selected-room graph has no route for the modeled kit";
  }
  return result;
}

absl::StatusOr<DungeonKitRouteResult> FindDungeonKitRouteFromRom(
    Rom& rom, const std::vector<int>& ids, const DungeonKitRouteQuery& query,
    const DungeonPathAuditOptions& options) {
  auto resolved = options;
  if (!rom.is_loaded() || ids.empty() || ids.size() > kMaxKitRouteRooms)
    return absl::InvalidArgumentError(
        "Select 1..16 rooms from a loaded cartridge");
  resolved.room_count = ResolveRoomCount(rom.vector());
  for (int id : ids) {
    if (!IsDungeonRoomId(id, resolved.room_count))
      return absl::InvalidArgumentError("Kit route room outside cartridge");
    auto stream = InspectDungeonObjectStream(rom, id);
    if (!stream.ok())
      return stream.status();
  }
  return FindDungeonKitRoute(LoadPathInputs(&rom, ids, resolved.room_count,
                                            /*require_complete_input=*/true),
                             query, resolved);
}

std::vector<int> DiscoverDungeonRoomsFromEntrance(
    Rom* rom, int entrance_id, DungeonPathAuditOptions* out_options,
    int max_rooms) {
  std::vector<int> result;
  if (rom == nullptr || !rom->is_loaded() || entrance_id < 0) {
    return result;
  }
  const int room_count = ResolveRoomCount(rom->vector());
  RoomEntrance entrance(rom, static_cast<uint8_t>(entrance_id),
                        /*is_spawn_point=*/false);
  if (!entrance.load_status().ok() ||
      !IsDungeonRoomId(entrance.room_, room_count)) {
    return result;
  }

  if (out_options != nullptr) {
    out_options->start_room_id = entrance.room_;
    const int tx = static_cast<int>(entrance.x_position_ / 8) % kGrid;
    const int ty = static_cast<int>(entrance.y_position_ / 8) % kGrid;
    out_options->start_x = std::clamp(tx, 0, kGrid - 2);
    out_options->start_y = std::clamp(ty, 0, kGrid - 2);
    out_options->start_layer = (entrance.ladder_bg_ & 0x01) ? 1 : 0;
  }

  RoomLinkFactsCache cache(rom);
  const auto lookup = cache.AsLookup();
  std::deque<int> q;
  std::unordered_set<int> visited;
  q.push_back(entrance.room_);
  visited.insert(entrance.room_);

  while (!q.empty() && static_cast<int>(result.size()) < max_rooms) {
    const int rid = q.front();
    q.pop_front();
    result.push_back(rid);

    const auto links = CollectRoomLinks(rid, lookup, {}, room_count);
    for (const auto& link : links) {
      if (!link.strong || !IsDungeonRoomId(link.to, room_count)) {
        continue;
      }
      if (link.kind != RoomReferenceKind::kDoor &&
          link.kind != RoomReferenceKind::kTeleportDoor &&
          link.kind != RoomReferenceKind::kStair) {
        continue;
      }
      if (visited.insert(link.to).second) {
        q.push_back(link.to);
      }
    }

    // Also follow aligned custom-collision border rail seams so rooms linked
    // only by minecart tunnels (without encoded Room::Door) are discovered.
    auto cmap = LoadCustomCollisionMap(rom, rid);
    if (cmap.ok() && cmap.value().has_data) {
      const auto& tiles = cmap.value().tiles;
      for (int dir = 0; dir < 4; ++dir) {
        const int nb = DungeonNeighborRoom(rid, dir, room_count);
        if (nb < 0 || visited.count(nb) > 0) {
          continue;
        }
        const uint8_t mc_dir = DoorDirToMinecartDir(dir);
        bool touches_edge = false;
        for (int along = 0; along < kGrid && !touches_edge; ++along) {
          const int gx = (dir == kDirW)   ? 0
                         : (dir == kDirE) ? (kGrid - 1)
                                          : along;
          const int gy = (dir == kDirN)   ? 0
                         : (dir == kDirS) ? (kGrid - 1)
                                          : along;
          const uint8_t t = tiles[static_cast<size_t>(gy * kGrid + gx)];
          if (IsMinecartTrackCollisionTile(t) &&
              (MinecartCollisionTileDirMask(t) & mc_dir) != 0) {
            touches_edge = true;
          }
        }
        if (touches_edge && visited.insert(nb).second) {
          q.push_back(nb);
        }
      }
    }
  }
  return result;
}

}  // namespace yaze::zelda3
