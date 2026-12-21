#include "zelda3/dungeon/minecart_route_model.h"
#include "zelda3/dungeon/minecart_junction.h"
#include "zelda3/dungeon/minecart_switch_channel.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_links.h"

namespace yaze::zelda3 {

namespace {

constexpr int kGridSize = 64;

int CellIndex(int x, int y) {
  return y * kGridSize + x;
}

bool InGrid(int x, int y) {
  return x >= 0 && x < kGridSize && y >= 0 && y < kGridSize;
}

// Converts bitmask direction (kMinecartDir*) to minecart.asm SprMiscB index
// (0=North, 1=East, 2=South, 3=West). Returns -1 if not a cardinal dir.
int DirMaskToAsmIndex(uint8_t dir) {
  switch (dir) {
    case kMinecartDirNorth:
      return 0;
    case kMinecartDirEast:
      return 1;
    case kMinecartDirSouth:
      return 2;
    case kMinecartDirWest:
      return 3;
    default:
      return -1;
  }
}

uint8_t AsmOutputCodeToDirMask(uint8_t code) {
  switch (code) {
    case 1:
      return kMinecartDirNorth;
    case 2:
      return kMinecartDirEast;
    case 3:
      return kMinecartDirSouth;
    case 4:
      return kMinecartDirWest;
    default:
      return kMinecartDirNone;
  }
}

std::string_view StripAsmComment(std::string_view line) {
  const size_t pos = line.find(';');
  if (pos != std::string_view::npos) {
    line = line.substr(0, pos);
  }
  return absl::StripAsciiWhitespace(line);
}

std::optional<int> ParseAsmWordToken(std::string_view token) {
  token = absl::StripAsciiWhitespace(token);
  if (token.empty()) {
    return std::nullopt;
  }
  int base = 10;
  if (token.front() == '$') {
    token.remove_prefix(1);
    base = 16;
  } else if (absl::StartsWithIgnoreCase(token, "0x")) {
    token.remove_prefix(2);
    base = 16;
  }
  if (token.empty()) {
    return std::nullopt;
  }
  uint32_t parsed = 0;
  if (base == 16) {
    if (!absl::SimpleHexAtoi(token, &parsed)) {
      return std::nullopt;
    }
  } else {
    int signed_val = 0;
    if (!absl::SimpleAtoi(token, &signed_val)) {
      return std::nullopt;
    }
    parsed = static_cast<uint32_t>(signed_val) & 0xFFFFu;
  }
  return static_cast<int>(parsed & 0xFFFFu);
}

absl::StatusOr<std::vector<int>> ParseAsmTableWords(
    std::string_view asm_bytes, std::string_view start_label,
    std::string_view end_label) {
  std::vector<std::string_view> lines;
  size_t pos = 0;
  while (pos <= asm_bytes.size()) {
    size_t nl = asm_bytes.find('\n', pos);
    if (nl == std::string_view::npos) {
      lines.push_back(asm_bytes.substr(pos));
      break;
    }
    lines.push_back(asm_bytes.substr(pos, nl - pos));
    pos = nl + 1;
  }

  bool in_section = false;
  struct IfBranch {
    bool saw_else = false;
    bool take_if_branch = true;
    std::vector<int> if_words;
    std::vector<int> else_words;
  };
  std::vector<IfBranch> if_stack;
  std::vector<int> words;

  auto append_word = [&](int value) {
    if (!if_stack.empty()) {
      auto& top = if_stack.back();
      if (top.saw_else) {
        top.else_words.push_back(value);
      } else {
        top.if_words.push_back(value);
      }
    } else {
      words.push_back(value);
    }
  };

  for (std::string_view raw_line : lines) {
    std::string_view line = StripAsmComment(raw_line);
    if (line.empty()) {
      continue;
    }
    if (!in_section) {
      if (line == start_label ||
          absl::StartsWith(line, std::string(start_label) + " ") ||
          absl::StartsWith(line, std::string(start_label) + ":")) {
        in_section = true;
      }
      continue;
    }
    if (!end_label.empty() &&
        (line == end_label || absl::StartsWith(line, end_label))) {
      break;
    }
    // Stop cleanly when encountering the next table label or assert line for
    // a subsequent table.
    if (line != start_label && line.front() == '.' &&
        line.find(' ') == std::string_view::npos) {
      break;
    }

    if (absl::StartsWithIgnoreCase(line, "if ")) {
      IfBranch branch;
      // Default Asar minecart source defines `== 1` or `!ENABLE... == 1` as
      // active unless `if 0`.
      std::string cond = absl::AsciiStrToLower(line.substr(3));
      branch.take_if_branch = (absl::StripAsciiWhitespace(cond) != "0");
      if_stack.push_back(std::move(branch));
      continue;
    }
    if (absl::EqualsIgnoreCase(line, "else")) {
      if (!if_stack.empty()) {
        if_stack.back().saw_else = true;
      }
      continue;
    }
    if (absl::EqualsIgnoreCase(line, "endif")) {
      if (!if_stack.empty()) {
        IfBranch done = std::move(if_stack.back());
        if_stack.pop_back();
        const auto& chosen = (done.take_if_branch ||
                              done.else_words.size() != kMinecartTrackSlotCount)
                                 ? done.if_words
                                 : done.else_words;
        for (int v : chosen) {
          append_word(v);
        }
      }
      continue;
    }
    if (absl::StartsWithIgnoreCase(line, "assert ")) {
      continue;
    }

    std::string_view payload;
    if (absl::StartsWithIgnoreCase(line, "dw ")) {
      payload = absl::StripAsciiWhitespace(line.substr(3));
    } else if (absl::StartsWithIgnoreCase(line, "dc.w ")) {
      payload = absl::StripAsciiWhitespace(line.substr(5));
    } else {
      continue;
    }

    size_t start = 0;
    while (start <= payload.size()) {
      size_t comma = payload.find(',', start);
      std::string_view tok = (comma == std::string_view::npos)
                                 ? payload.substr(start)
                                 : payload.substr(start, comma - start);
      auto val = ParseAsmWordToken(tok);
      if (!val.has_value()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Invalid word literal '%s' in %s", tok, start_label));
      }
      append_word(*val);
      if (comma == std::string_view::npos) {
        break;
      }
      start = comma + 1;
    }
  }

  if (!in_section) {
    return absl::NotFoundError(
        absl::StrFormat("Missing %s label in minecart source", start_label));
  }
  if (static_cast<int>(words.size()) != kMinecartTrackSlotCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Expected %d entries in %s, found %zu",
                        kMinecartTrackSlotCount, start_label, words.size()));
  }
  return words;
}

uint8_t DefaultCollisionTileForVisualObject(int object_id, int subtype,
                                            int track_object_id) {
  if (object_id == track_object_id) {
    if (track_object_id == kMinecartTrackObjectId) {
      switch (subtype) {
        case 0:
        case 7:
          return 0xB0;
        case 1:
        case 6:
          return 0xB1;
        case 2:
        case 8:
          return 0xB2;
        case 3:
        case 9:
          return 0xB4;
        case 4:
        case 10:
          return 0xB3;
        case 5:
        case 11:
          return 0xB5;
        case 12:
        case 14:
          return 0xB6;
        default:
          return 0;
      }
    }
    return 0xB6;
  }
  if (object_id == kMinecartTJunctionObjectId) {
    switch (subtype) {
      case 3:
      case 7:
        return 0xBC;  // open N, W, E (closed S)
      case 4:
      case 8:
        return 0xBB;  // open S, W, E (closed N)
      case 5:
      case 9:
        return 0xBE;  // open N, S, E (closed W)
      case 6:
      case 10:
        return 0xBD;  // open N, S, W (closed E)
      default:
        return 0;
    }
  }
  if (IsResizableHorizontalMinecartTrack(object_id)) {
    return 0xB0;
  }
  if (IsResizableVerticalMinecartTrack(object_id)) {
    return 0xB1;
  }
  return 0;
}

