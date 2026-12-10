#include "zelda3/dungeon/room_pattern.h"

#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <memory>
#include <string_view>
#include <tuple>

#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_path_audit.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/geometry/object_geometry.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/game_data.h"

namespace yaze::zelda3 {
namespace {
std::string Role(int id, std::string_view name) {
  if (id == 0xFAF)
    return "liftable-pot";
  if (id == 0x095 || id == 0x0BC)
    return "pot-trim";
  if (id == 0xC2 || id == 0xC3)
    return "pit-mask";
  if (id == 0xD9)
    return "swim-mask";
  if (id == 0xC6 || id == 0xD7 || id == 0xFF3 || (id >= 0xA5 && id <= 0xAC))
    return "layer-mask";
  if (id == 0x34 || id == 0x71 || id == 0x8D || id == 0x8E || id == 0xB3 ||
      id == 0xB4)
    return "carpet-trim";
  if (id == 0x33 || id == 0x70 || id == 0xB2)
    return "carpet";
  if ((id >= 0x123 && id <= 0x12A && id != 0x124) || id == 0x3C ||
      (id >= 0x4D && id <= 0x4F))
    return "furniture";
  if (name.find("ceiling") != name.npos || name.starts_with("Ceiling"))
    return "ceiling";
  if (name.starts_with("Water") || name.starts_with("Flood water") ||
      name.starts_with("Waterfall"))
    return "water";
  if (name.starts_with("Pit"))
    return "pit";
  if (name.starts_with("Rail") || name.find(" rail") != name.npos)
    return "railing";
  if (name.starts_with("Floor") || name.find(" floor") != name.npos)
    return "floor";
  if (name.starts_with("Wall decor") || name.starts_with("Drapes") ||
      name.starts_with("Wall flair"))
    return "ornament";
  if (name.find("wall") != name.npos || name.starts_with("Wall"))
    return "wall";
  return "other";
}
}  // namespace

absl::StatusOr<PatternObject> DescribePatternObject(const RoomObject& o,
                                                    bool oracle) {
  const int id = o.id_, size = o.size();
  if (o.is_expanded_) {
    if (!o.rom())
      return absl::FailedPreconditionError(
          "Expanded object needs its ROM catalog");
    ASSIGN_OR_RETURN(auto catalog,
                     ExpandedEntityCatalog::LoadFromRomAndManifest(*o.rom()));
    ASSIGN_OR_RETURN(auto draw,
                     catalog.ResolveObjectForDraw(o.expanded_id_, size));
    if (draw.width_tiles <= 0 || draw.height_tiles <= 0)
      return absl::FailedPreconditionError(
          "Expanded object has no resolved footprint");
    return PatternObject{
        draw.def->collision_kind == ExpandedObjectCollisionKind::kAutoCartStop
            ? "cart-stop"
            : "expanded-object",
        draw.def->display_name,
        {o.x(), o.y(), draw.width_tiles, draw.height_tiles}};
  }
  if (oracle && IsMinecartTrackVisualObject(id, size)) {
    const int span = 2 * (size + 1);
    return PatternObject{
        "cart-rail",
        IsResizableMinecartTrackObject(id)
            ? "resizable track"
            : (id == 0x32 ? "track junction" : "track stamp"),
        {o.x(), o.y(), IsResizableHorizontalMinecartTrack(id) ? span : 2,
         IsResizableVerticalMinecartTrack(id) ? span : 2}};
  }
  std::string name = GetObjectName(id);
  std::string role = Role(id, name);
  if (oracle && (id == 0x31 || id == 0x32)) {
    if (id == 0x31)
      name = size == 13 ? "wall sword" : "small statue";
    else {
      constexpr std::array<const char*, 3> props = {"furnace", "firewood",
                                                    "ice chair"};
      name = size < 3     ? props[size]
             : size == 11 ? "timber kettle"
                          : "sky crack";
    }
    const int extent = id == 0x32 && size == 0 ? 4 : 2;
    if (id == 0x31 || size < 3 || size == 11)
      return PatternObject{"oracle-prop", name, {o.x(), o.y(), extent, extent}};
    // Bounding extents of the four sparse source stamps in Oracle's $032 table.
    constexpr std::array<int, 4> widths = {4, 4, 4, 3}, heights = {2, 4, 3, 3};
    return PatternObject{"sky-crack",
                         name,
                         {o.x(), o.y(), widths[size - 12], heights[size - 12]}};
  }
  if (oracle && (id == 0x54 || id == 0x6E)) {
    if (size > 1)
      return absl::UnimplementedError(
          "Unrecognized Oracle boss or prison object subtype");
    if (id == 0x54)
      return PatternObject{"boss-body",
                           size ? "Manhandla body" : "Kydreeok body",
                           {o.x(), o.y(), size ? 5 : 6, size ? 5 : 7}};
    return PatternObject{"conditional-object",
                         size ? "Minish wall hole" : "prison table",
                         {o.x(), o.y(), size ? 3 : 6, 4}};
  }
  if (oracle && id == 0xFB0) {
    name = "heavy pot";
    role = "heavy-pot";
  }
  if (id == 0x34 || id == 0x22)
    return PatternObject{role, name, {o.x(), o.y(), size + 4, 1}};
  if (id == 0x71 || id == 0x69)
    return PatternObject{role, name, {o.x(), o.y(), 1, size + 4}};
  ASSIGN_OR_RETURN(auto b, ObjectGeometry::Get().MeasureByObjectId(o));
  return PatternObject{role,
                       name,
                       {o.x() + b.min_x_tiles, o.y() + b.min_y_tiles,
                        b.width_tiles, b.height_tiles}};
}

absl::StatusOr<FixedLayoutShape> ReadFixedLayoutShape(Rom& rom, int layout_id) {
  RoomLayout layout(&rom);
  RETURN_IF_ERROR(layout.LoadLayout(layout_id));
  FixedLayoutShape shape{layout_id, {}};
  for (const auto& o : layout.GetObjects()) {
    ASSIGN_OR_RETURN(auto d, DescribePatternObject(o, false));
    if (d.role == "wall" || d.role == "ceiling" ||
        (o.id_ >= 0x100 && o.id_ <= 0x10F)) {
      shape.structure.push_back({o.id_, o.size(), o.GetLayerValue(), d.bounds});
    }
  }
  return shape;
}

absl::Status FixedLayoutShape::Check(int room, WallBounds box,
                                     bool door) const {
  for (const auto& piece : structure) {
    const bool ceiling = piece.id == 0 || piece.id == 0x60 || piece.id == 0xC0;
    // A doorway cuts its wall face. Ceiling strips drawn across that face
    // still separate the chambers, even when the wall run spans both.
    if ((door && !ceiling) || !PatternIntersects(box, piece.bounds))
      continue;
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room $%03X layout %d: %s footprint (%d,%d %dx%d) crosses fixed %s "
        "$%03X at Tile8 (%d,%d)",
        room, layout_id, door ? "door" : "floor", box.x, box.y, box.width,
        box.height, ceiling ? "ceiling" : "wall/corner", piece.id,
        std::max(box.x, piece.bounds.x), std::max(box.y, piece.bounds.y)));
  }
  return absl::OkStatus();
}

