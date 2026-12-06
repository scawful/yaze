#include "zelda3/dungeon/minecart_audit.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/types/snes_palette.h"
#include "rom/rom.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/dungeon/track_collision_generator.h"

namespace yaze::zelda3 {

namespace {

constexpr int kGridSize = 64;
constexpr int kGridCells = kGridSize * kGridSize;

struct DirStep {
  uint8_t dir;
  int dx;
  int dy;
};

constexpr std::array<DirStep, 4> kDirSteps = {{
    {kMinecartDirNorth, 0, -1},
    {kMinecartDirSouth, 0, 1},
    {kMinecartDirWest, -1, 0},
    {kMinecartDirEast, 1, 0},
}};

DirStep StepForDir(uint8_t dir) {
  for (const auto& step : kDirSteps) {
    if (step.dir == dir) {
      return step;
    }
  }
  return {kMinecartDirNone, 0, 0};
}

bool InBounds(int x, int y) {
  return x >= 0 && x < kGridSize && y >= 0 && y < kGridSize;
}

bool IsOnBorderForDir(int x, int y, uint8_t dir) {
  switch (dir) {
    case kMinecartDirNorth:
      return y == 0;
    case kMinecartDirSouth:
      return y == kGridSize - 1;
    case kMinecartDirWest:
      return x == 0;
    case kMinecartDirEast:
      return x == kGridSize - 1;
    default:
      return false;
  }
}

bool IsStopTileValue(uint8_t v) {
  return IsMinecartStopTile(v);
}
bool IsSwitchTileValue(uint8_t v) {
  return IsMinecartSwitchTile(v);
}
bool IsNonStopTrackTile(uint8_t v) {
  return IsMinecartTrackCollisionTile(v) && !IsMinecartStopTile(v);
}

const char* StopTileDisplayName(uint8_t v) {
  switch (v) {
    case 0xB7:
      return "StopNorth";
    case 0xB8:
      return "StopSouth";
    case 0xB9:
      return "StopWest";
    case 0xBA:
      return "StopEast";
    default:
      return "Stop";
  }
}

std::string FormatIssueString(const MinecartAuditFinding& finding) {
  return absl::StrFormat("[%s] %s: %s",
                         MinecartAuditSeverityName(finding.severity),
                         finding.code, finding.message);
}

void AppendFinding(RoomMinecartAudit& audit, MinecartAuditFinding finding,
                   bool append_formatted_issue = true) {
  if (finding.location.empty()) {
    if (finding.x >= 0 && finding.y >= 0) {
      finding.location = absl::StrFormat("room 0x%02X (%d,%d)", finding.room_id,
                                         finding.x, finding.y);
    } else {
      finding.location = absl::StrFormat("room 0x%02X", finding.room_id);
    }
  }
  if (finding.finding_key.empty()) {
    if (finding.neighbor_room_id >= 0) {
      finding.finding_key = absl::StrFormat(
          "minecart.%s.0x%02X.0x%02X.%d.%d", finding.code, finding.room_id,
          finding.neighbor_room_id, finding.x, finding.y);
    } else {
      finding.finding_key =
          absl::StrFormat("minecart.%s.0x%02X.%d.%d", finding.code,
                          finding.room_id, finding.x, finding.y);
    }
  }
  if (append_formatted_issue) {
    audit.issues.push_back(FormatIssueString(finding));
  }
  audit.findings.push_back(std::move(finding));
}

struct TrackVisualPiece {
  int object_id = 0;
  int subtype = 0;
  int x = 0;
  int y = 0;
  int w = 2;
  int h = 2;
  int layer = 0;
  uint8_t ports = kMinecartDirNone;
  bool is_resizable = false;

  bool Contains(int cx, int cy) const {
    return cx >= x && cx < x + w && cy >= y && cy < y + h;
  }

  bool TouchesBorder(uint8_t dir) const {
    switch (dir) {
      case kMinecartDirNorth:
        return y <= 0;
      case kMinecartDirSouth:
        return y + h >= kGridSize;
      case kMinecartDirWest:
        return x <= 0;
      case kMinecartDirEast:
        return x + w >= kGridSize;
      default:
        return false;
    }
  }
};

bool RangesOverlap(int a0, int a1, int b0, int b1) {
  return a0 < b1 && b0 < a1;
}

bool VisualPiecesConnect(const TrackVisualPiece& a, const TrackVisualPiece& b) {
  // Overlapping pieces with any compatible axis.
  if (RangesOverlap(a.x, a.x + a.w, b.x, b.x + b.w) &&
      RangesOverlap(a.y, a.y + a.h, b.y, b.y + b.h)) {
    return (a.ports & b.ports) != 0 ||
           ((a.ports & kMinecartDirNorth) && (b.ports & kMinecartDirSouth)) ||
           ((a.ports & kMinecartDirSouth) && (b.ports & kMinecartDirNorth)) ||
           ((a.ports & kMinecartDirWest) && (b.ports & kMinecartDirEast)) ||
           ((a.ports & kMinecartDirEast) && (b.ports & kMinecartDirWest));
  }
  // A immediately North of B.
  if (a.y + a.h == b.y && RangesOverlap(a.x, a.x + a.w, b.x, b.x + b.w) &&
      (a.ports & kMinecartDirSouth) && (b.ports & kMinecartDirNorth)) {
    return true;
  }
  // A immediately South of B.
  if (b.y + b.h == a.y && RangesOverlap(a.x, a.x + a.w, b.x, b.x + b.w) &&
      (a.ports & kMinecartDirNorth) && (b.ports & kMinecartDirSouth)) {
    return true;
  }
  // A immediately West of B.
  if (a.x + a.w == b.x && RangesOverlap(a.y, a.y + a.h, b.y, b.y + b.h) &&
      (a.ports & kMinecartDirEast) && (b.ports & kMinecartDirWest)) {
    return true;
  }
  // A immediately East of B.
  if (b.x + b.w == a.x && RangesOverlap(a.y, a.y + a.h, b.y, b.y + b.h) &&
      (a.ports & kMinecartDirWest) && (b.ports & kMinecartDirEast)) {
    return true;
  }
  return false;
}

bool IsCartStopCustomObject(const RoomObject& obj) {
  const int subtype = obj.size_ & 0x1F;
  std::string filename =
      CustomObjectManager::Get().ResolveFilename(obj.id_, subtype);
  if (filename.empty()) {
    const auto files = CustomObjectManager::Get().GetEffectiveFileList(obj.id_);
    if (subtype >= 0 && static_cast<size_t>(subtype) < files.size()) {
      filename = files[static_cast<size_t>(subtype)];
    }
  }
  if (filename.empty()) {
    return false;
  }
  const std::string lower = absl::AsciiStrToLower(filename);
  return lower.find("cart_stop") != std::string::npos ||
         lower.find("cartstop") != std::string::npos ||
         lower.find("bumper") != std::string::npos;
}

bool IsSolidBumperRoomObject(const RoomObject& obj) {
  if ((obj.options() & ObjectOption::Block) != ObjectOption::Nothing) {
    return true;
  }
  const int id = obj.id_;
  // Walls, corners, diagonals.
  if ((id >= 0x0001 && id <= 0x0004) || (id >= 0x0009 && id <= 0x0014) ||
      (id >= 0x0061 && id <= 0x0064) || (id >= 0x0100 && id <= 0x010F)) {
    return true;
  }
  // Blocks, pillars, statues, table rocks, boulders, hammer pegs, braziers.
  if (id == 0x005E || id == 0x005F || id == 0x0071 || id == 0x0073 ||
      id == 0x0075 || id == 0x0096 || id == 0x00BD || id == 0x00DD ||
      (id >= 0x0118 && id <= 0x011C) || id == 0x0F96 || id == 0x0FAC) {
    return true;
  }
  // Oracle 0x31 subtype 15 is small_statue.bin (solid decorative prop).
  if (id == 0x0031 && (obj.size_ & 0x1F) == 15) {
    return true;
  }
  return false;
}

struct ObjectBox {
  int x = 0;
  int y = 0;
  int w = 1;
  int h = 1;
  bool is_cart_stop = false;

  bool Contains(int cx, int cy) const {
    return cx >= x && cx < x + w && cy >= y && cy < y + h;
  }
};

ObjectBox ResolveObjectBox(const RoomObject& obj, bool is_cart_stop) {
  ObjectBox box;
  box.is_cart_stop = is_cart_stop;
  if (is_cart_stop) {
    // CartStop (Data/cart_stop.bin) is a 2x2 custom object.
    box.x = obj.x_;
    box.y = obj.y_;
    box.w = 2;
    box.h = 2;
    return box;
  }
  const auto dims = DimensionService::Get().GetDimensions(obj);
  box.x = obj.x_ + dims.offset_x_tiles;
  box.y = obj.y_ + dims.offset_y_tiles;
  box.w = std::max(1, dims.width_tiles);
  box.h = std::max(1, dims.height_tiles);
  return box;
}

// Disjoint-set union for connected component analysis (both intra-room and
// cross-room).
class UnionFind {
 public:
  explicit UnionFind(size_t n) : parent_(n) {
    for (size_t i = 0; i < n; ++i) {
      parent_[i] = i;
    }
  }
  size_t Find(size_t x) {
    while (parent_[x] != x) {
      parent_[x] = parent_[parent_[x]];
      x = parent_[x];
    }
    return x;
  }
  void Unite(size_t a, size_t b) {
    a = Find(a);
    b = Find(b);
    if (a != b) {
      parent_[b] = a;
    }
  }