// How many shared `$042C` interactive slots (up to 16 = $20 bytes) this
// dungeon object consumes at room load (mirrors room_collision.cc).
int InteractiveSlotsConsumedByObject(const RoomObject& obj) {
  const int id = obj.id_;
  const int sub = obj.size_ & 0x1F;
  if (id == kMinecartLooseRubbleObjectId &&
      sub == kMinecartLooseRubbleSubtype) {
    return 1;
  }
  if (id == 0xF96 || id == 0xFAF || id == 0xFAB || id == 0xFB0) {
    return 1;
  }
  if (id == 0xFAC || id == 0xFC7) {
    return 4;
  }
  if (id == 0x095 || id == 0x0BC || id == 0x096 || id == 0x0BD) {
    return (obj.size_ & 0x0F) + 1;
  }
  return 0;
}

bool IsSolidDecorativeObject(const RoomObject& obj) {
  const int id = obj.id_;
  if (id == kMinecartLooseRubbleObjectId &&
      (obj.size_ & 0x1F) == kMinecartLooseRubbleSubtype) {
    return false;
  }
  // Known solid props that collide on floor 0 if placed on rails:
  // pots, hammer pegs, statues, rocks, chests, blocks, braziers.
  return id == 0x038 || id == 0x095 || id == 0x096 || id == 0x0BC ||
         id == 0x0BD || id == 0x11C || id == 0x134 || id == 0xF96 ||
         id == 0xF99 || id == 0xF9A || id == 0xFAB || id == 0xFAC ||
         id == 0xFAF || id == 0xFB0 || id == 0xFB1 || id == 0xFB2;
}

bool IsMinecartRailCollisionTile(uint8_t tile) {
  return MinecartCollisionTileDirMask(tile) != kMinecartDirNone;
}

bool IsStopTile(uint8_t tile) {
  return tile >= 0xB7 && tile <= 0xBA;
}

bool IsSwitchTile(uint8_t tile) {
  return tile >= 0xD0 && tile <= 0xD3;
}

bool IsCornerTile(uint8_t tile) {
  return tile >= 0xB2 && tile <= 0xB5;
}

std::pair<int, int> DirStepDelta(uint8_t dir, int step = 2) {
  switch (dir) {
    case kMinecartDirNorth:
      return {0, -step};
    case kMinecartDirSouth:
      return {0, step};
    case kMinecartDirWest:
      return {-step, 0};
    case kMinecartDirEast:
      return {step, 0};
    default:
      return {0, 0};
  }
}

std::pair<std::pair<int, int>, std::pair<int, int>> TwoWheelProbeCells(
    int cx, int cy, uint8_t dir) {
  switch (dir) {
    case kMinecartDirNorth:
      return {{cx, cy - 1}, {cx + 1, cy - 1}};
    case kMinecartDirSouth:
      return {{cx, cy + 2}, {cx + 1, cy + 2}};
    case kMinecartDirWest:
      return {{cx - 1, cy}, {cx - 1, cy + 1}};
    case kMinecartDirEast:
      return {{cx + 2, cy}, {cx + 2, cy + 1}};
    default:
      return {{-1, -1}, {-1, -1}};
  }
}

uint8_t InferNeighborStepDir(const MinecartRoomRouteView& room_view, int tx,
                             int ty, int floor, uint8_t tile,
                             uint8_t current_dir, bool switch_on) {
  if (IsCornerTile(tile)) {
    return ResolveMinecartCornerExitDir(tile, current_dir);
  }
  if (IsSwitchTile(tile)) {
    return ResolveMinecartSwitchExitDir(tile, current_dir, switch_on);
  }
  if (tile == 0xB6 || (tile >= 0xBB && tile <= 0xBE))
    return MinecartJunctionDefault(tile, current_dir);
  const uint8_t ports = MinecartCollisionTileDirMask(tile);
  if (ports == kMinecartDirNone) {
    return kMinecartDirNone;
  }
  if (ports & current_dir) {
    return current_dir;
  }
  // Keep the existing recovery for other malformed rail entries.
  const uint8_t rev = OppositeMinecartDir(current_dir);
  const std::array<uint8_t, 4> kDirs = {kMinecartDirNorth, kMinecartDirSouth,
                                        kMinecartDirWest, kMinecartDirEast};
  for (uint8_t candidate : kDirs) {
    if (candidate == rev || !(ports & candidate)) {
      continue;
    }
    const auto [dx, dy] = DirStepDelta(candidate, 2);
    const int nx = tx + dx;
    const int ny = ty + dy;
    if (!InGrid(nx, ny)) {
      return candidate;
    }
    const uint8_t next_tile = room_view.RailTileAt(nx, ny, floor);
    if (MinecartCollisionTileDirMask(next_tile) &
        OppositeMinecartDir(candidate)) {
      return candidate;
    }
  }
  return kMinecartDirNone;
}

std::optional<MinecartRoadblockInfo> FindRubbleAtCell(
    const MinecartRoomRouteView& room_view, int px, int py, int floor,
    const std::map<std::pair<int, size_t>, RubbleSimState>& rubble_states) {
  for (const auto& rb : room_view.roadblocks) {
    // LooseRubble_Register skips the stamp at slot 16. CartAhead checks
    // the registered slot tag, not the drawn object's bounding box.
    if (!rb.is_registered_rubble)
      continue;
    const int rb_floor = (rb.layer == 1) ? 1 : 0;
    if (rb_floor != floor) {
      continue;
    }
    if (px >= rb.tile_x && px < rb.tile_x + rb.width && py >= rb.tile_y &&
        py < rb.tile_y + rb.height) {
      auto it = rubble_states.find({room_view.room_id, rb.object_index});
      if (it != rubble_states.end() && it->second == RubbleSimState::kCleared) {
        continue;
      }
      return rb;
    }
  }
  return std::nullopt;
}

uint8_t LookupStopDeparture(uint8_t stop_tile) {
  if (!IsStopTile(stop_tile)) {
    return kMinecartDirNone;
  }
  return MinecartCollisionTileDirMask(stop_tile);
}

bool TryCrossRoomEdge(const MinecartNetworkModel& model, int room_id, int tx,
                      int ty, uint8_t dir, int floor, int* out_room_id,
                      int* out_tx, int* out_ty) {
  const auto* room_view = model.FindRoom(room_id);
  if (!room_view) {
    return false;
  }
  // Compute neighbor via room_view.edge_joins first, falling back to aligned
  // cell check along adjacent room edge.
  for (const auto& join : room_view->edge_joins) {
    if (join.dir != dir || join.to_room < 0) {
      continue;
    }
    if ((dir == kMinecartDirNorth || dir == kMinecartDirSouth) &&
        std::abs(join.tile_x - tx) <= 1) {
      const auto* dest = model.FindRoom(join.to_room);
      if (!dest) {
        continue;
      }
      const int ny = (dir == kMinecartDirSouth)
                         ? (dest->RailTileAt(tx, 0, floor) ? 0 : 2)
                         : (dest->RailTileAt(tx, 62, floor) ? 62 : 60);
      if (MinecartCollisionTileDirMask(dest->RailTileAt(tx, ny, floor)) &
          OppositeMinecartDir(dir)) {
        *out_room_id = join.to_room;
        *out_tx = tx;
        *out_ty = ny;
        return true;
      }
      // Also check custom collision edge cell directly (e.g. (46, 0) / (46, 63))
      if (IsMinecartRailCollisionTile(dest->RailTileAt(
              join.neighbor_tile_x, join.neighbor_tile_y, floor))) {
        *out_room_id = join.to_room;
        *out_tx = join.neighbor_tile_x & ~1;
        *out_ty = (dir == kMinecartDirSouth) ? 0 : 62;
        return true;
      }
    }
    if ((dir == kMinecartDirWest || dir == kMinecartDirEast) &&
        std::abs(join.tile_y - ty) <= 1) {
      const auto* dest = model.FindRoom(join.to_room);
      if (!dest) {
        continue;
      }
      const int nx = (dir == kMinecartDirEast)
                         ? (dest->RailTileAt(0, ty, floor) ? 0 : 2)
                         : (dest->RailTileAt(62, ty, floor) ? 62 : 60);
      if (MinecartCollisionTileDirMask(dest->RailTileAt(nx, ty, floor)) &
          OppositeMinecartDir(dir)) {
        *out_room_id = join.to_room;
        *out_tx = nx;
        *out_ty = ty;
        return true;
      }
      if (IsMinecartRailCollisionTile(dest->RailTileAt(
              join.neighbor_tile_x, join.neighbor_tile_y, floor))) {
        *out_room_id = join.to_room;
        *out_tx = (dir == kMinecartDirEast) ? 0 : 62;
        *out_ty = join.neighbor_tile_y & ~1;
        return true;
      }
    }
  }
  return false;
}

}  // namespace