bool IsLayoutFloor(const RoomObject& o) {
  if (o.is_expanded_)
    return false;
  const auto role = Role(o.id_, GetObjectName(o.id_));
  return role == "floor" || role == "carpet" || role == "carpet-trim" ||
         o.id_ == 0xC8;
}

absl::Status CheckFloorLayout(Rom& rom, int room, int layout,
                              const RoomObject& object) {
  if (!IsLayoutFloor(object))
    return absl::OkStatus();
  ASSIGN_OR_RETURN(auto shape, ReadFixedLayoutShape(rom, layout));
  ASSIGN_OR_RETURN(auto floor, DescribePatternObject(object, false));
  return shape.Check(room, floor.bounds, false);
}

absl::Status CheckDoorSlotOccupancy(const Room& room, DoorDirection direction,
                                    uint8_t position, DoorType type,
                                    std::optional<size_t> moving) {
  const auto& doors = room.GetDoors();
  bool paired = false;
  for (size_t i = 0; i < doors.size(); ++i) {
    const auto& door = doors[i];
    if (moving == i || door.position != position || door.direction != direction)
      continue;
    if (!paired && IsExitMarkerPair(door.type, type)) {
      paired = true;
      continue;
    }
    return absl::FailedPreconditionError(absl::StrFormat(
        "Door slot already used: %s pos=%d holds type 0x%02X at index %zu",
        GetDoorDirectionName(direction), position, static_cast<int>(door.type),
        i));
  }
  return absl::OkStatus();
}