 private:
  std::vector<size_t> parent_;
};

// Per-room extracted geometry reused across intra-room checks and cross-room
// seam/component checks.
struct RoomRailAnalysis {
  int room_id = 0;
  std::array<uint8_t, kGridCells> effective_col{};
  std::array<bool, kGridCells> from_resizable_stamp{};
  std::array<uint8_t, kGridCells> visual_ports{};
  std::vector<TrackVisualPiece> visual_pieces;
  std::vector<ObjectBox> bumper_objects;
  std::array<bool, kGridCells> has_solid_tile{};
  std::array<bool, kGridCells> is_rail_past_stop{};
  // Node indices in the room-local component graph:
  //   [0 .. visual_pieces.size()-1]: visual pieces
  //   [visual_pieces.size() .. ]: collision rail cells
  std::vector<int> col_cell_offsets;
  std::unordered_map<int, size_t> col_offset_to_node;
  std::vector<size_t> local_comp_root;  // indexed by local node id
  int local_component_count = 0;
  // Map local component root -> representative (x, y)
  std::unordered_map<size_t, std::pair<int, int>> comp_rep;
};

struct EdgeSpan {
  int lo = 0;
  int hi = 0;  // inclusive
};

std::vector<EdgeSpan> CollapseSortedCoords(const std::set<int>& coords) {
  std::vector<EdgeSpan> spans;
  for (int c : coords) {
    if (!spans.empty() && spans.back().hi + 1 == c) {
      spans.back().hi = c;
    } else {
      spans.push_back({c, c});
    }
  }
  return spans;
}

bool SpansOverlap(const EdgeSpan& a, const EdgeSpan& b) {
  return a.lo <= b.hi && b.lo <= a.hi;
}

void ExtractRoomRailGeometry(const MinecartRoomInput& input,
                             const MinecartAuditOptions& options,
                             RoomMinecartAudit& audit,
                             RoomRailAnalysis& analysis) {
  analysis.room_id = input.room_id;

  // 1. Scan visual track objects (0x31 / track_object_id, 0x32 T-junctions,
  //    0x57-0x5A resizable tracks) and bumper/solid objects.
  for (const auto& obj : input.objects) {
    const int subtype = obj.size_ & 0x1F;
    if (IsCartStopCustomObject(obj)) {
      analysis.bumper_objects.push_back(
          ResolveObjectBox(obj, /*is_cart_stop=*/true));
      continue;
    }
    if (IsSolidBumperRoomObject(obj)) {
      analysis.bumper_objects.push_back(
          ResolveObjectBox(obj, /*is_cart_stop=*/false));
    }

    if (!IsMinecartTrackVisualObject(obj.id_, subtype,
                                     options.track_object_id)) {
      continue;
    }

    TrackVisualPiece piece;
    piece.object_id = obj.id_;
    piece.subtype = subtype;
    piece.x = obj.x_;
    piece.y = obj.y_;
    piece.layer = obj.GetLayerValue();
    piece.ports =
        MinecartTrackVisualDirMask(obj.id_, subtype, options.track_object_id);

    if (IsResizableMinecartTrackObject(obj.id_)) {
      const int span = ((obj.size_ & 0x0F) + 1) * 2;
      piece.is_resizable = true;
      if (IsResizableHorizontalMinecartTrack(obj.id_)) {
        piece.w = span;
        piece.h = 2;
      } else {
        piece.w = 2;
        piece.h = span;
      }
      ++audit.resizable_track_object_count;
      // Match minecart_track_objects.asm room-load collision stamping for
      // upper-layer ($7F2000: lists 0 and 2) resizable tracks.
      if (piece.layer != 1) {
        const uint8_t stamp_tile =
            IsResizableHorizontalMinecartTrack(obj.id_) ? 0xB0 : 0xB1;
        for (int dy = 0; dy < piece.h; ++dy) {
          for (int dx = 0; dx < piece.w; ++dx) {
            const int gx = piece.x + dx;
            const int gy = piece.y + dy;
            if (InBounds(gx, gy)) {
              const size_t idx = static_cast<size_t>(gy * kGridSize + gx);
              analysis.effective_col[idx] = stamp_tile;
              analysis.from_resizable_stamp[idx] = true;
            }
          }
        }
      }
    } else if (IsMinecartTJunctionObject(obj.id_, subtype)) {
      piece.w = 2;
      piece.h = 2;
      ++audit.t_junction_object_count;
    } else {
      piece.w = 2;
      piece.h = 2;
      if (obj.id_ == options.track_object_id) {
        audit.track_object_subtypes.insert(subtype);
      }
    }

    ++audit.track_object_count;
    for (int dy = 0; dy < piece.h; ++dy) {
      for (int dx = 0; dx < piece.w; ++dx) {
        const int gx = piece.x + dx;
        const int gy = piece.y + dy;
        if (InBounds(gx, gy)) {
          analysis.visual_ports[static_cast<size_t>(gy * kGridSize + gx)] |=
              piece.ports;
        }
      }
    }
    analysis.visual_pieces.push_back(piece);
  }

  // 2. Overlay custom collision map on top of any resizable track stamps,
  //    counting raw custom-collision stats (preserving legacy JSON counts).
  if (input.custom_collision.has_data) {
    audit.has_custom_collision_data = true;
    for (int y = 0; y < kGridSize; ++y) {
      for (int x = 0; x < kGridSize; ++x) {
        const size_t idx = static_cast<size_t>(y * kGridSize + x);
        const uint8_t tile = input.custom_collision.tiles[idx];
        if (input.custom_collision.HasOverride(idx)) {
          analysis.effective_col[idx] = tile;
          analysis.from_resizable_stamp[idx] = false;
        }
        if (tile != 0) {
          if (IsStopTileValue(tile)) {
            ++audit.stop_tiles;
          } else if (IsSwitchTileValue(tile)) {
            ++audit.switch_tiles;
          } else if (IsMinecartTrackCollisionTile(tile)) {
            ++audit.track_collision_tiles;
          }
        }
      }
    }
  }

  // 3. Build solid-backing lookup from custom collision + base drawn tile
  //    attributes + solid room objects.
  for (int y = 0; y < kGridSize; ++y) {
    for (int x = 0; x < kGridSize; ++x) {
      const size_t idx = static_cast<size_t>(y * kGridSize + x);
      bool solid = false;
      if (input.custom_collision.has_data &&
          input.custom_collision.HasOverride(idx)) {
        solid = IsSolidMinecartBumperTileAttribute(
            input.custom_collision.tiles[idx]);
      } else if (input.has_base_tile_attributes) {
        solid =
            IsSolidMinecartBumperTileAttribute(input.base_tile_attributes[idx]);
      }
      analysis.has_solid_tile[idx] = solid;
    }
  }
  for (const auto& box : analysis.bumper_objects) {
    if (box.is_cart_stop) {
      continue;
    }
    for (int gy = std::max(0, box.y); gy < std::min(kGridSize, box.y + box.h);
         ++gy) {
      for (int gx = std::max(0, box.x); gx < std::min(kGridSize, box.x + box.w);
           ++gx) {
        analysis.has_solid_tile[static_cast<size_t>(gy * kGridSize + gx)] =
            true;
      }
    }
  }
}

bool HasCartStopAt(const RoomRailAnalysis& analysis, int x, int y) {
  for (const auto& box : analysis.bumper_objects) {
    if (box.is_cart_stop && box.Contains(x, y)) {
      return true;
    }
  }
  return false;
}

bool HasStopTileCoveringVisualEnd(const RoomRailAnalysis& analysis,
                                  const TrackVisualPiece& piece,
                                  uint8_t open_dir) {
  const uint8_t needed_stop = MinecartStopTileForBumperDir(open_dir);
  int x0 = piece.x;
  int x1 = piece.x + piece.w;
  int y0 = piece.y;
  int y1 = piece.y + piece.h;
  switch (open_dir) {
    case kMinecartDirWest:
      x1 = std::min(x1, piece.x + 2);
      break;
    case kMinecartDirEast:
      x0 = std::max(x0, piece.x + piece.w - 2);
      break;
    case kMinecartDirNorth:
      y1 = std::min(y1, piece.y + 2);
      break;
    case kMinecartDirSouth:
      y0 = std::max(y0, piece.y + piece.h - 2);
      break;
    default:
      break;
  }
  for (int gy = std::max(0, y0); gy < std::min(kGridSize, y1); ++gy) {
    for (int gx = std::max(0, x0); gx < std::min(kGridSize, x1); ++gx) {
      if (analysis.effective_col[static_cast<size_t>(gy * kGridSize + gx)] ==
          needed_stop) {
        return true;
      }
    }
  }
  return false;
}

bool VisualPieceConnectsInDir(const RoomRailAnalysis& analysis,
                              size_t piece_index, uint8_t dir) {
  const auto& piece = analysis.visual_pieces[piece_index];
  const uint8_t opp = OppositeMinecartDir(dir);

  // Check if another visual piece connects along `dir`.
  for (size_t j = 0; j < analysis.visual_pieces.size(); ++j) {
    if (j == piece_index) {
      continue;
    }
    const auto& other = analysis.visual_pieces[j];
    if ((other.ports & opp) == 0) {
      continue;
    }
    switch (dir) {
      case kMinecartDirNorth:
        if (other.y < piece.y && other.y + other.h >= piece.y &&
            RangesOverlap(piece.x, piece.x + piece.w, other.x,
                          other.x + other.w)) {
          return true;
        }
        break;
      case kMinecartDirSouth:
        if (other.y <= piece.y + piece.h &&
            other.y + other.h > piece.y + piece.h &&
            RangesOverlap(piece.x, piece.x + piece.w, other.x,
                          other.x + other.w)) {
          return true;
        }
        break;
      case kMinecartDirWest:
        if (other.x < piece.x && other.x + other.w >= piece.x &&
            RangesOverlap(piece.y, piece.y + piece.h, other.y,
                          other.y + other.h)) {
          return true;
        }
        break;
      case kMinecartDirEast:
        if (other.x <= piece.x + piece.w &&
            other.x + other.w > piece.x + piece.w &&
            RangesOverlap(piece.y, piece.y + piece.h, other.y,
                          other.y + other.h)) {
          return true;
        }
        break;
      default:
        break;
    }
  }

  // Also check if a collision rail tile sits immediately outside the piece's
  // edge in direction `dir` and accepts `opp`.
  auto check_col_cell = [&](int cx, int cy) {
    if (!InBounds(cx, cy)) {
      return false;
    }
    const uint8_t v =
        analysis.effective_col[static_cast<size_t>(cy * kGridSize + cx)];
    return (MinecartCollisionTileDirMask(v) & opp) != 0;
  };
  switch (dir) {
    case kMinecartDirNorth:
      for (int gx = piece.x; gx < piece.x + piece.w; ++gx) {
        if (check_col_cell(gx, piece.y - 1))
          return true;
      }
      break;
    case kMinecartDirSouth:
      for (int gx = piece.x; gx < piece.x + piece.w; ++gx) {
        if (check_col_cell(gx, piece.y + piece.h))
          return true;
      }
      break;
    case kMinecartDirWest:
      for (int gy = piece.y; gy < piece.y + piece.h; ++gy) {
        if (check_col_cell(piece.x - 1, gy))
          return true;
      }
      break;
    case kMinecartDirEast:
      for (int gy = piece.y; gy < piece.y + piece.h; ++gy) {
        if (check_col_cell(piece.x + piece.w, gy))
          return true;
      }
      break;
    default:
      break;
  }
  return false;
}

void RunIntraRoomStyleHygieneChecks(RoomMinecartAudit& audit,
                                    const RoomRailAnalysis& analysis,
                                    const MinecartAuditOptions& options) {
  // Compute telemetry unconditionally so callers always see exact counts.
  // 1. Track bends (corners + switches + T-junctions from collision & visual).
  int col_bends = 0;
  for (uint8_t tile : analysis.effective_col) {
    if ((tile >= 0xB2 && tile <= 0xB5) || (tile >= 0xBB && tile <= 0xBE) ||
        (tile >= 0xD0 && tile <= 0xD3)) {
      ++col_bends;
    }
  }
  int vis_bends = 0;
  for (const auto& piece : analysis.visual_pieces) {
    const uint8_t p = piece.ports;
    const bool is_straight_h = (p == (kMinecartDirWest | kMinecartDirEast));
    const bool is_straight_v = (p == (kMinecartDirNorth | kMinecartDirSouth));
    if (!is_straight_h && !is_straight_v && p != kMinecartDirNone) {
      ++vis_bends;
    }
  }
  audit.track_bend_count = std::max(col_bends, vis_bends);

  // 2. Minimum clear gap between same-axis, same-layer non-adjacent straight
  //    visual runs with overlapping perpendicular projection (>=2 tiles).
  struct RunSeg {
    bool horiz = true;
    int layer = 0;
    int fixed_lo = 0;  // y for horiz, x for vert
    int fixed_hi = 0;  // exclusive
    int span_lo = 0;   // x for horiz, y for vert
    int span_hi = 0;   // exclusive
  };
  std::vector<RunSeg> runs;
  for (const auto& piece : analysis.visual_pieces) {
    const bool is_h = (piece.ports == (kMinecartDirWest | kMinecartDirEast));
    const bool is_v = (piece.ports == (kMinecartDirNorth | kMinecartDirSouth));
    if (!is_h && !is_v) {
      continue;
    }
    RunSeg seg;
    seg.horiz = is_h;
    seg.layer = piece.layer;
    if (is_h) {
      seg.fixed_lo = piece.y;
      seg.fixed_hi = piece.y + piece.h;
      seg.span_lo = piece.x;
      seg.span_hi = piece.x + piece.w;
    } else {
      seg.fixed_lo = piece.x;
      seg.fixed_hi = piece.x + piece.w;
      seg.span_lo = piece.y;
      seg.span_hi = piece.y + piece.h;
    }
    runs.push_back(seg);
  }

  int min_gap = -1;
  int crowded_x = -1;
  int crowded_y = -1;
  bool crowded_horiz = true;
  int crowded_a = 0;
  int crowded_b = 0;
  for (size_t i = 0; i < runs.size(); ++i) {
    for (size_t j = i + 1; j < runs.size(); ++j) {
      const auto& a = runs[i];
      const auto& b = runs[j];
      if (a.horiz != b.horiz || a.layer != b.layer) {
        continue;
      }
      const int overlap_lo = std::max(a.span_lo, b.span_lo);
      const int overlap_hi = std::min(a.span_hi, b.span_hi);
      if (overlap_hi - overlap_lo < 2) {
        continue;
      }
      // Skip identical / touching / overlapping tracks on the same line.
      int gap = 0;
      if (a.fixed_hi <= b.fixed_lo) {
        gap = b.fixed_lo - a.fixed_hi;
      } else if (b.fixed_hi <= a.fixed_lo) {
        gap = a.fixed_lo - b.fixed_hi;
      } else {
        continue;
      }
      if (gap == 0) {
        continue;
      }
      if (min_gap < 0 || gap < min_gap) {
        min_gap = gap;
        crowded_horiz = a.horiz;
        crowded_a = a.fixed_lo;
        crowded_b = b.fixed_lo;
        crowded_x = a.horiz ? overlap_lo : std::min(a.fixed_lo, b.fixed_lo);
        crowded_y = a.horiz ? std::min(a.fixed_lo, b.fixed_lo) : overlap_lo;
      }
    }
  }
  audit.min_parallel_rail_gap = min_gap;

  if (!options.include_style_warnings) {
    return;
  }

  // Warning A: duplicate_track_object (identical (x, y, layer) track pieces).
  std::set<std::tuple<int, int, int>> seen_pos;
  std::set<std::tuple<int, int, int>> reported_dup;
  for (const auto& piece : analysis.visual_pieces) {
    const auto key = std::make_tuple(piece.x, piece.y, piece.layer);
    if (!seen_pos.insert(key).second && reported_dup.insert(key).second) {
      MinecartAuditFinding f;
      f.code = "duplicate_track_object";
      f.severity = MinecartAuditSeverity::kWarning;
      f.room_id = audit.room_id;
      f.x = piece.x;
      f.y = piece.y;
      f.message = absl::StrFormat(
          "Duplicate visual minecart track object at (%d,%d) on layer %d.",
          piece.x, piece.y, piece.layer);
      AppendFinding(audit, std::move(f));
    }
  }

  // Warning B: crowded_parallel_rails (clear gap < 6 Tile8).
  if (min_gap > 0 && min_gap < 6) {
    MinecartAuditFinding f;
    f.code = "crowded_parallel_rails";
    f.severity = MinecartAuditSeverity::kWarning;
    f.room_id = audit.room_id;
    f.x = crowded_x;
    f.y = crowded_y;
    f.message = absl::StrFormat(
        "Parallel %s rails at %s=%d and %s=%d have only %d Tile8 clear gap "
        "(< 6 recommended).",
        crowded_horiz ? "horizontal" : "vertical", crowded_horiz ? "y" : "x",
        crowded_a, crowded_horiz ? "y" : "x", crowded_b, min_gap);
    AppendFinding(audit, std::move(f));
  }

  // Warning C: excessive_track_windiness (bends > 6 or track objects > 40).
  if (audit.track_bend_count > 6 || audit.track_object_count > 40) {
    MinecartAuditFinding f;
    f.code = "excessive_track_windiness";
    f.severity = MinecartAuditSeverity::kWarning;
    f.room_id = audit.room_id;
    f.x = analysis.visual_pieces.empty() ? -1 : analysis.visual_pieces[0].x;
    f.y = analysis.visual_pieces.empty() ? -1 : analysis.visual_pieces[0].y;
    f.message = absl::StrFormat(
        "Room 0x%02X has high track complexity (%d bends, %d track objects; "
        "recommended <= 6 bends and <= 40 track objects).",
        audit.room_id, audit.track_bend_count, audit.track_object_count);
    AppendFinding(audit, std::move(f));
  }
}

void RunIntraRoomTopologyChecks(RoomMinecartAudit& audit,
                                RoomRailAnalysis& analysis) {
  // -------------------------------------------------------------------------
  // Check 1: rail_past_stop_bumper
  // Stop tile ($B7 N, $B8 S, $B9 W, $BA E) with a non-stop rail collision tile
  // immediately behind its bumper direction.
  // -------------------------------------------------------------------------
  for (int y = 0; y < kGridSize; ++y) {
    for (int x = 0; x < kGridSize; ++x) {
      const size_t idx = static_cast<size_t>(y * kGridSize + x);
      const uint8_t tile = analysis.effective_col[idx];
      if (!IsStopTileValue(tile)) {
        continue;
      }
      const uint8_t bumper_dir = MinecartStopBumperDir(tile);
      const DirStep step = StepForDir(bumper_dir);
      const int bx = x + step.dx;
      const int by = y + step.dy;
      if (!InBounds(bx, by)) {
        continue;
      }
      const size_t bidx = static_cast<size_t>(by * kGridSize + bx);
      const uint8_t behind = analysis.effective_col[bidx];
      if (IsNonStopTrackTile(behind)) {
        analysis.is_rail_past_stop[bidx] = true;
        MinecartAuditFinding f;
        f.code = "rail_past_stop_bumper";
        f.severity = MinecartAuditSeverity::kError;
        f.room_id = audit.room_id;
        f.x = bx;
        f.y = by;
        f.message = absl::StrFormat(
            "%s (0x%02X) at (%d,%d) has stray rail tile 0x%02X behind its %s "
            "bumper at (%d,%d).",
            StopTileDisplayName(tile), tile, x, y, behind,
            MinecartDirName(bumper_dir), bx, by);
        AppendFinding(audit, std::move(f));
      }
    }
  }

  // -------------------------------------------------------------------------
  // Check 2: missing_stop_visual_bumper
  // Stop tile ($B7-$BA) whose bumper-side neighbor has neither a solid
  // wall/block/boulder tile nor a CartStop/bumper object.
  // Deduplicate contiguous stop pads of the same direction so 2x2/1xN stop
  // pads report at most one warning per physical bumper edge.
  // -------------------------------------------------------------------------
  std::set<std::tuple<int, int, uint8_t>> reported_stop_bumpers;
  for (int y = 0; y < kGridSize; ++y) {
    for (int x = 0; x < kGridSize; ++x) {
      const size_t idx = static_cast<size_t>(y * kGridSize + x);
      const uint8_t tile = analysis.effective_col[idx];
      if (!IsStopTileValue(tile)) {
        continue;
      }
      const uint8_t bumper_dir = MinecartStopBumperDir(tile);
      const DirStep step = StepForDir(bumper_dir);
      const int bx = x + step.dx;
      const int by = y + step.dy;
      // If backed by the room border or another identical stop tile (thick
      // stop pad), skip inner cells and check only the outermost stop edge.
      if (!InBounds(bx, by)) {
        continue;
      }
      const size_t bidx = static_cast<size_t>(by * kGridSize + bx);
      if (analysis.effective_col[bidx] == tile) {
        continue;
      }

      // Check CartStop on the stop cell itself or immediately behind it.
      bool has_bumper =
          HasCartStopAt(analysis, x, y) || HasCartStopAt(analysis, bx, by);
      // Check solid tile/object on the bumper-side neighbor AND, when the stop
      // sits at the anchor of a 2x2 (or resizable) visual track piece (e.g.,
      // even-anchor StopSouth at (16,12) or StopEast at (20,48)), check the
      // exterior bumper edge of that visual track piece (e.g., y=14 or x=22).
      // Never accept a bumper when a stray non-stop rail tile sits at (bx,by).
      if (!has_bumper && !IsNonStopTrackTile(analysis.effective_col[bidx])) {
        auto cell_has_bumper = [&](int cx, int cy) {
          if (!InBounds(cx, cy)) {
            return true;  // Backed directly by room boundary.
          }
          const size_t cidx = static_cast<size_t>(cy * kGridSize + cx);
          if (IsNonStopTrackTile(analysis.effective_col[cidx])) {
            return false;
          }
          return analysis.has_solid_tile[cidx] ||
                 HasCartStopAt(analysis, cx, cy);
        };

        if (analysis.has_solid_tile[bidx]) {
          has_bumper = true;
        } else {
          for (const auto& piece : analysis.visual_pieces) {
            if (!piece.Contains(x, y)) {
              continue;
            }
            if (bumper_dir == kMinecartDirNorth ||
                bumper_dir == kMinecartDirSouth) {
              const int ext_y = (bumper_dir == kMinecartDirNorth)
                                    ? (piece.y - 1)
                                    : (piece.y + piece.h);
              const bool near_ext_edge = (bumper_dir == kMinecartDirNorth)
                                             ? (y <= piece.y + 1)
                                             : (y >= piece.y + piece.h - 2);
              for (int gx = piece.x; gx < piece.x + piece.w; ++gx) {
                if (cell_has_bumper(gx, by) ||
                    (near_ext_edge && cell_has_bumper(gx, ext_y))) {
                  has_bumper = true;
                  break;
                }
              }
            } else {
              const int ext_x = (bumper_dir == kMinecartDirWest)
                                    ? (piece.x - 1)
                                    : (piece.x + piece.w);
              const bool near_ext_edge = (bumper_dir == kMinecartDirWest)
                                             ? (x <= piece.x + 1)
                                             : (x >= piece.x + piece.w - 2);
              for (int gy = piece.y; gy < piece.y + piece.h; ++gy) {
                if (cell_has_bumper(bx, gy) ||
                    (near_ext_edge && cell_has_bumper(ext_x, gy))) {
                  has_bumper = true;
                  break;
                }
              }
            }
            if (has_bumper) {
              break;
            }
          }
        }
      }

      if (!has_bumper) {
        // Deduplicate along perpendicular axis for multi-tile stop pads.
        const bool horiz_pad = (bumper_dir == kMinecartDirNorth ||
                                bumper_dir == kMinecartDirSouth);
        const int prev_x = horiz_pad ? x - 1 : x;
        const int prev_y = horiz_pad ? y : y - 1;
        if (reported_stop_bumpers.count({prev_x, prev_y, tile}) > 0) {
          reported_stop_bumpers.insert({x, y, tile});
          continue;
        }
        reported_stop_bumpers.insert({x, y, tile});

        MinecartAuditFinding f;
        f.code = "missing_stop_visual_bumper";
        f.severity = MinecartAuditSeverity::kWarning;
        f.room_id = audit.room_id;
        f.x = x;
        f.y = y;
        f.message = absl::StrFormat(
            "%s (0x%02X) at (%d,%d) has no solid wall/block/boulder or "
            "CartStop bumper behind it (%s at (%d,%d)).",
            StopTileDisplayName(tile), tile, x, y, MinecartDirName(bumper_dir),
            bx, by);
        AppendFinding(audit, std::move(f));
      }
    }
  }

  // -------------------------------------------------------------------------
  // Check 3: unterminated_track_end
  // Interior rail dead-end (not on room border for that port direction)
  // missing a matching $B7-$BA stop tile.
  // -------------------------------------------------------------------------
  std::set<std::tuple<int, int, uint8_t>> reported_unterminated;
  auto already_reported_perp = [&](int x, int y, uint8_t dir) {
    if (dir == kMinecartDirNorth || dir == kMinecartDirSouth) {
      return reported_unterminated.count({x - 1, y, dir}) > 0 ||
             reported_unterminated.count({x + 1, y, dir}) > 0;
    }
    return reported_unterminated.count({x, y - 1, dir}) > 0 ||
           reported_unterminated.count({x, y + 1, dir}) > 0;
  };

  // 3a. Collision rail cells.
  for (int y = 0; y < kGridSize; ++y) {
    for (int x = 0; x < kGridSize; ++x) {
      const size_t idx = static_cast<size_t>(y * kGridSize + x);
      const uint8_t tile = analysis.effective_col[idx];
      if (!IsNonStopTrackTile(tile)) {
        continue;
      }
      // Stray tiles already flagged as rail_past_stop_bumper are reported by
      // that check rather than duplicating noise here.
      if (analysis.is_rail_past_stop[idx]) {
        continue;
      }
      const uint8_t mask = MinecartCollisionTileDirMask(tile);
      for (const auto& step : kDirSteps) {
        if ((mask & step.dir) == 0) {
          continue;
        }
        if (IsOnBorderForDir(x, y, step.dir)) {
          continue;
        }
        const int nx = x + step.dx;
        const int ny = y + step.dy;
        if (!InBounds(nx, ny)) {
          continue;
        }
        const size_t nidx = static_cast<size_t>(ny * kGridSize + nx);
        const uint8_t opp = OppositeMinecartDir(step.dir);
        const uint8_t ntile = analysis.effective_col[nidx];
        bool connected = false;
        if (IsMinecartTrackCollisionTile(ntile)) {
          connected = (MinecartCollisionTileDirMask(ntile) & opp) != 0;
        } else if ((analysis.visual_ports[nidx] & opp) != 0) {
          // Sparse straight-run collision backed by continuous visual track.
          connected = true;
        } else if (ntile == 0) {
          // Even-anchor 2x2 corner/junction tile (e.g., CornerBL 0xB3 at
          // (8,48) inside 0x31 sub=10 [8..9,48..49]): stepping east lands on
          // (9,48), still inside the same 2x2 piece before exiting to (10,48).
          for (size_t p_idx = 0; p_idx < analysis.visual_pieces.size();
               ++p_idx) {
            const auto& piece = analysis.visual_pieces[p_idx];
            if ((piece.ports & step.dir) != 0 && piece.Contains(x, y) &&
                piece.Contains(nx, ny) &&
                (piece.TouchesBorder(step.dir) ||
                 VisualPieceConnectsInDir(analysis, p_idx, step.dir))) {
              connected = true;
              break;
            }
          }
        }
        // For 2-tile-thick auto-stamped resizable tracks (0x57-0x5A), a stop
        // tile on the perpendicular partner row/col caps the whole strip end.
        if (!connected && analysis.from_resizable_stamp[idx]) {
          const uint8_t needed_stop = MinecartStopTileForBumperDir(step.dir);
          if (step.dir == kMinecartDirWest || step.dir == kMinecartDirEast) {
            if ((y > 0 && analysis.effective_col[static_cast<size_t>(
                              (y - 1) * kGridSize + x)] == needed_stop) ||
                (y + 1 < kGridSize &&
                 analysis.effective_col[static_cast<size_t>(
                     (y + 1) * kGridSize + x)] == needed_stop)) {
              connected = true;
            }
          } else {
            if ((x > 0 && analysis.effective_col[static_cast<size_t>(
                              y * kGridSize + (x - 1))] == needed_stop) ||
                (x + 1 < kGridSize &&
                 analysis.effective_col[static_cast<size_t>(
                     y * kGridSize + (x + 1))] == needed_stop)) {
              connected = true;
            }
          }
        }

        if (!connected) {
          if (already_reported_perp(x, y, step.dir)) {
            reported_unterminated.insert({x, y, step.dir});
            continue;
          }
          reported_unterminated.insert({x, y, step.dir});
          const uint8_t needed_stop = MinecartStopTileForBumperDir(step.dir);
          MinecartAuditFinding f;
          f.code = "unterminated_track_end";
          f.severity = MinecartAuditSeverity::kError;
          f.room_id = audit.room_id;
          f.x = x;
          f.y = y;
          f.message = absl::StrFormat(
              "Interior rail tile 0x%02X at (%d,%d) ends %s without a matching "
              "%s (0x%02X) stop tile.",
              tile, x, y, MinecartDirName(step.dir),
              StopTileDisplayName(needed_stop), needed_stop);
          AppendFinding(audit, std::move(f));
        }
      }
    }
  }

  // 3b. Visual track pieces whose open port ends inside the room without a
  //     matching stop tile or continuing rail (catches visual rails whose
  //     endpoints lack custom collision stops, e.g. Scawful-097 (48,20)).
  for (size_t i = 0; i < analysis.visual_pieces.size(); ++i) {
    const auto& piece = analysis.visual_pieces[i];
    // A visual "any" piece (0x31 subtype 12/14) advertises all four ports, but
    // when a switch/junction/corner collision tile sits on it the collision
    // ports are authoritative (e.g. $D1 SwitchBL has no west port).
    uint8_t piece_ports = piece.ports;
    if (piece_ports == kMinecartDirAll) {
      uint8_t collision_ports = kMinecartDirNone;
      for (int gy = std::max(0, piece.y);
           gy < std::min(kGridSize, piece.y + piece.h); ++gy) {
        for (int gx = std::max(0, piece.x);
             gx < std::min(kGridSize, piece.x + piece.w); ++gx) {
          const uint8_t col =
              analysis.effective_col[static_cast<size_t>(gy * kGridSize + gx)];
          if (IsSwitchTileValue(col) || (col >= 0xBB && col <= 0xBE) ||
              (col >= 0xB2 && col <= 0xB6)) {
            collision_ports |= MinecartCollisionTileDirMask(col);
          }
        }
      }
      if (collision_ports != kMinecartDirNone) {
        piece_ports = collision_ports;
      }
    }
    for (const auto& step : kDirSteps) {
      if ((piece_ports & step.dir) == 0) {
        continue;
      }
      if (piece.TouchesBorder(step.dir)) {
        continue;
      }
      if (HasStopTileCoveringVisualEnd(analysis, piece, step.dir)) {
        continue;
      }
      if (VisualPieceConnectsInDir(analysis, i, step.dir)) {
        continue;
      }
      // Avoid duplicating an unterminated_track_end already reported on a
      // collision cell inside this piece for the same direction.
      bool dup = false;
      for (int gy = std::max(0, piece.y);
           gy < std::min(kGridSize, piece.y + piece.h) && !dup; ++gy) {
        for (int gx = std::max(0, piece.x);
             gx < std::min(kGridSize, piece.x + piece.w) && !dup; ++gx) {
          if (reported_unterminated.count({gx, gy, step.dir}) > 0) {
            dup = true;
          }
        }
      }
      if (dup) {
        continue;
      }
      int report_x = piece.x;
      int report_y = piece.y;
      if (step.dir == kMinecartDirEast) {
        report_x = std::min(kGridSize - 1, piece.x + piece.w - 1);
      } else if (step.dir == kMinecartDirSouth) {
        report_y = std::min(kGridSize - 1, piece.y + piece.h - 1);
      }
      reported_unterminated.insert({report_x, report_y, step.dir});
      const uint8_t needed_stop = MinecartStopTileForBumperDir(step.dir);
      MinecartAuditFinding f;
      f.code = "unterminated_track_end";
      f.severity = MinecartAuditSeverity::kError;
      f.room_id = audit.room_id;
      f.x = report_x;
      f.y = report_y;
      f.message = absl::StrFormat(
          "Interior visual track object 0x%02X (subtype %d) at (%d,%d) ends %s "
          "without a matching %s (0x%02X) stop tile.",
          piece.object_id, piece.subtype, piece.x, piece.y,
          MinecartDirName(step.dir), StopTileDisplayName(needed_stop),
          needed_stop);
      AppendFinding(audit, std::move(f));
    }
  }

  // -------------------------------------------------------------------------
  // Build room-local direction-aware rail graph for connected components.
  // Nodes:
  //   0 .. V-1: visual track pieces
  //   V .. V+C-1: effective collision track cells
  // -------------------------------------------------------------------------
  const size_t num_vis = analysis.visual_pieces.size();
  for (int y = 0; y < kGridSize; ++y) {
    for (int x = 0; x < kGridSize; ++x) {
      const int offset = y * kGridSize + x;
      if (IsMinecartTrackCollisionTile(
              analysis.effective_col[static_cast<size_t>(offset)])) {
        const size_t node = num_vis + analysis.col_cell_offsets.size();
        analysis.col_cell_offsets.push_back(offset);
        analysis.col_offset_to_node[offset] = node;
      }
    }
  }
  const size_t total_nodes = num_vis + analysis.col_cell_offsets.size();
  if (total_nodes == 0) {
    audit.track_component_count = 0;
    return;
  }

  UnionFind uf(total_nodes);

  // Visual <-> Visual edges along compatible ports.
  for (size_t i = 0; i < num_vis; ++i) {
    for (size_t j = i + 1; j < num_vis; ++j) {
      if (VisualPiecesConnect(analysis.visual_pieces[i],
                              analysis.visual_pieces[j])) {
        uf.Unite(i, j);
      }
    }
  }

  // Collision <-> Collision edges along compatible ports (never bridging
  // across a stop tile's bumper direction).
  for (size_t c = 0; c < analysis.col_cell_offsets.size(); ++c) {
    const int offset = analysis.col_cell_offsets[c];
    const int x = offset % kGridSize;
    const int y = offset / kGridSize;
    const uint8_t tile = analysis.effective_col[static_cast<size_t>(offset)];
    const uint8_t mask = MinecartCollisionTileDirMask(tile);
    const size_t node_a = num_vis + c;

    for (const auto& step : kDirSteps) {
      const int nx = x + step.dx;
      const int ny = y + step.dy;
      if (!InBounds(nx, ny)) {
        continue;
      }
      const int noffset = ny * kGridSize + nx;
      auto it = analysis.col_offset_to_node.find(noffset);
      if (it == analysis.col_offset_to_node.end()) {
        continue;
      }
      const uint8_t ntile =
          analysis.effective_col[static_cast<size_t>(noffset)];
      const uint8_t nmask = MinecartCollisionTileDirMask(ntile);
      const uint8_t opp = OppositeMinecartDir(step.dir);

      bool connect = ((mask & step.dir) != 0) && ((nmask & opp) != 0);
      // Merge thick identical stop pads (e.g., 2x2 StopEast) and 2-wide
      // parallel straight runs (e.g., 0x57-0x5A or 2-col vertical runs).
      if (!connect && tile == ntile) {
        if (IsStopTileValue(tile)) {
          connect = true;
        } else if (tile == 0xB0 && (step.dir == kMinecartDirNorth ||
                                    step.dir == kMinecartDirSouth)) {
          connect = true;
        } else if (tile == 0xB1 && (step.dir == kMinecartDirWest ||
                                    step.dir == kMinecartDirEast)) {
          connect = true;
        }
      }
      if (connect) {
        uf.Unite(node_a, it->second);
      }
    }

    // Collision <-> Visual edges when a collision cell sits inside a visual
    // piece's footprint (or immediately adjacent with matching port).
    for (size_t v = 0; v < num_vis; ++v) {
      if (analysis.visual_pieces[v].Contains(x, y)) {
        uf.Unite(node_a, v);
      } else {
        for (const auto& step : kDirSteps) {
          if ((mask & step.dir) == 0)
            continue;
          const int nx = x + step.dx;
          const int ny = y + step.dy;
          if (analysis.visual_pieces[v].Contains(nx, ny) &&
              (analysis.visual_pieces[v].ports &
               OppositeMinecartDir(step.dir)) != 0) {
            uf.Unite(node_a, v);
          }
        }
      }
    }
  }

  analysis.local_comp_root.resize(total_nodes);
  std::set<size_t> roots;
  for (size_t i = 0; i < total_nodes; ++i) {
    const size_t r = uf.Find(i);
    analysis.local_comp_root[i] = r;
    roots.insert(r);
    int cx = 0;
    int cy = 0;
    if (i < num_vis) {
      cx = analysis.visual_pieces[i].x;
      cy = analysis.visual_pieces[i].y;
    } else {
      const int offset = analysis.col_cell_offsets[i - num_vis];
      cx = offset % kGridSize;
      cy = offset / kGridSize;
    }
    auto it = analysis.comp_rep.find(r);
    if (it == analysis.comp_rep.end() ||
        std::tie(cy, cx) < std::tie(it->second.second, it->second.first)) {
      analysis.comp_rep[r] = {cx, cy};
    }
  }
  analysis.local_component_count = static_cast<int>(roots.size());
  audit.track_component_count = analysis.local_component_count;
}

// Helper: collect border coordinates for a room along edge `dir`.
struct BorderProfile {
  std::set<int> col_coords;  // y for E/W, x for N/S
  struct VisEdge {
    int anchor = 0;
    int thickness = 2;
    size_t piece_index = 0;
  };
  std::vector<VisEdge> vis_edges;
  std::set<int> vis_anchors;
};

BorderProfile ExtractBorderProfile(const RoomRailAnalysis& analysis,
                                   uint8_t dir) {
  BorderProfile prof;
  for (int c = 0; c < kGridSize; ++c) {
    int x = 0;
    int y = 0;
    switch (dir) {
      case kMinecartDirNorth:
        x = c;
        y = 0;
        break;
      case kMinecartDirSouth:
        x = c;
        y = kGridSize - 1;
        break;
      case kMinecartDirWest:
        x = 0;
        y = c;
        break;
      case kMinecartDirEast:
        x = kGridSize - 1;
        y = c;
        break;
      default:
        continue;
    }
    const uint8_t tile =
        analysis.effective_col[static_cast<size_t>(y * kGridSize + x)];
    if ((MinecartCollisionTileDirMask(tile) & dir) != 0) {
      prof.col_coords.insert(c);
    }
  }
  for (size_t i = 0; i < analysis.visual_pieces.size(); ++i) {
    const auto& p = analysis.visual_pieces[i];
    if ((p.ports & dir) == 0 || !p.TouchesBorder(dir)) {
      continue;
    }
    const bool horiz_seam =
        (dir == kMinecartDirWest || dir == kMinecartDirEast);
    const int anchor = horiz_seam ? p.y : p.x;
    const int thickness = horiz_seam ? p.h : p.w;
    prof.vis_edges.push_back({anchor, thickness, i});
    prof.vis_anchors.insert(anchor);
  }
  return prof;
}

int DirectionToRoomLinkDir(uint8_t dir) {
  switch (dir) {
    case kMinecartDirNorth:
      return 0;
    case kMinecartDirSouth:
      return 1;
    case kMinecartDirWest:
      return 2;
    case kMinecartDirEast:
      return 3;
    default:
      return -1;
  }
}

void RunCrossRoomSeamAndComponentChecks(
    std::vector<RoomMinecartAudit>& audits,
    const std::vector<RoomRailAnalysis>& analyses,
    const MinecartAuditOptions& options,
    std::vector<MinecartAuditFinding>& seam_findings) {
  std::unordered_map<int, size_t> room_to_idx;
  for (size_t i = 0; i < audits.size(); ++i) {
    room_to_idx[audits[i].room_id] = i;
  }

  // Build global Union-Find over all rooms' local components so tracks that
  // legitimately loop through an adjacent audited room merge into one
  // connected component.
  std::vector<std::unordered_map<size_t, size_t>> local_root_to_global(
      audits.size());
  size_t total_global_comps = 0;
  for (size_t i = 0; i < analyses.size(); ++i) {
    for (const auto& [local_root, _] : analyses[i].comp_rep) {
      local_root_to_global[i][local_root] = total_global_comps++;
    }
  }
  UnionFind global_uf(total_global_comps);

  auto global_comp_for_col = [&](size_t room_idx, int x,
                                 int y) -> std::optional<size_t> {
    const int offset = y * kGridSize + x;
    auto it = analyses[room_idx].col_offset_to_node.find(offset);
    if (it == analyses[room_idx].col_offset_to_node.end()) {
      return std::nullopt;
    }
    const size_t local_root = analyses[room_idx].local_comp_root[it->second];
    return local_root_to_global[room_idx].at(local_root);
  };
  auto global_comp_for_vis = [&](size_t room_idx, size_t piece_idx) -> size_t {
    const size_t local_root = analyses[room_idx].local_comp_root[piece_idx];
    return local_root_to_global[room_idx].at(local_root);
  };

  // Deduplicate seam findings across the whole audit run.
  std::set<std::string> seen_seam_keys;
  auto emit_seam = [&](size_t owner_idx, int neighbor_room_id, int x, int y,
                       const std::string& subkind, const std::string& msg) {
    const int owner_room = audits[owner_idx].room_id;
    const std::string key =
        absl::StrFormat("minecart.misaligned_room_seam.0x%02X.0x%02X.%s.%d.%d",
                        owner_room, neighbor_room_id, subkind, x, y);
    if (!seen_seam_keys.insert(key).second) {
      return;
    }
    MinecartAuditFinding f;
    f.code = "misaligned_room_seam";
    f.severity = MinecartAuditSeverity::kError;
    f.room_id = owner_room;
    f.neighbor_room_id = neighbor_room_id;
    f.x = x;
    f.y = y;
    f.message = msg;
    f.finding_key = key;
    f.location = absl::StrFormat("room 0x%02X <-> 0x%02X (%d,%d)", owner_room,
                                 neighbor_room_id, x, y);
    seam_findings.push_back(f);
    AppendFinding(audits[owner_idx], std::move(f));
  };

  // Check each undirected adjacent room pair once (East and South directions).
  const std::array<uint8_t, 2> kCheckDirs = {kMinecartDirEast,
                                             kMinecartDirSouth};
  for (size_t i = 0; i < audits.size(); ++i) {
    const int room_a = audits[i].room_id;
    for (uint8_t dir : kCheckDirs) {
      const int room_b = DungeonNeighborRoom(
          room_a, DirectionToRoomLinkDir(dir), options.room_count);
      if (room_b < 0) {
        continue;
      }
      auto it_b = room_to_idx.find(room_b);
      if (it_b == room_to_idx.end()) {
        continue;
      }
      const size_t j = it_b->second;
      const uint8_t opp = OppositeMinecartDir(dir);
      const bool east_seam = (dir == kMinecartDirEast);
      const char* axis_label = east_seam ? "row y" : "col x";
      const char* edge_a_name = east_seam ? "east" : "south";
      const char* edge_b_name = east_seam ? "west" : "north";

      const BorderProfile pa = ExtractBorderProfile(analyses[i], dir);
      const BorderProfile pb = ExtractBorderProfile(analyses[j], opp);

      // Union cross-room components wherever border rails align.
      for (int c : pa.col_coords) {
        if (pb.col_coords.count(c) > 0) {
          const int ax = east_seam ? kGridSize - 1 : c;
          const int ay = east_seam ? c : kGridSize - 1;
          const int bx = east_seam ? 0 : c;
          const int by = east_seam ? c : 0;
          auto ga = global_comp_for_col(i, ax, ay);
          auto gb = global_comp_for_col(j, bx, by);
          if (ga.has_value() && gb.has_value()) {
            global_uf.Unite(*ga, *gb);
          }
        }
      }
      for (const auto& va : pa.vis_edges) {
        for (const auto& vb : pb.vis_edges) {
          if (va.anchor == vb.anchor) {
            global_uf.Unite(global_comp_for_vis(i, va.piece_index),
                            global_comp_for_vis(j, vb.piece_index));
          }
        }
      }

      // 1. Collision-to-collision seam alignment between room A and room B.
      const auto spans_a = CollapseSortedCoords(pa.col_coords);
      const auto spans_b = CollapseSortedCoords(pb.col_coords);
      for (const auto& sa : spans_a) {
        bool matched = false;
        for (const auto& sb : spans_b) {
          if (SpansOverlap(sa, sb)) {
            matched = true;
            break;
          }
        }
        if (!matched) {
          const int x = east_seam ? kGridSize - 1 : sa.lo;
          const int y = east_seam ? sa.lo : kGridSize - 1;
          std::string neighbor_detail =
              pb.col_coords.empty()
                  ? absl::StrFormat("no collision rail on %s edge", edge_b_name)
                  : absl::StrFormat("collision rail at %s=%d on %s edge",
                                    axis_label, *pb.col_coords.begin(),
                                    edge_b_name);
          emit_seam(i, room_b, x, y, "col",
                    absl::StrFormat(
                        "Room 0x%02X %s border collision rail at %s=%d does "
                        "not align with neighbor room 0x%02X (%s).",
                        room_a, edge_a_name, axis_label, sa.lo, room_b,
                        neighbor_detail));
        }
      }
      for (const auto& sb : spans_b) {
        bool matched = false;
        for (const auto& sa : spans_a) {
          if (SpansOverlap(sa, sb)) {
            matched = true;
            break;
          }
        }
        if (!matched) {
          const int x = east_seam ? 0 : sb.lo;
          const int y = east_seam ? sb.lo : 0;
          std::string neighbor_detail =
              pa.col_coords.empty()
                  ? absl::StrFormat("no collision rail on %s edge", edge_a_name)
                  : absl::StrFormat("collision rail at %s=%d on %s edge",
                                    axis_label, *pa.col_coords.begin(),
                                    edge_a_name);
          emit_seam(j, room_a, x, y, "col",
                    absl::StrFormat(
                        "Room 0x%02X %s border collision rail at %s=%d does "
                        "not align with neighbor room 0x%02X (%s).",
                        room_b, edge_b_name, axis_label, sb.lo, room_a,
                        neighbor_detail));
        }
      }

      // 2. Visual-to-visual seam alignment between room A and room B.
      for (int anchor_a : pa.vis_anchors) {
        if (pb.vis_anchors.count(anchor_a) == 0) {
          const int x = east_seam ? kGridSize - 2 : anchor_a;
          const int y = east_seam ? anchor_a : kGridSize - 2;
          std::string neighbor_detail =
              pb.vis_anchors.empty()
                  ? absl::StrFormat("no visual track object on %s edge",
                                    edge_b_name)
                  : absl::StrFormat("visual track object at %s=%d on %s edge",
                                    axis_label, *pb.vis_anchors.begin(),
                                    edge_b_name);
          emit_seam(i, room_b, x, y, "vis",
                    absl::StrFormat(
                        "Room 0x%02X %s border visual track at %s=%d does not "
                        "align with neighbor room 0x%02X (%s).",
                        room_a, edge_a_name, axis_label, anchor_a, room_b,
                        neighbor_detail));
        }
      }
      for (int anchor_b : pb.vis_anchors) {
        if (pa.vis_anchors.count(anchor_b) == 0) {
          const int x = east_seam ? 0 : anchor_b;
          const int y = east_seam ? anchor_b : 0;
          std::string neighbor_detail =
              pa.vis_anchors.empty()
                  ? absl::StrFormat("no visual track object on %s edge",
                                    edge_a_name)
                  : absl::StrFormat("visual track object at %s=%d on %s edge",
                                    axis_label, *pa.vis_anchors.begin(),
                                    edge_a_name);
          emit_seam(j, room_a, x, y, "vis",
                    absl::StrFormat(
                        "Room 0x%02X %s border visual track at %s=%d does not "
                        "align with neighbor room 0x%02X (%s).",
                        room_b, edge_b_name, axis_label, anchor_b, room_a,
                        neighbor_detail));
        }
      }

      // 3. Visual-vs-collision seam alignment on each side of the shared
      //    border (e.g., 0x0031 at y=49 while collision is at y=48).
      auto check_vis_vs_col = [&](size_t idx, int other_room,
                                  const BorderProfile& prof,
                                  const char* edge_name, bool is_far_edge) {
        if (prof.col_coords.empty() || prof.vis_edges.empty()) {
          return;
        }
        for (int c : prof.col_coords) {
          bool covered = false;
          for (const auto& ve : prof.vis_edges) {
            if (c >= ve.anchor && c < ve.anchor + ve.thickness) {
              covered = true;
              break;
            }
          }
          if (!covered) {
            const int x = east_seam ? (is_far_edge ? kGridSize - 1 : 0) : c;
            const int y = east_seam ? c : (is_far_edge ? kGridSize - 1 : 0);
            emit_seam(
                idx, other_room, x, y, "vis_col",
                absl::StrFormat(
                    "Room 0x%02X %s border collision rail at %s=%d does "
                    "not align with its visual track object at %s=%d "
                    "(seam with room 0x%02X).",
                    audits[idx].room_id, edge_name, axis_label, c, axis_label,
                    prof.vis_edges.front().anchor, other_room));
          }
        }
      };
      check_vis_vs_col(i, room_b, pa, edge_a_name, /*is_far_edge=*/true);
      check_vis_vs_col(j, room_a, pb, edge_b_name, /*is_far_edge=*/false);
    }
  }

  // -------------------------------------------------------------------------
  // Check 4: disconnected_track_component
  // Flag rooms that still have > 1 disconnected rail component even after
  // uniting components connected across audited neighbor seams (unless the
  // room is explicitly listed in options.ignore_disconnected_rooms).
  // -------------------------------------------------------------------------
  for (size_t i = 0; i < audits.size(); ++i) {
    if (options.ignore_disconnected_rooms.count(audits[i].room_id) > 0) {
      continue;
    }
    if (analyses[i].local_component_count <= 1) {
      continue;
    }
    std::set<size_t> distinct_global;
    std::vector<std::string> comp_coords;
    std::set<size_t> seen_global_rep;
    // Sort local component representatives deterministically by (y, x).
    std::vector<std::pair<size_t, std::pair<int, int>>> reps(
        analyses[i].comp_rep.begin(), analyses[i].comp_rep.end());
    std::sort(reps.begin(), reps.end(), [](const auto& lhs, const auto& rhs) {
      return std::tie(lhs.second.second, lhs.second.first) <
             std::tie(rhs.second.second, rhs.second.first);
    });
    int first_x = -1;
    int first_y = -1;
    for (const auto& [local_root, xy] : reps) {
      const size_t g = global_uf.Find(local_root_to_global[i].at(local_root));
      distinct_global.insert(g);
      if (seen_global_rep.insert(g).second) {
        if (first_x < 0) {
          first_x = xy.first;
          first_y = xy.second;
        }
        comp_coords.push_back(absl::StrFormat("(%d,%d)", xy.first, xy.second));
      }
    }
    audits[i].track_component_count = static_cast<int>(distinct_global.size());
    if (distinct_global.size() > 1) {
      MinecartAuditFinding f;
      f.code = "disconnected_track_component";
      f.severity = MinecartAuditSeverity::kError;
      f.room_id = audits[i].room_id;
      f.x = first_x;
      f.y = first_y;
      f.message = absl::StrFormat(
          "Room 0x%02X has %zu disconnected minecart track components "
          "(anchors: "
          "%s).",
          audits[i].room_id, distinct_global.size(),
          absl::StrJoin(comp_coords, ", "));
      AppendFinding(audits[i], std::move(f));
    }
  }
}

bool LoadUpperLayerTileAttributes(Rom* rom, const Room& room,
                                  std::array<uint8_t, kGridCells>* out_attrs) {
  if (rom == nullptr || !rom->is_loaded() || out_attrs == nullptr) {
    return false;
  }
  const auto table =
      LoadRoomTileAttributeTable(*rom, room.id(), room.blockset());
  bool any_nonzero = false;
  for (uint8_t v : table) {
    if (v != 0) {
      any_nonzero = true;
      break;
    }
  }
  if (!any_nonzero) {
    return false;
  }

  out_attrs->fill(0);
  std::array<int, kGridCells> bg1_tiles;
  bg1_tiles.fill(-1);

  ObjectDrawer drawer(rom, room.id(), nullptr, nullptr);
  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);
  gfx::BackgroundBuffer buffer1(512, 512);
  gfx::BackgroundBuffer buffer2(512, 512);
  gfx::PaletteGroup palette_group;