std::optional<std::pair<int, int>> MinecartStartLocalTileCoords(
    const MinecartTrackStart& start) {
  if (start.room_id <= 0) {
    return std::nullopt;
  }
  const int base_x = (start.room_id & 0x0F) * 512;
  const int base_y = (start.room_id >> 4) * 512;
  const int rel_x = start.start_x - base_x;
  const int rel_y = start.start_y - base_y;
  if (rel_x < 0 || rel_y < 0 || rel_x >= 512 || rel_y >= 512) {
    return std::nullopt;
  }
  return std::make_pair(rel_x / 8, rel_y / 8);
}

absl::StatusOr<std::vector<MinecartTrackStart>> ParseMinecartStartTableFromAsm(
    std::string_view asm_bytes) {
  auto rooms = ParseAsmTableWords(asm_bytes, ".TrackStartingRooms",
                                  ".TrackStartingRoomsEnd");
  if (!rooms.ok()) {
    return rooms.status();
  }
  auto xs =
      ParseAsmTableWords(asm_bytes, ".TrackStartingX", ".TrackStartingXEnd");
  if (!xs.ok()) {
    return xs.status();
  }
  auto ys =
      ParseAsmTableWords(asm_bytes, ".TrackStartingY", ".TrackStartingYEnd");
  if (!ys.ok()) {
    return ys.status();
  }
  std::vector<MinecartTrackStart> starts;
  starts.reserve(kMinecartTrackSlotCount);
  for (int i = 0; i < kMinecartTrackSlotCount; ++i) {
    starts.push_back(MinecartTrackStart{
        .id = i,
        .room_id = (*rooms)[i],
        .start_x = (*xs)[i],
        .start_y = (*ys)[i],
    });
  }
  return starts;
}

const char* MinecartDockRoleName(MinecartDockRole role) {
  switch (role) {
    case MinecartDockRole::kHome:
      return "home";
    case MinecartDockRole::kReturn:
      return "return";
    case MinecartDockRole::kStandalone:
      return "standalone";
    case MinecartDockRole::kUnassigned:
      return "unassigned";
  }
  return "unknown";
}

uint8_t MinecartRoomRouteView::RailTileAt(int tile_x, int tile_y,
                                          int floor) const {
  if (!InGrid(tile_x, tile_y)) {
    return 0;
  }
  const int idx = CellIndex(tile_x, tile_y);
  return floor == 1 ? rail_tiles_floor1[idx] : rail_tiles_floor0[idx];
}

const MinecartRoomRouteView* MinecartNetworkModel::FindRoom(int room_id) const {
  auto it = rooms.find(room_id);
  return it != rooms.end() ? &it->second : nullptr;
}

const MinecartRouteSummary* MinecartNetworkModel::FindRoute(
    int route_id) const {
  auto it = routes.find(route_id);
  return it != routes.end() ? &it->second : nullptr;
}

const MinecartChannelSummary* MinecartNetworkModel::FindChannel(
    int channel) const {
  auto it = channels.find(channel);
  return it != channels.end() ? &it->second : nullptr;
}

std::pair<uint8_t, uint8_t> MinecartSwitchTileStatePorts(uint8_t switch_tile) {
  switch (switch_tile) {
    case 0xD0:  // TL <-> TR
      return {kMinecartDirSouth | kMinecartDirEast,
              kMinecartDirSouth | kMinecartDirWest};
    case 0xD1:  // BL <-> TL
      return {kMinecartDirNorth | kMinecartDirEast,
              kMinecartDirSouth | kMinecartDirEast};
    case 0xD2:  // TR <-> BR
      return {kMinecartDirSouth | kMinecartDirWest,
              kMinecartDirNorth | kMinecartDirWest};
    case 0xD3:  // BR <-> BL
      return {kMinecartDirNorth | kMinecartDirWest,
              kMinecartDirNorth | kMinecartDirEast};
    default:
      return {kMinecartDirNone, kMinecartDirNone};
  }
}

uint8_t ResolveMinecartSwitchExitDir(uint8_t switch_tile, uint8_t travel_dir,
                                     bool switch_on) {
  if (!IsSwitchTile(switch_tile)) {
    return kMinecartDirNone;
  }
  const int row = DirMaskToAsmIndex(travel_dir);
  if (row < 0) {
    return kMinecartDirNone;
  }
  // Exact lookup table from HandleDynamicSwitchTileDirections (.DirectionTileLookup).
  // Rows: N=0, E=1, S=2, W=3.
  // Cols: ($D0 Off, $D0 On, $D1 Off, $D1 On, $D2 Off, $D2 On, $D3 Off, $D3 On).
  static constexpr uint8_t kTable[4][8] = {
      {0x02, 0x04, 0x00, 0x02, 0x04, 0x00, 0x00, 0x00},  // Moving North
      {0x00, 0x03, 0x00, 0x00, 0x03, 0x01, 0x01, 0x00},  // Moving East
      {0x00, 0x00, 0x02, 0x00, 0x00, 0x04, 0x04, 0x02},  // Moving South
      {0x03, 0x00, 0x01, 0x03, 0x00, 0x00, 0x00, 0x01},  // Moving West
  };
  const int col = (switch_tile - 0xD0) * 2 + (switch_on ? 1 : 0);
  const uint8_t code = kTable[row][col];
  if (code == 0) {
    return travel_dir;
  }
  return AsmOutputCodeToDirMask(code);
}

uint8_t ResolveMinecartCornerExitDir(uint8_t corner_tile, uint8_t travel_dir) {
  if (!IsCornerTile(corner_tile)) {
    return kMinecartDirNone;
  }
  const int row = DirMaskToAsmIndex(travel_dir);
  if (row < 0) {
    return kMinecartDirNone;
  }
  // Exact lookup table from CheckForCornerTiles (.DirectionTileLookup).
  // Cols: TL($B2), BL($B3), TR($B4), BR($B5).
  static constexpr uint8_t kTable[4][4] = {
      {0x02, 0x00, 0x04, 0x00},  // Moving North
      {0x00, 0x00, 0x03, 0x01},  // Moving East
      {0x00, 0x02, 0x00, 0x04},  // Moving South
      {0x03, 0x01, 0x00, 0x00},  // Moving West
  };
  const uint8_t code = kTable[row][corner_tile - 0xB2];
  return AsmOutputCodeToDirMask(code);
}