absl::Status CheckDoorLayout(Rom& rom, int room, int layout, DoorDirection dir,
                             int slot, DoorType type) {
  return CheckDoorLayout(rom, room, layout, dir, slot, type, nullptr);
}

absl::Status CheckDoorLayout(Rom& rom, int room, int layout, DoorDirection dir,
                             int slot, DoorType type,
                             DoorLayoutEvidence* evidence) {
  DoorLayoutEvidence unused;
  if (!evidence)
    evidence = &unused;
  *evidence = {};
  if (type == DoorType::ExitMarker || type == DoorType::DungeonSwapMarker ||
      type == DoorType::LayerSwapMarker) {
    evidence->local = evidence->receiving = "marker_not_checked";
    return absl::OkStatus();
  }
  auto footprint = [type](int position, DoorDirection side) {
    auto [px, py, width, height] =
        DoorPositionManager::GetDoorEditorBounds(position, side, type);
    return WallBounds{px / 8, py / 8, width / 8, height / 8};
  };
  ASSIGN_OR_RETURN(auto shape, ReadFixedLayoutShape(rom, layout));
  auto local = shape.Check(room, footprint(slot, dir), true);
  evidence->local =
      local.ok() ? "clear_fixed_ceiling" : "fixed_ceiling_conflict";
  if (!local.ok())
    return local;
  // These outer doors use the neighboring grid room. Exit/stair/expanded
  // destinations require their own routing evidence.
  if (type != DoorType::NormalDoor && type != DoorType::NormalDoorLower &&
      type != DoorType::SmallKeyDoor && type != DoorType::BigKeyDoor &&
      type != DoorType::BombableDoor && type != DoorType::DoubleSidedShutter &&
      type != DoorType::BottomSidedShutter &&
      type != DoorType::TopSidedShutter) {
    evidence->receiving = "special_transition_unexamined";
    return absl::OkStatus();
  }
  if (!IsOuterDoorPosition(static_cast<int>(dir), slot)) {
    evidence->receiving = "interior_slot";
    return absl::OkStatus();
  }
  const int peer =
      DungeonNeighborRoom(room, static_cast<int>(dir), ResolveRoomCount(rom));
  if (peer < 0) {
    evidence->receiving = "no_grid_neighbor";
    return absl::OkStatus();
  }
  evidence->receiving_room = peer;
  const auto opposite = DoorDirectionFromRaw(static_cast<uint8_t>(dir) ^ 1);
  auto neighbor = InspectDungeonObjectStream(rom, peer);
  if (!neighbor.ok()) {
    // Compiled runtime dispatchers select streams from live game state, so
    // peer layout inspection cannot choose one stream without a runtime state.
    if (absl::IsFailedPrecondition(neighbor.status()) &&
        HasCompiledRoomObjectHook(rom.vector()) &&
        absl::StrContains(neighbor.status().message(),
                          "explicit runtime water state")) {
      evidence->receiving = "requires_runtime_water_state";
      return absl::OkStatus();
    }
    return neighbor.status();
  }
  const int peer_layout = (neighbor->encoded_stream.at(1) >> 2) & 7;
  ASSIGN_OR_RETURN(auto other, ReadFixedLayoutShape(rom, peer_layout));
  auto status = other.Check(peer, footprint((slot + 6) % 12, opposite), true);
  evidence->receiving =
      status.ok() ? "clear_fixed_ceiling" : "fixed_ceiling_conflict";
  if (!status.ok())
    return absl::FailedPreconditionError(
        absl::StrFormat("Receiving side of room $%03X door slot %d: %s", room,
                        slot, status.message()));
  return absl::OkStatus();
}

absl::StatusOr<std::vector<WallObstacle>> CollisionRailBounds(Rom* rom,
                                                              int room) {
  ASSIGN_OR_RETURN(auto map, LoadCustomCollisionMap(rom, room));
  std::vector<WallObstacle> result;
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64;) {
      const int start = x;
      const auto tile = map.tiles[y * 64 + x++];
      if (!MinecartCollisionTileDirMask(tile))
        continue;
      while (x < 64 && map.tiles[y * 64 + x] == tile)
        ++x;
      result.push_back({{start, y, x - start, 1},
                        absl::StrFormat("cart collision $%02X", tile)});
    }
  return result;
}