  auto draw_obj = [&](RoomObject obj, RoomObject::LayerType layer) {
    obj.SetRom(rom);
    obj.layer_ = layer;
    trace.clear();
    if (!drawer.DrawObject(obj, buffer1, buffer2, palette_group).ok()) {
      return;
    }
    for (const auto& t : trace) {
      if (t.layer == RoomObject::BG2) {
        continue;
      }
      if (t.x_tile >= 0 && t.x_tile < kGridSize && t.y_tile >= 0 &&
          t.y_tile < kGridSize) {
        bg1_tiles[static_cast<size_t>(t.y_tile * kGridSize + t.x_tile)] =
            t.tile_id & 0x3FF;
      }
    }
  };

  RoomLayout layout(rom);
  if (layout.LoadLayout(room.layout_id()).ok()) {
    for (const auto& obj : layout.GetObjects()) {
      draw_obj(obj, RoomObject::LayerType::BG1);
    }
  }
  for (int list = 0; list < 3; ++list) {
    for (const auto& obj : room.GetTileObjects()) {
      if (!UsesRoomObjectStream(obj)) {
        continue;
      }
      const int list_index = std::min<int>(obj.GetLayerValue(), 2);
      if (list_index != list) {
        continue;
      }
      draw_obj(obj,
               MapRoomObjectListIndexToDrawLayer(static_cast<uint8_t>(list)));
    }
  }