const char* MinecartRideOutcomeName(MinecartRideOutcome outcome) {
  switch (outcome) {
    case MinecartRideOutcome::kReachedDock:
      return "reached_dock";
    case MinecartRideOutcome::kBlockedByRubble:
      return "blocked_by_rubble";
    case MinecartRideOutcome::kBlockedByCart:
      return "blocked_by_cart";
    case MinecartRideOutcome::kBlockedByDecorativeArt:
      return "blocked_by_decorative_art";
    case MinecartRideOutcome::kWrongFacingStop:
      return "wrong_facing_stop";
    case MinecartRideOutcome::kDerailOrDeadEnd:
      return "derail_or_dead_end";
    case MinecartRideOutcome::kLoop:
      return "loop";
    case MinecartRideOutcome::kStepLimit:
      return "step_limit";
  }
  return "unknown";
}

MinecartRoomInput BuildMinecartRoomInputFromRoom(const Room& room) {
  MinecartRoomInput input;
  input.room_id = room.id();
  input.objects = room.GetTileObjects();
  input.sprites = room.GetSprites();
  input.custom_collision = room.custom_collision();
  return input;
}

std::vector<MinecartRoomInput> BuildMinecartRoomInputsFromRom(
    Rom* rom, const std::vector<int>& room_ids) {
  std::vector<MinecartRoomInput> inputs;
  if (!rom || !rom->is_loaded()) {
    return inputs;
  }
  const int room_count = ResolveRoomCount(rom->vector());
  inputs.reserve(room_ids.size());
  for (int room_id : room_ids) {
    if (room_id < 0 || room_id >= room_count) {
      continue;
    }
    Room room = LoadRoomHeaderFromRom(rom, room_id);
    room.LoadObjects();
    room.LoadSprites();
    MinecartRoomInput input = BuildMinecartRoomInputFromRoom(room);
    auto col = LoadCustomCollisionMap(rom, room_id);
    if (col.ok()) {
      input.custom_collision = *col;
    }
    inputs.push_back(std::move(input));
  }
  return inputs;
}