WallPoint DoorApproachAnchor(int slot, DoorDirection dir, DoorType type) {
  auto [px, py, pw, ph] =
      DoorPositionManager::GetDoorEditorBounds(slot, dir, type);
  int x = px / 8, y = py / 8, w = pw / 8, h = ph / 8;
  switch (dir) {
    case DoorDirection::North:
      return {x + (w - 2) / 2, y + h};
    case DoorDirection::South:
      return {x + (w - 2) / 2, y - 2};
    case DoorDirection::West:
      return {x + w, y + (h - 2) / 2};
    case DoorDirection::East:
      return {x - 2, y + (h - 2) / 2};
  }
  return {-1, -1};
}

absl::StatusOr<FurnishingAccess> ReadFurnishingAccess(
    Rom& rom, Room& room, int room_id, std::optional<int> entrance_id,
    std::optional<int> door_index, bool oracle) {
  return ReadFurnishingAccess(rom, room, room_id, entrance_id, door_index,
                              oracle, nullptr);
}

absl::StatusOr<FurnishingAccess> ReadFurnishingAccess(
    Rom& rom, Room& room, int room_id, std::optional<int> entrance_id,
    std::optional<int> door_index, bool oracle, int* origin_plane) {
  auto data = std::make_unique<GameData>();
  RETURN_IF_ERROR(LoadGameData(rom, *data));
  FurnishingAccess access;
  int layer = 0;
  std::optional<uint8_t> blockset;
  if (door_index) {
    const auto& doors = room.GetDoors();
    if (*door_index < 0 || *door_index >= static_cast<int>(doors.size()))
      return absl::InvalidArgumentError(
          "Door index outside the authored door list");
    const auto& door = doors[*door_index];
    if (door.type != DoorType::NormalDoor &&
        door.type != DoorType::NormalDoorLower)
      return absl::InvalidArgumentError(
          "Choose an ordinary open entry door; gated door states require their "
          "own approach");
    layer = door.type == DoorType::NormalDoorLower;
    access.start = DoorApproachAnchor(door.position, door.direction, door.type);
    access.origin =
        absl::StrFormat("%s door index %d slot %d", door.GetDirectionName(),
                        *door_index, door.position);
  } else {
    if (!entrance_id &&
        room_id < static_cast<int>(data->room_default_entrances.size())) {
      const auto& entry = data->room_default_entrances[room_id];
      if (entry.source == RoomEntranceSource::kDirect)
        entrance_id = entry.entrance_id;
    }
    if (!entrance_id)
      return absl::InvalidArgumentError(
          "Choose an authored --access-door index for this room without a "
          "direct entrance");
    if (*entrance_id < 0 || *entrance_id > 255)
      return absl::InvalidArgumentError("Invalid entrance ID");
    RoomEntrance e(&rom, *entrance_id);
    RETURN_IF_ERROR(e.load_status());
    if (e.room_ != room_id)
      return absl::InvalidArgumentError(
          "The selected entrance leads to a different room");
    access.start = {(e.x_position_ / 8) % 64, (e.y_position_ / 8) % 64};
    layer = e.ladder_bg_ & 1;
    blockset = e.blockset_;
    access.origin = absl::StrFormat("entrance $%02X", *entrance_id);
  }
  if (origin_plane)
    *origin_plane = layer;
  room.SetGameData(data.get());
  room.LoadRoomGraphics(blockset);
  room.RenderRoomGraphics();
  auto maps = ComputeRoomCollisionMaps(
      rom, MakeRoomCollisionInput(room, ComposeYazeRoomTilemaps(room)));
  room.SetGameData(nullptr);
  auto attributes = LoadRoomTileAttributeTable(rom, room.id(), room.blockset());
  if (std::none_of(attributes.begin(), attributes.end(),
                   [](auto v) { return v != 0; }))
    return absl::FailedPreconditionError(
        "Room has no decoded collision attributes");
  CustomCollisionMap collision;
  if (oracle) {
    ASSIGN_OR_RETURN(collision, LoadCustomCollisionMap(&rom, room_id));
  }
  for (int i = 0; i < 4096; ++i) {
    auto attr = maps.attributes[layer * 4096 + i];
    if (!layer && collision.HasOverride(i))
      attr = collision.tiles[i];
    access.walkable[i] = IsDungeonFootTerrain(attr);
  }
  return access;
}