  for (size_t idx = 0; idx < kGridCells; ++idx) {
    const int tile = bg1_tiles[idx];
    if (tile >= 0 && tile < static_cast<int>(kTileAttributeTableSize)) {
      (*out_attrs)[idx] = table[static_cast<size_t>(tile)];
    }
  }
  return true;
}

}  // namespace

const char* MinecartAuditSeverityName(MinecartAuditSeverity severity) {
  switch (severity) {
    case MinecartAuditSeverity::kError:
      return "error";
    case MinecartAuditSeverity::kWarning:
      return "warning";
    case MinecartAuditSeverity::kInfo:
      return "info";
  }
  return "error";
}

MinecartAuditReport AuditMinecartRoomInputs(
    const std::vector<MinecartRoomInput>& room_inputs,
    const MinecartAuditOptions& options) {
  MinecartAuditReport report;
  report.rooms.reserve(room_inputs.size());
  std::vector<RoomRailAnalysis> analyses;
  analyses.reserve(room_inputs.size());

  for (const auto& input : room_inputs) {
    RoomMinecartAudit audit;
    audit.room_id = input.room_id;
    RoomRailAnalysis analysis;

    ExtractRoomRailGeometry(input, options, audit, analysis);

    // Collect stop tile positions for sprite placement check.
    std::unordered_set<int> stop_positions;
    for (int y = 0; y < kGridSize; ++y) {
      for (int x = 0; x < kGridSize; ++x) {
        const int offset = y * kGridSize + x;
        if (IsStopTileValue(
                analysis.effective_col[static_cast<size_t>(offset)])) {
          stop_positions.insert(offset);
        }
      }
    }

    // Sprite audit.
    for (const auto& sprite : input.sprites) {
      if (static_cast<int>(sprite.id()) != options.minecart_sprite_id) {
        continue;
      }
      MinecartSpriteAudit spr;
      spr.sprite_id = sprite.id();
      spr.x = sprite.x();
      spr.y = sprite.y();
      spr.subtype = sprite.subtype();
      spr.layer = sprite.layer();
      spr.tile_x = spr.x * 2;
      spr.tile_y = spr.y * 2;
      if (InBounds(spr.tile_x, spr.tile_y)) {
        spr.on_stop_tile =
            stop_positions.find(spr.tile_y * kGridSize + spr.tile_x) !=
            stop_positions.end();
      }
      audit.minecart_sprites.push_back(spr);
    }

    // Effective track collision check (custom collision OR 0x57-0x5A stamps).
    int effective_track_cells = 0;
    for (uint8_t v : analysis.effective_col) {
      if (IsMinecartTrackCollisionTile(v)) {
        ++effective_track_cells;
      }
    }
    const bool has_track_collision = effective_track_cells > 0;
    const bool has_track_objects = audit.track_object_count > 0;
    const bool has_minecart_sprites = !audit.minecart_sprites.empty();
    const bool track_objects_signal =
        has_track_objects && (options.include_track_objects_without_collision ||
                              has_track_collision || has_minecart_sprites);
    bool any_on_stop = false;
    for (const auto& spr : audit.minecart_sprites) {
      if (spr.on_stop_tile) {
        any_on_stop = true;
        break;
      }
    }

    auto add_legacy_issue = [&](const char* code,
                                MinecartAuditSeverity severity,
                                const std::string& legacy_msg) {
      audit.issues.push_back(legacy_msg);
      MinecartAuditFinding f;
      f.code = code;
      f.severity = severity;
      f.room_id = audit.room_id;
      f.message = legacy_msg;
      AppendFinding(audit, std::move(f), /*append_formatted_issue=*/false);
    };

    if ((track_objects_signal || has_minecart_sprites) &&
        !audit.has_custom_collision_data &&
        audit.resizable_track_object_count == 0) {
      add_legacy_issue(
          "missing_custom_collision_data", MinecartAuditSeverity::kError,
          "Room uses minecart objects/sprites but has no custom collision "
          "data.");
    }
    if (has_minecart_sprites && !has_track_collision) {
      add_legacy_issue(
          "minecart_sprite_without_collision", MinecartAuditSeverity::kError,
          "Minecart sprite present but room has no minecart collision tiles.");
    }
    if (track_objects_signal && !has_track_collision) {
      add_legacy_issue(
          "track_objects_without_collision", MinecartAuditSeverity::kError,
          "Track objects present but room has no minecart collision tiles.");
    }
    if (has_track_collision && !has_track_objects) {
      add_legacy_issue(
          "collision_without_track_objects", MinecartAuditSeverity::kError,
          "Minecart collision tiles present but no track objects (0x31) "
          "found.");
    }
    if (has_minecart_sprites && audit.stop_tiles > 0 && !any_on_stop) {
      add_legacy_issue(
          "minecart_sprite_off_stop_tile", MinecartAuditSeverity::kWarning,
          "Minecart sprite present but none placed on a stop tile (B7-BA).");
    }
    if (has_track_collision && audit.stop_tiles == 0) {
      add_legacy_issue("missing_stop_tiles", MinecartAuditSeverity::kError,
                       "Minecart collision tiles present but no stop tiles.");
    }

    // Run direction-aware topology checks whenever the room participates in
    // minecart tracking.
    if (has_track_collision || track_objects_signal) {
      RunIntraRoomTopologyChecks(audit, analysis);
      RunIntraRoomStyleHygieneChecks(audit, analysis, options);
    }

    report.rooms.push_back(std::move(audit));
    analyses.push_back(std::move(analysis));
  }

  RunCrossRoomSeamAndComponentChecks(report.rooms, analyses, options,
                                     report.seam_findings);

  for (const auto& room : report.rooms) {
    for (const auto& f : room.findings) {
      report.all_findings.push_back(f);
    }
  }
  return report;
}