MinecartNetworkModel BuildMinecartNetworkModel(
    const std::vector<MinecartRoomInput>& room_inputs,
    std::span<const MinecartTrackStart> starts,
    const MinecartAuditOptions& options) {
  MinecartNetworkModel model;
  model.starts.assign(starts.begin(), starts.end());

  std::map<int, MinecartTrackStart> start_by_id;
  for (const auto& start : model.starts) {
    if (start.room_id > 0) {
      start_by_id[start.id] = start;
    }
  }

  for (const auto& input : room_inputs) {
    MinecartRoomRouteView view;
    view.room_id = input.room_id;
    view.custom_collision = input.custom_collision;
    view.has_custom_collision = input.custom_collision.HasOverrides();

    int slot_cursor = 0;
    for (size_t i = 0; i < input.objects.size(); ++i) {
      const auto& obj = input.objects[i];
      const int sub = obj.size_ & 0x1F;
      const int floor = (obj.GetLayerValue() == 1) ? 1 : 0;

      if (IsMinecartTrackVisualObject(obj.id_, sub, options.track_object_id)) {
        const uint8_t col_tile = DefaultCollisionTileForVisualObject(
            obj.id_, sub, options.track_object_id);
        if (col_tile != 0) {
          auto& grid =
              floor == 1 ? view.rail_tiles_floor1 : view.rail_tiles_floor0;
          if (IsResizableHorizontalMinecartTrack(obj.id_)) {
            const int span = ((obj.size_ & 0x0F) + 1) * 2;
            const int rows = (obj.y_ == 63) ? 1 : 2;
            for (int dy = 0; dy < rows; ++dy) {
              for (int dx = 0; dx < span; ++dx) {
                const int px = obj.x_ + dx;
                const int py = obj.y_ + dy;
                if (InGrid(px, py)) {
                  grid[CellIndex(px, py)] = col_tile;
                }
              }
            }
          } else if (IsResizableVerticalMinecartTrack(obj.id_)) {
            const int span = ((obj.size_ & 0x0F) + 1) * 2;
            const int cols = (obj.x_ == 63) ? 1 : 2;
            for (int dy = 0; dy < span; ++dy) {
              for (int dx = 0; dx < cols; ++dx) {
                const int px = obj.x_ + dx;
                const int py = obj.y_ + dy;
                if (InGrid(px, py)) {
                  grid[CellIndex(px, py)] = col_tile;
                }
              }
            }
          } else {
            for (int dy = 0; dy < 2; ++dy) {
              for (int dx = 0; dx < 2; ++dx) {
                const int px = obj.x_ + dx;
                const int py = obj.y_ + dy;
                if (InGrid(px, py)) {
                  grid[CellIndex(px, py)] = col_tile;
                }
              }
            }
          }
        }
      }

      if (obj.id_ == kMinecartLooseRubbleObjectId &&
          sub == kMinecartLooseRubbleSubtype) {
        MinecartRoadblockInfo rb;
        rb.room_id = input.room_id;
        rb.object_index = i;
        rb.object_id = obj.id_;
        rb.subtype = sub;
        rb.tile_x = obj.x_;
        rb.tile_y = obj.y_;
        rb.width = 2;
        rb.height = 2;
        rb.layer = obj.GetLayerValue();
        rb.interactive_slot_index = slot_cursor;
        rb.is_registered_rubble = (slot_cursor < kMaxRoomInteractiveSlots);
        view.roadblocks.push_back(rb);
      }

      slot_cursor += InteractiveSlotsConsumedByObject(obj);

      if (floor == 0 && IsSolidDecorativeObject(obj)) {
        for (int dy = 0; dy < 2; ++dy) {
          for (int dx = 0; dx < 2; ++dx) {
            if (InGrid(obj.x_ + dx, obj.y_ + dy)) {
              view.solid_decor_floor0[CellIndex(obj.x_ + dx, obj.y_ + dy)] =
                  true;
            }
          }
        }
      }
    }
    view.interactive_slot_count = slot_cursor;

    // Overlay explicit custom collision on floor 0.
    for (int y = 0; y < kGridSize; ++y) {
      for (int x = 0; x < kGridSize; ++x) {
        const int idx = CellIndex(x, y);
        if (!input.custom_collision.HasOverride(idx)) {
          continue;
        }
        const uint8_t tile = input.custom_collision.tiles[idx];
        if (IsMinecartRailCollisionTile(tile)) {
          view.rail_tiles_floor0[idx] = tile;
        } else if (tile == 0) {
          // Explicit zero in custom collision clears floor-0 runtime behavior.
          view.rail_tiles_floor0[idx] = 0;
        }
      }
    }

    for (size_t s = 0; s < input.sprites.size(); ++s) {
      const auto& sprite = input.sprites[s];
      if (sprite.deleted()) {
        continue;
      }
      const int tx = sprite.x() * 2;
      const int ty = sprite.y() * 2;
      if (sprite.id() == options.minecart_sprite_id) {
        MinecartDockInfo dock;
        dock.room_id = input.room_id;
        dock.sprite_index = s;
        dock.route_id = sprite.subtype();
        dock.tile_x = tx;
        dock.tile_y = ty;
        dock.layer = sprite.layer();
        const int dock_floor = (sprite.layer() == 1) ? 1 : 0;
        const uint8_t cell_tile = view.RailTileAt(tx, ty, dock_floor);
        dock.stop_tile = IsStopTile(cell_tile) ? cell_tile : 0;
        dock.depart_dir = LookupStopDeparture(dock.stop_tile);
        dock.has_valid_stop = dock.depart_dir != kMinecartDirNone;

        auto st_it = start_by_id.find(dock.route_id);
        if (st_it != start_by_id.end()) {
          auto local = MinecartStartLocalTileCoords(st_it->second);
          if (st_it->second.room_id == input.room_id && local &&
              local->first == tx && local->second == ty) {
            dock.role = MinecartDockRole::kHome;
          } else {
            dock.role = MinecartDockRole::kReturn;
          }
        } else {
          dock.role = dock.route_id == 0 ? MinecartDockRole::kUnassigned
                                         : MinecartDockRole::kStandalone;
        }
        view.docks.push_back(dock);
      } else if (sprite.id() == kMinecartLeverSpriteId) {
        const int channel = MinecartRoomSwitchChannel(
            input.room_id, sprite.id(), sprite.subtype());
        if (channel < 0)
          continue;
        view.levers.push_back(MinecartSwitchLeverInfo{
            .room_id = input.room_id,
            .sprite_index = s,
            .channel = channel,
            .tile_x = tx,
            .tile_y = ty,
            .layer = sprite.layer(),
        });
      } else if (sprite.id() == kMinecartSwitchTrackSpriteId) {
        if (MinecartRoomSwitchChannel(input.room_id, sprite.id(),
                                      sprite.subtype()) < 0)
          continue;
        const int sw_floor = (sprite.layer() == 1) ? 1 : 0;
        const uint8_t sw_tile = view.RailTileAt(tx, ty, sw_floor);
        const auto ports = MinecartSwitchTileStatePorts(sw_tile);
        view.switch_tracks.push_back(MinecartSwitchTrackInfo{
            .room_id = input.room_id,
            .sprite_index = s,
            .channel = sprite.subtype(),
            .tile_x = tx,
            .tile_y = ty,
            .layer = sprite.layer(),
            .switch_tile = sw_tile,
            .state0_ports = ports.first,
            .state1_ports = ports.second,
            .has_valid_switch_tile = IsSwitchTile(sw_tile),
        });
      }
    }

    if (view.interactive_slot_count > kMaxRoomInteractiveSlots) {
      model.network_findings.push_back(MinecartAuditFinding{
          .code = "interactive_slot_overflow",
          .severity = MinecartAuditSeverity::kError,
          .room_id = input.room_id,
          .message = absl::StrFormat(
              "Room 0x%03X consumes %d/%d interactive slots ($042C)",
              input.room_id, view.interactive_slot_count,
              kMaxRoomInteractiveSlots),
      });
    }

    model.rooms.emplace(input.room_id, std::move(view));
  }

  // Compute cross-room edge joins.
  for (auto& [room_id, view] : model.rooms) {
    struct EdgeSpec {
      int link_dir;
      uint8_t dir;
      int edge_coord;
      int opp_coord;
    };
    const std::array<EdgeSpec, 4> kEdges = {{
        {0, kMinecartDirNorth, 0, 62},
        {1, kMinecartDirSouth, 62, 0},
        {2, kMinecartDirWest, 0, 62},
        {3, kMinecartDirEast, 62, 0},
    }};
    for (const auto& edge : kEdges) {
      const int to_room =
          DungeonNeighborRoom(room_id, edge.link_dir, options.room_count);
      const auto* neighbor = (to_room >= 0) ? model.FindRoom(to_room) : nullptr;
      const bool vertical =
          (edge.dir == kMinecartDirNorth || edge.dir == kMinecartDirSouth);
      for (int c = 0; c < kGridSize; c += 2) {
        int tx = vertical ? c : edge.edge_coord;
        int ty = vertical ? edge.edge_coord : c;
        uint8_t tile = view.RailTileAt(tx, ty, 0);
        // Check odd outer seam row/col (e.g. y=63 or x=63) as well.
        if (!IsMinecartRailCollisionTile(tile) && edge.edge_coord == 62) {
          const int odd_x = vertical ? c : 63;
          const int odd_y = vertical ? 63 : c;
          const uint8_t odd_tile = view.RailTileAt(odd_x, odd_y, 0);
          if (IsMinecartRailCollisionTile(odd_tile)) {
            tx = odd_x;
            ty = odd_y;
            tile = odd_tile;
          }
        }
        if (!(MinecartCollisionTileDirMask(tile) & edge.dir)) {
          continue;
        }
        MinecartRoomEdgeJoin join;
        join.from_room = room_id;
        join.to_room = to_room;
        join.dir = edge.dir;
        join.tile_x = tx;
        join.tile_y = ty;
        join.neighbor_tile_x = vertical ? (tx & ~1) : edge.opp_coord;
        join.neighbor_tile_y = vertical ? edge.opp_coord : (ty & ~1);
        if (neighbor != nullptr) {
          const uint8_t opp_dir = OppositeMinecartDir(edge.dir);
          uint8_t ntile = neighbor->RailTileAt(join.neighbor_tile_x,
                                               join.neighbor_tile_y, 0);
          if (!IsMinecartRailCollisionTile(ntile) && edge.opp_coord == 0) {
            const int inner_x = vertical ? (tx & ~1) : 2;
            const int inner_y = vertical ? 2 : (ty & ~1);
            ntile = neighbor->RailTileAt(inner_x, inner_y, 0);
          }
          if (!IsMinecartRailCollisionTile(ntile) && edge.opp_coord == 62) {
            const int outer_x = vertical ? (tx & ~1) : 63;
            const int outer_y = vertical ? 63 : (ty & ~1);
            ntile = neighbor->RailTileAt(outer_x, outer_y, 0);
          }
          join.compatible =
              (MinecartCollisionTileDirMask(ntile) & opp_dir) != 0;
        }
        view.edge_joins.push_back(join);
      }
    }
  }

  // Group switch channels.
  for (const auto& [room_id, view] : model.rooms) {
    for (const auto& lever : view.levers) {
      auto& ch = model.channels[lever.channel];
      ch.channel = lever.channel;
      ch.levers.push_back(lever);
      if (std::find(ch.affected_rooms.begin(), ch.affected_rooms.end(),
                    room_id) == ch.affected_rooms.end()) {
        ch.affected_rooms.push_back(room_id);
      }
    }
    for (const auto& sw : view.switch_tracks) {
      auto& ch = model.channels[sw.channel];
      ch.channel = sw.channel;
      ch.tracks.push_back(sw);
      if (std::find(ch.affected_rooms.begin(), ch.affected_rooms.end(),
                    room_id) == ch.affected_rooms.end()) {
        ch.affected_rooms.push_back(room_id);
      }
      if (!sw.has_valid_switch_tile) {
        model.network_findings.push_back(MinecartAuditFinding{
            .code = "switch_sprite_missing_tile",
            .severity = MinecartAuditSeverity::kError,
            .room_id = room_id,
            .x = sw.tile_x,
            .y = sw.tile_y,
            .message = absl::StrFormat(
                "Switch track sprite ($B0 ch %d) in 0x%03X (%d,%d) is not "
                "on a $D0-$D3 switch collision cell",
                sw.channel, room_id, sw.tile_x, sw.tile_y),
        });
      }
    }
  }
  for (const auto& [channel_id, ch] : model.channels) {
    if (ch.levers.empty() && !ch.tracks.empty()) {
      model.network_findings.push_back(MinecartAuditFinding{
          .code = "switch_track_without_lever",
          .severity = MinecartAuditSeverity::kWarning,
          .room_id = ch.tracks.front().room_id,
          .x = ch.tracks.front().tile_x,
          .y = ch.tracks.front().tile_y,
          .message = absl::StrFormat(
              "Switch channel %d has %zu track(s) and no $AF lever", channel_id,
              ch.tracks.size()),
      });
    } else if (!ch.levers.empty() && ch.tracks.empty()) {
      model.network_findings.push_back(MinecartAuditFinding{
          .code = "lever_without_switch_track",
          .severity = MinecartAuditSeverity::kWarning,
          .room_id = ch.levers.front().room_id,
          .x = ch.levers.front().tile_x,
          .y = ch.levers.front().tile_y,
          .message = absl::StrFormat(
              "Switch channel %d lever in 0x%03X (%d,%d) has no $B0 switch "
              "track",
              channel_id, ch.levers.front().room_id, ch.levers.front().tile_x,
              ch.levers.front().tile_y),
      });
    }
  }

  // Build route summaries by docking start table + placed $A3 placements.
  for (const auto& [route_id, start] : start_by_id) {
    auto& summary = model.routes[route_id];
    summary.route_id = route_id;
    summary.connected_rooms.push_back(start.room_id);
  }
  for (const auto& [room_id, view] : model.rooms) {
    for (const auto& dock : view.docks) {
      auto& summary = model.routes[dock.route_id];
      summary.route_id = dock.route_id;
      if (dock.role == MinecartDockRole::kHome && !summary.home_dock) {
        summary.home_dock = dock;
      } else if (dock.role == MinecartDockRole::kReturn) {
        summary.return_docks.push_back(dock);
      } else if (!summary.home_dock) {
        summary.home_dock = dock;
      } else {
        summary.return_docks.push_back(dock);
      }
      if (std::find(summary.connected_rooms.begin(),
                    summary.connected_rooms.end(),
                    room_id) == summary.connected_rooms.end()) {
        summary.connected_rooms.push_back(room_id);
      }
    }
  }

  // Trace forward/switch variants from each route's home dock with all rubble
  // cleared to discover reachable rooms, competing routes, and missing
  // restoration placements.
  for (auto& [route_id, summary] : model.routes) {
    if (!summary.home_dock || !summary.home_dock->has_valid_stop) {
      continue;
    }
    const auto* home_room = model.FindRoom(summary.home_dock->room_id);
    if (!home_room) {
      continue;
    }
    std::set<int> visited_rooms;
    std::map<int, MinecartRoadblockInfo> contacted;
    std::set<std::pair<int, size_t>> contacts;
    std::set<int> competing;
    visited_rooms.insert(summary.home_dock->room_id);

    // Cover all combinations for small networks, then single-channel
    // alternatives for larger ones to keep interactive analysis bounded.
    std::vector<uint32_t> masks = {0};
    for (const auto& [ch_id, ch] : model.channels) {
      if (ch_id < 0 || ch_id >= 32)
        continue;
      const size_t count = model.channels.size() <= 4 ? masks.size() : 1;
      for (size_t i = 0; i < count; ++i) {
        masks.push_back(masks[i] | (1u << ch_id));
      }
    }
    auto audit_leg = [&](MinecartRideTraceOptions& opts) {
      // Only a wheel contact can park the cart. Clear each actual hit in
      // simulation, then trace again to discover stops behind the first.
      MinecartRideTraceResult trace = TraceMinecartRide(model, opts);
      while (trace.blocking_rubble) {
        const auto& rb = *trace.blocking_rubble;
        contacted.try_emplace(rb.room_id, rb);
        contacts.emplace(rb.room_id, rb.object_index);
        if (!opts.rubble_states
                 .emplace(std::make_pair(rb.room_id, rb.object_index),
                          RubbleSimState::kCleared)
                 .second) {
          break;
        }
        trace = TraceMinecartRide(model, opts);
      }
      for (const auto& step : trace.steps) {
        visited_rooms.insert(step.room_id);
      }
      // Check occupied-by-other-cart stops along any branch.
      if (trace.outcome == MinecartRideOutcome::kBlockedByCart) {
        if (const auto* r = model.FindRoom(trace.end_room_id)) {
          for (const auto& other : r->docks) {
            if (other.route_id != route_id && other.layer == trace.end_floor &&
                other.tile_x == trace.end_tile_x &&
                other.tile_y == trace.end_tile_y) {
              competing.insert(other.route_id);
            }
          }
        }
      }
      return trace;
    };
    for (uint32_t mask : masks) {
      MinecartRideTraceOptions opts;
      opts.start_room_id = summary.home_dock->room_id;
      opts.start_tile_x = summary.home_dock->tile_x;
      opts.start_tile_y = summary.home_dock->tile_y;
      opts.start_dir = summary.home_dock->depart_dir;
      opts.start_floor = (summary.home_dock->layer == 1) ? 1 : 0;
      opts.route_id = route_id;
      opts.switch_channel_mask = mask;
      // Match the inspector's single steering choice. Branch only from
      // default traces so that successive junctions do not multiply paths.
      auto alternatives = [](const MinecartRideTraceResult& trace,
                             const MinecartRideTraceOptions& start,
                             auto visit) {
        for (const auto& step : trace.steps) {
          if (step.rail_tile != 0xB6 &&
              (step.rail_tile < 0xBB || step.rail_tile > 0xBE))
            continue;
          const auto ports = MinecartCollisionTileDirMask(step.rail_tile);
          const auto automatic =
              MinecartJunctionDefault(step.rail_tile, step.dir);
          for (uint8_t dir : {kMinecartDirNorth, kMinecartDirSouth,
                              kMinecartDirWest, kMinecartDirEast}) {
            if (!(ports & dir) || dir == automatic || dir == step.dir ||
                dir == OppositeMinecartDir(step.dir))
              continue;
            auto choice = start;
            choice.turn_room = step.room_id;
            choice.turn_x = step.tile_x;
            choice.turn_y = step.tile_y;
            choice.turn_dir = dir;
            visit(choice);
          }
        }
      };
      auto round_trip = [&](MinecartRideTraceOptions leg) {
        const bool automatic = leg.turn_room < 0;
        const auto out = audit_leg(leg);
        if (out.outcome == MinecartRideOutcome::kReachedDock) {
          // A steering choice belongs only to the outbound leg. Carry
          // forward the switch state and any rubble this trip cleared.
          leg.start_room_id = out.end_room_id;
          leg.start_tile_x = out.end_tile_x;
          leg.start_tile_y = out.end_tile_y;
          leg.start_floor = out.end_floor;
          leg.start_dir = kMinecartDirNone;
          leg.turn_room = -1;
          leg.turn_dir = kMinecartDirNone;
          auto back = leg;
          const auto returned = audit_leg(back);
          if (automatic)
            alternatives(returned, leg, audit_leg);
        }
        return out;
      };
      const auto out = round_trip(opts);
      alternatives(out, opts, round_trip);
    }

    for (int r_id : visited_rooms) {
      if (std::find(summary.connected_rooms.begin(),
                    summary.connected_rooms.end(),
                    r_id) == summary.connected_rooms.end()) {
        summary.connected_rooms.push_back(r_id);
      }
      const auto* r_view = model.FindRoom(r_id);
      if (!r_view) {
        continue;
      }
      bool has_restoration_dock = false;
      for (const auto& dock : r_view->docks) {
        if (dock.route_id == route_id) {
          has_restoration_dock = true;
        }
      }
      // A room containing rubble where Link can abandon a cart mid-route
      // needs a placement with this route's ID so custody restores on re-entry.
      const auto hit = contacted.find(r_id);
      if (hit != contacted.end() && !has_restoration_dock) {
        summary.missing_restoration_rooms.push_back(r_id);
        for (const auto& contact : contacts) {
          if (contact.first == r_id) {
            summary.missing_restoration_rubble.insert(contact);
          }
        }
        model.network_findings.push_back(MinecartAuditFinding{
            .code = "missing_restoration_dock",
            .severity = MinecartAuditSeverity::kError,
            .room_id = r_id,
            .x = hit->second.tile_x,
            .y = hit->second.tile_y,
            .message = absl::StrFormat(
                "Route %d traverses loose rubble in 0x%03X without a $A3 "
                "placement for route %d",
                route_id, r_id, route_id),
        });
      }
    }
    summary.competing_route_ids.assign(competing.begin(), competing.end());
    for (int other_id : competing) {
      if (route_id < other_id) {
        model.network_findings.push_back(MinecartAuditFinding{
            .code = "competing_cart_routes",
            .severity = MinecartAuditSeverity::kError,
            .room_id = summary.home_dock->room_id,
            .x = summary.home_dock->tile_x,
            .y = summary.home_dock->tile_y,
            .message = absl::StrFormat(
                "Routes %d and %d occupy the same connected track without a "
                "shared passenger ID",
                route_id, other_id),
        });
      }
    }
  }

  return model;
}