std::array<bool, 4096> ReachableFurnishingAnchors(
    const FurnishingAccess& access, const std::vector<WallBounds>& solids) {
  auto floor = access.walkable;
  for (auto b : solids)
    for (int y = std::max(0, b.y); y < std::min(64, b.y + b.height); ++y)
      for (int x = std::max(0, b.x); x < std::min(64, b.x + b.width); ++x)
        floor[y * 64 + x] = false;
  auto stand = [&](int x, int y) {
    return x >= 0 && y >= 0 && x < 63 && y < 63 && floor[y * 64 + x] &&
           floor[y * 64 + x + 1] && floor[(y + 1) * 64 + x] &&
           floor[(y + 1) * 64 + x + 1];
  };
  if (!stand(access.start.x, access.start.y))
    return {};
  std::array<bool, 4096> reached{};
  std::deque<WallPoint> queue{access.start};
  reached[access.start.y * 64 + access.start.x] = true;
  while (!queue.empty()) {
    auto p = queue.front();
    queue.pop_front();
    for (auto step :
         std::array<WallPoint, 4>{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}}) {
      int x = p.x + step.x, y = p.y + step.y;
      if (stand(x, y) && !reached[y * 64 + x]) {
        reached[y * 64 + x] = true;
        queue.push_back({x, y});
      }
    }
  }
  return reached;
}
bool CanApproachFurnishings(const FurnishingAccess& access,
                            const std::vector<WallBounds>& solids,
                            const std::vector<WallBounds>& goals) {
  const auto reached = ReachableFurnishingAnchors(access, solids);
  if (goals.empty())
    return std::any_of(reached.begin(), reached.end(),
                       [](bool r) { return r; });
  auto reachable = [&](int x, int y) {
    return x >= 0 && x < 63 && y >= 0 && y < 63 && reached[y * 64 + x];
  };
  for (auto b : goals) {
    bool beside = false;
    for (int x = b.x; x <= b.x + b.width - 2; ++x)
      beside |= reachable(x, b.y - 2) || reachable(x, b.y + b.height);
    for (int y = b.y; y <= b.y + b.height - 2; ++y)
      beside |= reachable(b.x - 2, y) || reachable(b.x + b.width, y);
    if (!beside)
      return false;
  }
  return true;
}

bool PatternIntersects(WallBounds a, WallBounds b) {
  return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height &&
         b.y < a.y + a.height;
}

bool InsideWallFloor(const std::vector<WallPoint>& polygon, WallBounds rect) {
  if (polygon.empty() || rect.width <= 0 || rect.height <= 0 || rect.x < 0 ||
      rect.y < 0 || rect.x + rect.width > 64 || rect.y + rect.height > 64)
    return false;
  for (int y = rect.y; y < rect.y + rect.height; ++y)
    for (int x = rect.x; x < rect.x + rect.width; ++x) {
      bool inside = false;
      for (size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
        const auto a = polygon[i], b = polygon[j];
        if ((a.y > y) != (b.y > y) && a.x > x)
          inside = !inside;
      }
      if (!inside)
        return false;
    }
  return true;
}