MinecartAuditReport AuditMinecartRooms(Rom* rom,
                                       const std::vector<int>& room_ids,
                                       const MinecartAuditOptions& options) {
  MinecartAuditOptions resolved_options = options;
  if (rom != nullptr && rom->is_loaded()) {
    resolved_options.room_count = ResolveRoomCount(rom->vector());
  }

  std::vector<MinecartRoomInput> inputs;
  inputs.reserve(room_ids.size());
  for (int room_id : room_ids) {
    MinecartRoomInput input;
    input.room_id = room_id;

    Room room = LoadRoomHeaderFromRom(rom, room_id);
    room.LoadObjects();
    room.LoadSprites();
    input.objects = room.GetTileObjects();
    input.sprites = room.GetSprites();

    auto map_or = LoadCustomCollisionMap(rom, room_id);
    bool has_stops = false;
    if (map_or.ok() && map_or.value().has_data) {
      input.custom_collision = std::move(map_or.value());
      for (uint8_t tile : input.custom_collision.tiles) {
        if (IsStopTileValue(tile)) {
          has_stops = true;
          break;
        }
      }
    }

    // Only pay for trace-only drawn-tile attribute lookup when the room
    // actually has stop tiles to check for solid visual bumpers.
    if (has_stops) {
      input.has_base_tile_attributes =
          LoadUpperLayerTileAttributes(rom, room, &input.base_tile_attributes);
    }

    inputs.push_back(std::move(input));
  }

  return AuditMinecartRoomInputs(inputs, resolved_options);
}

}  // namespace yaze::zelda3