MinecartRideTraceResult TraceMinecartRide(
    const MinecartNetworkModel& model, const MinecartRideTraceOptions& opts) {
  MinecartRideTraceResult result;
  int room_id = opts.start_room_id;
  int tx = opts.start_tile_x & ~1;
  int ty = opts.start_tile_y & ~1;
  uint8_t dir = opts.start_dir;
  int floor = opts.start_floor;

  const auto* start_room = model.FindRoom(room_id);
  if (!start_room) {
    result.outcome = MinecartRideOutcome::kDerailOrDeadEnd;
    result.end_room_id = room_id;
    result.end_tile_x = tx;
    result.end_tile_y = ty;
    result.end_dir = dir;
    result.end_floor = floor;
    result.issues.push_back(MinecartRideIssue{
        .code = "unknown_start_room",
        .severity = MinecartAuditSeverity::kError,
        .room_id = room_id,
        .tile_x = tx,
        .tile_y = ty,
        .message =
            absl::StrFormat("Room 0x%03X not loaded in network model", room_id),
    });
    return result;
  }

  // Arrival bumpers can sit between the normal 16px rail samples.
  // Keep their exact character coordinate for the first departure.
  if (InGrid(opts.start_tile_x, opts.start_tile_y) &&
      IsStopTile(start_room->RailTileAt(opts.start_tile_x, opts.start_tile_y,
                                        floor))) {
    tx = opts.start_tile_x;
    ty = opts.start_tile_y;
  }
  if (dir == kMinecartDirNone) {
    dir = LookupStopDeparture(start_room->RailTileAt(tx, ty, floor));
  }
  if (dir == kMinecartDirNone) {
    result.outcome = MinecartRideOutcome::kDerailOrDeadEnd;
    result.end_room_id = room_id;
    result.end_tile_x = tx;
    result.end_tile_y = ty;
    result.end_dir = kMinecartDirNone;
    result.end_floor = floor;
    result.issues.push_back(MinecartRideIssue{
        .code = "no_departure_direction",
        .severity = MinecartAuditSeverity::kError,
        .room_id = room_id,
        .tile_x = tx,
        .tile_y = ty,
        .message = absl::StrFormat(
            "No departure direction or stop tile at 0x%03X (%d,%d)", room_id,
            tx, ty),
    });
    return result;
  }

  struct VisitKey {
    int room_id;
    int tx;
    int ty;
    uint8_t dir;
    int floor;
    bool operator<(const VisitKey& o) const {
      if (room_id != o.room_id)
        return room_id < o.room_id;
      if (tx != o.tx)
        return tx < o.tx;
      if (ty != o.ty)
        return ty < o.ty;
      if (dir != o.dir)
        return dir < o.dir;
      return floor < o.floor;
    }
  };
  std::set<VisitKey> visited;

  const int max_steps = std::max(1, opts.max_steps);
  for (int step_idx = 0; step_idx < max_steps; ++step_idx) {
    const auto* room_view = model.FindRoom(room_id);
    if (!room_view) {
      result.outcome = MinecartRideOutcome::kDerailOrDeadEnd;
      break;
    }

    const uint8_t cur_tile = room_view->RailTileAt(tx, ty, floor);
    VisitKey key{room_id, tx, ty, dir, floor};
    if (!visited.insert(key).second) {
      result.outcome = MinecartRideOutcome::kLoop;
      result.issues.push_back(MinecartRideIssue{
          .code = "ride_loop",
          .severity = MinecartAuditSeverity::kInfo,
          .room_id = room_id,
          .tile_x = tx,
          .tile_y = ty,
          .message =
              absl::StrFormat("Ride loops at 0x%03X (%d,%d)", room_id, tx, ty),
      });
      break;
    }

    result.steps.push_back(MinecartRideStep{
        .room_id = room_id,
        .tile_x = tx,
        .tile_y = ty,
        .dir = dir,
        .floor = floor,
        .rail_tile = cur_tile,
    });

    // Check stops / corners / switches when already beyond the launch step.
    if (step_idx > 0) {
      if (IsStopTile(cur_tile)) {
        const uint8_t expected_bumper = MinecartStopBumperDir(cur_tile);
        if (dir == expected_bumper) {
          // Stopped cleanly at dock/bumper. Check whether another route owns a
          // cart parked on this stop.
          result.outcome = MinecartRideOutcome::kReachedDock;
          for (const auto& dock : room_view->docks) {
            if (dock.tile_x == tx && dock.tile_y == ty && opts.route_id >= 0 &&
                dock.route_id != opts.route_id && dock.layer == floor) {
              result.outcome = MinecartRideOutcome::kBlockedByCart;
              result.issues.push_back(MinecartRideIssue{
                  .code = "occupied_dock_collision",
                  .severity = MinecartAuditSeverity::kError,
                  .room_id = room_id,
                  .tile_x = tx,
                  .tile_y = ty,
                  .message = absl::StrFormat(
                      "Route %d has a cart placed at this stop in 0x%03X "
                      "(%d,%d)",
                      dock.route_id, room_id, tx, ty),
              });
            }
          }
        } else {
          result.outcome = MinecartRideOutcome::kWrongFacingStop;
          result.issues.push_back(MinecartRideIssue{
              .code = "wrong_facing_stop",
              .severity = MinecartAuditSeverity::kError,
              .room_id = room_id,
              .tile_x = tx,
              .tile_y = ty,
              .message = absl::StrFormat(
                  "Stop tile 0x%02X at 0x%03X (%d,%d) does not face incoming "
                  "%s motion",
                  cur_tile, room_id, tx, ty, MinecartDirName(dir)),
          });
        }
        break;
      }

      if (IsSwitchTile(cur_tile)) {
        const MinecartSwitchTrackInfo* matched_sw = nullptr;
        for (const auto& sw : room_view->switch_tracks) {
          if (sw.tile_x == tx && sw.tile_y == ty) {
            matched_sw = &sw;
            break;
          }
        }
        if (!matched_sw) {
          result.issues.push_back(MinecartRideIssue{
              .code = "missing_switch_sprite",
              .severity = MinecartAuditSeverity::kError,
              .room_id = room_id,
              .tile_x = tx,
              .tile_y = ty,
              .message = absl::StrFormat(
                  "Switch tile 0x%02X at 0x%03X (%d,%d) has no $B0 sprite",
                  cur_tile, room_id, tx, ty),
          });
        } else {
          const int ch = matched_sw->channel;
          const bool sw_on =
              (ch >= 0 && ch < 32) && ((opts.switch_channel_mask >> ch) & 1u);
          dir = ResolveMinecartSwitchExitDir(cur_tile, dir, sw_on);
        }
      } else if (IsCornerTile(cur_tile)) {
        const uint8_t next_dir = ResolveMinecartCornerExitDir(cur_tile, dir);
        if (next_dir == kMinecartDirNone) {
          result.outcome = MinecartRideOutcome::kDerailOrDeadEnd;
          result.issues.push_back(MinecartRideIssue{
              .code = "invalid_corner_entry",
              .severity = MinecartAuditSeverity::kError,
              .room_id = room_id,
              .tile_x = tx,
              .tile_y = ty,
              .message = absl::StrFormat(
                  "Corner tile 0x%02X at 0x%03X (%d,%d) cannot be entered "
                  "heading %s",
                  cur_tile, room_id, tx, ty, MinecartDirName(dir)),
          });
          break;
        }
        dir = next_dir;
      } else {
        const bool manual =
            cur_tile == 0xB6 || (cur_tile >= 0xBB && cur_tile <= 0xBE);
        const bool turn =
            manual && room_id == opts.turn_room && tx == opts.turn_x &&
            ty == opts.turn_y && opts.turn_dir != OppositeMinecartDir(dir) &&
            (MinecartCollisionTileDirMask(cur_tile) & opts.turn_dir);
        const uint8_t resolved_dir =
            turn ? opts.turn_dir
                 : InferNeighborStepDir(*room_view, tx, ty, floor, cur_tile,
                                        dir, false);
        if (resolved_dir == kMinecartDirNone) {
          result.outcome = MinecartRideOutcome::kDerailOrDeadEnd;
          result.issues.push_back(MinecartRideIssue{
              .code = "dead_end_without_stop",
              .severity = MinecartAuditSeverity::kError,
              .room_id = room_id,
              .tile_x = tx,
              .tile_y = ty,
              .message = absl::StrFormat(
                  "Rail ends at 0x%03X (%d,%d) heading %s without a stop tile",
                  room_id, tx, ty, MinecartDirName(dir)),
          });
          break;
        }
        dir = resolved_dir;
      }
    }

    // Two-wheel probe before stepping.
    const auto [w1, w2] = TwoWheelProbeCells(tx, ty, dir);
    std::optional<MinecartRoadblockInfo> hit_rubble;
    if (InGrid(w1.first, w1.second)) {
      hit_rubble = FindRubbleAtCell(*room_view, w1.first, w1.second, floor,
                                    opts.rubble_states);
    }
    if (!hit_rubble && InGrid(w2.first, w2.second)) {
      hit_rubble = FindRubbleAtCell(*room_view, w2.first, w2.second, floor,
                                    opts.rubble_states);
    }
    if (hit_rubble) {
      result.outcome = MinecartRideOutcome::kBlockedByRubble;
      result.blocking_rubble = *hit_rubble;
      break;
    }

    // Check competing parked dock ahead on the lane (excluding our start tile).
    const bool half_step =
        step_idx == 0 &&
        ((dir == kMinecartDirEast || dir == kMinecartDirWest) ? tx & 1
                                                              : ty & 1);
    const auto [dx, dy] = DirStepDelta(dir, half_step ? 1 : 2);
    const int ntx = tx + dx;
    const int nty = ty + dy;

    if (!InGrid(ntx, nty)) {
      int next_room = -1;
      int enter_x = 0;
      int enter_y = 0;
      if (TryCrossRoomEdge(model, room_id, tx, ty, dir, floor, &next_room,
                           &enter_x, &enter_y)) {
        room_id = next_room;
        tx = enter_x;
        ty = enter_y;
        continue;
      }
      result.outcome = MinecartRideOutcome::kDerailOrDeadEnd;
      result.issues.push_back(MinecartRideIssue{
          .code = "unmatched_room_edge",
          .severity = MinecartAuditSeverity::kError,
          .room_id = room_id,
          .tile_x = tx,
          .tile_y = ty,
          .message = absl::StrFormat(
              "Track exits room 0x%03X (%d,%d) %s without a matching neighbor "
              "rail",
              room_id, tx, ty, MinecartDirName(dir)),
      });
      break;
    }

    // Check floor-0 solid decorative obstructions on the next 2x2 step.
    if (floor == 0 && (room_view->solid_decor_floor0[CellIndex(ntx, nty)] ||
                       room_view->solid_decor_floor0[CellIndex(
                           std::min(ntx + 1, 63), std::min(nty + 1, 63))])) {
      result.outcome = MinecartRideOutcome::kBlockedByDecorativeArt;
      result.issues.push_back(MinecartRideIssue{
          .code = "decorative_blockage",
          .severity = MinecartAuditSeverity::kError,
          .room_id = room_id,
          .tile_x = ntx,
          .tile_y = nty,
          .message = absl::StrFormat(
              "Decorative solid object blocks track at 0x%03X (%d,%d)", room_id,
              ntx, nty),
      });
      break;
    }

    // Check another route's parked dock occupying the next cell when it isn't
    // a matching bumper stop (passing through or colliding mid-track).
    for (const auto& dock : room_view->docks) {
      if (dock.tile_x == ntx && dock.tile_y == nty && opts.route_id >= 0 &&
          dock.route_id != opts.route_id && dock.layer == floor &&
          !IsStopTile(room_view->RailTileAt(ntx, nty, floor))) {
        result.outcome = MinecartRideOutcome::kBlockedByCart;
        result.issues.push_back(MinecartRideIssue{
            .code = "competing_cart_on_track",
            .severity = MinecartAuditSeverity::kError,
            .room_id = room_id,
            .tile_x = ntx,
            .tile_y = nty,
            .message = absl::StrFormat(
                "Route %d has a cart placed on the rail at 0x%03X (%d,%d)",
                dock.route_id, room_id, ntx, nty),
        });
        tx = ntx;
        ty = nty;
        result.end_room_id = room_id;
        result.end_tile_x = tx;
        result.end_tile_y = ty;
        result.end_dir = dir;
        result.end_floor = floor;
        return result;
      }
    }

    // Stop tiles can be placed on half-cell (8px) coordinates (e.g. odd Y).
    const int mid_x = tx + dx / 2;
    const int mid_y = ty + dy / 2;
    if (InGrid(mid_x, mid_y)) {
      const uint8_t mid_tile = room_view->RailTileAt(mid_x, mid_y, floor);
      if (step_idx > 0 && IsStopTile(mid_tile)) {
        tx = mid_x;
        ty = mid_y;
        continue;
      }
    }

    const uint8_t next_tile = room_view->RailTileAt(ntx, nty, floor);
    if (!IsMinecartRailCollisionTile(next_tile)) {
      result.outcome = MinecartRideOutcome::kDerailOrDeadEnd;
      result.issues.push_back(MinecartRideIssue{
          .code = "missing_next_rail",
          .severity = MinecartAuditSeverity::kError,
          .room_id = room_id,
          .tile_x = tx,
          .tile_y = ty,
          .message = absl::StrFormat(
              "No rail tile at 0x%03X (%d,%d) heading %s from (%d,%d)", room_id,
              ntx, nty, MinecartDirName(dir), tx, ty),
      });
      break;
    }

    tx = ntx;
    ty = nty;
    if (step_idx + 1 == max_steps) {
      result.outcome = MinecartRideOutcome::kStepLimit;
    }
  }

  result.end_room_id = room_id;
  result.end_tile_x = tx;
  result.end_tile_y = ty;
  result.end_dir = dir;
  result.end_floor = floor;
  return result;
}