std::vector<WallPiece> FillWallFloor(const WallOutline& outline,
                                     const std::vector<WallObstacle>& reserved,
                                     int surface_id) {
  int left = 64, top = 64;
  for (auto p : outline.vertices) {
    left = std::min(left, p.x);
    top = std::min(top, p.y);
  }
  std::array<std::array<bool, 16>, 16> stamps{};
  for (int j = 0; top + 4 * j + 4 <= 64; ++j)
    for (int i = 0; left + 4 * i + 4 <= 64; ++i) {
      WallBounds rect{left + 4 * i, top + 4 * j, 4, 4};
      stamps[j][i] =
          InsideWallFloor(outline.vertices, rect) &&
          std::none_of(reserved.begin(), reserved.end(), [&](const auto& o) {
            return PatternIntersects(rect, o.bounds);
          });
    }
  std::vector<WallPiece> result;
  for (int j = 0; j < 16; ++j)
    for (int i = 0; i < 16; ++i) {
      if (!stamps[j][i])
        continue;
      int w = 1, h = 1;
      while (w < 4 && i + w < 16 && stamps[j][i + w])
        ++w;
      while (h < 4 && j + h < 16 &&
             std::all_of(
                 stamps[j + h].begin() + i, stamps[j + h].begin() + i + w,
                 [](bool v) { return v; }))
        ++h;
      for (int y = j; y < j + h; ++y)
        std::fill_n(stamps[y].begin() + i, w, false);
      result.push_back({surface_id,
                        4 * (w - 1) + h - 1,
                        outline.object_list,
                        {left + 4 * i, top + 4 * j, 4 * w, 4 * h}});
    }
  return result;
}
}  // namespace yaze::zelda3

namespace yaze::zelda3 {
namespace {
using PitObjectKey = std::tuple<int, int, int, int, int>;
PitObjectKey PitKey(const RoomObject& o) {
  return {o.id_, o.x(), o.y(), o.size(), o.GetLayerValue()};
}
bool IsPitMask(const RoomObject& o) {
  return !o.is_expanded_ && (o.id_ == 0xC2 || o.id_ == 0xC3);
}
WallBounds Intersection(WallBounds a, WallBounds b) {
  const int x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y);
  const int x1 = std::min(a.x + a.width, b.x + b.width);
  const int y1 = std::min(a.y + a.height, b.y + b.height);
  return {x0, y0, x1 - x0, y1 - y0};
}
// Overlapping (floor, mask) key pairs with the floor earlier in its list.
absl::StatusOr<std::vector<PitMaskFloorErasure>> MaskFloorPairs(
    const std::vector<RoomObject>& objects) {
  std::vector<PitMaskFloorErasure> pairs;
  std::vector<std::optional<WallBounds>> bounds(objects.size());
  for (size_t i = 0; i < objects.size(); ++i) {
    if (!IsPitMask(objects[i]) && !IsLayoutFloor(objects[i]))
      continue;
    ASSIGN_OR_RETURN(auto described, DescribePatternObject(objects[i], false));
    bounds[i] = described.bounds;
  }
  for (size_t m = 0; m < objects.size(); ++m) {
    if (!IsPitMask(objects[m]))
      continue;
    for (size_t f = 0; f < m; ++f) {
      if (!bounds[f] || IsPitMask(objects[f]) ||
          objects[f].GetLayerValue() != objects[m].GetLayerValue() ||
          !PatternIntersects(*bounds[f], *bounds[m]))
        continue;
      pairs.push_back({static_cast<int>(m), static_cast<int>(f),
                       Intersection(*bounds[f], *bounds[m])});
    }
  }
  return pairs;
}
}  // namespace

absl::StatusOr<std::vector<PitMaskFloorErasure>> FindNewPitMaskFloorErasures(
    const std::vector<RoomObject>& before,
    const std::vector<RoomObject>& after) {
  ASSIGN_OR_RETURN(const auto old_pairs, MaskFloorPairs(before));
  std::map<std::pair<PitObjectKey, PitObjectKey>, int> existing;
  for (const auto& pair : old_pairs)
    ++existing[{PitKey(before[pair.floor_index]),
                PitKey(before[pair.mask_index])}];
  ASSIGN_OR_RETURN(auto pairs, MaskFloorPairs(after));
  std::vector<PitMaskFloorErasure> added;
  for (const auto& pair : pairs) {
    auto it = existing.find(
        {PitKey(after[pair.floor_index]), PitKey(after[pair.mask_index])});
    if (it != existing.end() && it->second > 0) {
      --it->second;
      continue;
    }
    added.push_back(pair);
  }
  return added;
}