std::pair<MinecartRideTraceResult, MinecartRideTraceResult>
TraceSwitchTrackBranches(const MinecartNetworkModel& model, int room_id,
                         int tile_x, int tile_y, uint8_t travel_dir,
                         int route_id) {
  int channel = -1;
  if (const auto* room_view = model.FindRoom(room_id)) {
    for (const auto& sw : room_view->switch_tracks) {
      if (sw.tile_x == (tile_x & ~1) && sw.tile_y == (tile_y & ~1)) {
        channel = sw.channel;
        break;
      }
    }
  }

  MinecartRideTraceOptions off_opts;
  off_opts.start_room_id = room_id;
  off_opts.start_tile_x = tile_x & ~1;
  off_opts.start_tile_y = tile_y & ~1;
  off_opts.start_dir = travel_dir;
  off_opts.route_id = route_id;
  off_opts.switch_channel_mask = 0;

  MinecartRideTraceOptions on_opts = off_opts;
  if (channel >= 0 && channel < 32) {
    on_opts.switch_channel_mask = (1u << channel);
  }
  if (const auto* room_view = model.FindRoom(room_id)) {
    const uint8_t sw_tile = room_view->RailTileAt(tile_x & ~1, tile_y & ~1, 0);
    if (IsSwitchTile(sw_tile)) {
      off_opts.start_dir =
          ResolveMinecartSwitchExitDir(sw_tile, travel_dir, false);
      on_opts.start_dir =
          ResolveMinecartSwitchExitDir(sw_tile, travel_dir, true);
    }
  }

  return {TraceMinecartRide(model, off_opts),
          TraceMinecartRide(model, on_opts)};
}

}  // namespace yaze::zelda3