absl::StatusOr<std::vector<RoomObject>> BuildPitPlatformObjects(
    const PitPlatformSpec& spec) {
  using Side = PitPlatformSpec::Side;
  if (spec.width < 4 || spec.height < 4 || spec.width % 4 != 0 ||
      spec.height % 4 != 0)
    return absl::InvalidArgumentError(
        "Pit platform width and height must be positive multiples of 4");
  if (spec.list < 0 || spec.list > 2 || spec.floor_id < 0 ||
      spec.floor_id > 0xF7)
    return absl::InvalidArgumentError("Pit platform list or floor id invalid");
  const int left = spec.x - 1, right = spec.x + spec.width;
  const int top = spec.y - 1, bottom = spec.y + spec.height;
  auto closed = [&](Side side) {
    return !spec.open[side];
  };
  // Rims sit one tile outside the floor; only closed sides need that room.
  const int min_x = closed(Side::kWest) ? left : spec.x;
  const int max_x = closed(Side::kEast) ? right : right - 1;
  const int min_y = closed(Side::kNorth) ? top : spec.y;
  const int max_y = closed(Side::kSouth) ? bottom : bottom - 1;
  if (min_x < 0 || min_y < 0 || max_x > 63 || max_y > 63)
    return absl::OutOfRangeError(absl::StrFormat(
        "Pit platform with its rims spans Tile8 (%d,%d)-(%d,%d), outside "
        "0..63",
        min_x, min_y, max_x, max_y));

  std::vector<RoomObject> objects;
  for (int yy = spec.y; yy < bottom; yy += 16) {
    const int h = std::min(16, bottom - yy);
    for (int xx = spec.x; xx < right; xx += 16) {
      const int w = std::min(16, right - xx);
      objects.emplace_back(spec.floor_id, xx, yy,
                           ((w / 4 - 1) << 2) | (h / 4 - 1), spec.list);
    }
  }

  // Inclusive [begin, end] runs of `first..last` minus the side's gaps.
  auto runs =
      [&](Side side, int first,
          int last) -> absl::StatusOr<std::vector<std::pair<int, int>>> {
    std::vector<bool> rim(64, false);
    for (int t = first; t <= last; ++t)
      rim[t] = true;
    for (const auto& [begin, end] : spec.gaps[side]) {
      if (begin > end || begin < first || end > last)
        return absl::InvalidArgumentError(absl::StrFormat(
            "Pit platform gap %d-%d is outside its side's rim %d-%d", begin,
            end, first, last));
      for (int t = begin; t <= end; ++t)
        rim[t] = false;
    }
    std::vector<std::pair<int, int>> out;
    for (int t = first; t <= last;) {
      if (!rim[t]) {
        ++t;
        continue;
      }
      int end = t;
      while (end + 1 <= last && rim[end + 1])
        ++end;
      out.push_back({t, end});
      t = end + 1;
    }
    return out;
  };
  auto horizontal = [&](Side side, int id, int row) -> absl::Status {
    if (!closed(side))
      return absl::OkStatus();
    ASSIGN_OR_RETURN(const auto spans,
                     runs(side, closed(Side::kWest) ? left : spec.x,
                          closed(Side::kEast) ? right : right - 1));
    for (auto [begin, end] : spans) {
      int remaining = end - begin + 1;
      if (remaining < 3)
        return absl::InvalidArgumentError(absl::StrFormat(
            "Pit platform rim run %d-%d at row %d is shorter than the "
            "3-tile minimum of $%03X",
            begin, end, row, id));
      while (remaining > 0) {
        // Keep every piece in 3..18 tiles: never leave a 1-2 tile tail.
        int n = std::min(18, remaining);
        if (remaining - n > 0 && remaining - n < 3)
          n = remaining - 3;
        objects.emplace_back(id, begin, row, n - 3, spec.list);
        begin += n;
        remaining -= n;
      }
    }
    return absl::OkStatus();
  };
  auto vertical = [&](Side side, int id, int column) -> absl::Status {
    if (!closed(side))
      return absl::OkStatus();
    ASSIGN_OR_RETURN(const auto spans, runs(side, spec.y, bottom - 1));
    for (auto [begin, end] : spans) {
      for (int at = begin; at <= end; at += 16) {
        const int n = std::min(16, end - at + 1);
        objects.emplace_back(id, column, at, n - 1, spec.list);
      }
    }
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(horizontal(Side::kNorth, 0x029, top));
  RETURN_IF_ERROR(horizontal(Side::kSouth, 0x02A, bottom));
  RETURN_IF_ERROR(vertical(Side::kWest, 0x06B, left));
  RETURN_IF_ERROR(vertical(Side::kEast, 0x06A, right));
  return objects;
}
}  // namespace yaze::zelda3
