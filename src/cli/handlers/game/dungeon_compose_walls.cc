#include "cli/handlers/game/dungeon_compose_walls.h"

#include <array>
#include <charconv>
#include <optional>
#include <set>
#include <string_view>

#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/util/hex_util.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/geometry/object_geometry.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/wall_composer.h"

namespace yaze::cli::handlers {
namespace {
using Json = nlohmann::json;
using zelda3::WallBounds;
using zelda3::WallObstacle;

absl::StatusOr<int> Number(std::string_view token, int max) {
  int value = -1;
  auto [end, error] =
      std::from_chars(token.data(), token.data() + token.size(), value);
  if (error != std::errc() || end != token.data() + token.size() || value < 0 ||
      value > max)
    return absl::InvalidArgumentError(absl::StrFormat(
        "Expected a decimal integer 0..%d, got '%s'", max, token));
  return value;
}

template <size_t N>
absl::StatusOr<std::array<int, N>> Tuple(std::string_view record) {
  std::vector<std::string> fields = absl::StrSplit(record, ',');
  if (fields.size() != N)
    return absl::InvalidArgumentError(absl::StrFormat(
        "Expected %d comma-separated values in '%s'", N, record));
  std::array<int, N> result;
  for (size_t i = 0; i < N; ++i) {
    ASSIGN_OR_RETURN(result[i], Number(fields[i], 64));
  }
  return result;
}

bool WallOrStair(int id) {
  return (id >= 1 && id <= 4) || (id >= 0x61 && id <= 0x64) ||
         (id >= 0x100 && id <= 0x10F) || id == 0x132 || id == 0xF9C;
}

// These are placement constraints. Keep floor paint out of this list so a
// designer can actually place walls on the room's authored floor.
absl::StatusOr<std::optional<WallBounds>> Fixture(const zelda3::RoomObject& o) {
  const int id = o.id_, size = o.size();
  if (!zelda3::UsesRoomObjectStream(o) || id == 0x31 ||
      zelda3::IsMinecartTJunctionObject(id, size) || id == 0xFB0)
    return WallBounds{o.x(), o.y(), 2, 2};
  if (!WallOrStair(id) && !(id >= 0x130 && id <= 0x139) &&
      !(id >= 0xF98 && id <= 0xFA1) && !zelda3::IsStatefulChestObjectId(id) &&
      id != 0xC2 && id != 0xC3 && id != 0xFAF && id != 0x095 && id != 0x0BC)
    return std::nullopt;
  ASSIGN_OR_RETURN(auto bounds,
                   zelda3::ObjectGeometry::Get().MeasureByObjectId(o));
  return WallBounds{o.x() + bounds.min_x_tiles, o.y() + bounds.min_y_tiles,
                    bounds.width_tiles, bounds.height_tiles};
}

Json Object(int id, int x, int y, int size, int list) {
  return {{"id", id}, {"x", x}, {"y", y}, {"size", size}, {"list", list}};
}

}  // namespace

resources::CommandHandler::Descriptor DungeonComposeWalls::Describe() const {
  Descriptor d;
  d.display_name = "Compose dungeon walls";
  d.summary =
      "Draw a native upper or lower wall outline and stair cuts as a ROM-bound "
      "editable object plan. Coordinates are 8px tiles. Writes JSON to stdout.";
  d.entries = {
      {"--bg",
       "Target the BG1 primary or BG2 overlay list; native dual-background "
       "pieces retain their routing",
       ""},
      {"--room", "Target room in hex", ""},
      {"--outline",
       "Clockwise floor-edge vertices, x,y separated by semicolons", ""},
      {"--open", "Leave the ends open; floor lies to the right of travel", ""},
      {"--family", "Native upper or lower wall family (default lower)", ""},
      {"--list",
       "Stored draw list, 0..2 (default 0); lower faces may write both "
       "backgrounds",
       ""},
      {"--stairs",
       "Semicolon-separated north,x,y or south,x,y cuts at object top-left "
       "anchors",
       ""},
      {"--protect",
       "Keep rectangles clear of walls and stair landings, x,y,width,height in "
       "tiles",
       ""},
      {"--replace",
       "Remove these original wall/stair stream indices while building the "
       "outline",
       ""}};
  return d;
}

absl::Status DungeonComposeWalls::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"room", "outline"}));
  for (const char* key :
       {"bg", "family", "list", "stairs", "protect", "replace"}) {
    if (parser.HasFlag(key) && !parser.GetString(key))
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s requires a value", key));
  }
  if (parser.GetString("bg") && parser.GetString("list"))
    return absl::InvalidArgumentError("Choose either --bg or --list");
  if (parser.HasFlag("write") || parser.HasExplicitValue("open"))
    return absl::InvalidArgumentError(
        "Use --open without a value. Apply the emitted plan with "
        "dungeon-apply-object-plan.");
  return absl::OkStatus();
}

absl::Status DungeonComposeWalls::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError("ROM not loaded");
  ASSIGN_OR_RETURN(auto layout,
                   zelda3::ResolveDungeonRoomLayout(rom->vector()));
  int room_id;
  if (!util::ParseHexString(*parser.GetString("room"), &room_id) ||
      room_id < 0 || room_id >= layout.room_count)
    return absl::InvalidArgumentError(
        "Room outside the ROM's declared capacity");

  zelda3::WallOutline outline;
  const std::string family = parser.GetString("family").value_or("lower");
  if (family != "lower" && family != "upper")
    return absl::InvalidArgumentError("Expected --family=upper or lower");
  outline.lower = family == "lower";
  outline.closed = !parser.HasFlag("open");
  ASSIGN_OR_RETURN(outline.object_list,
                   Number(parser.GetString("list").value_or("0"), 2));
  if (const auto bg = parser.GetString("bg")) {
    if (*bg != "bg1" && *bg != "bg2")
      return absl::InvalidArgumentError("--bg must be bg1 or bg2");
    outline.object_list = (*bg == "bg2") ? 1 : 0;
  }

  const auto vertices = *parser.GetString("outline");
  for (auto vertex : absl::StrSplit(vertices, ';')) {
    ASSIGN_OR_RETURN(auto p, Tuple<2>(vertex));
    outline.vertices.push_back({p[0], p[1]});
  }
  if (outline.closed && outline.vertices.size() > 1 &&
      outline.vertices.front() == outline.vertices.back())
    outline.vertices.pop_back();
  if (auto stairs = parser.GetString("stairs")) {
    for (auto record : absl::StrSplit(*stairs, ';')) {
      auto split = record.find(',');
      auto facing = record.substr(0, split);
      if (split == record.npos || (facing != "north" && facing != "south"))
        return absl::InvalidArgumentError(
            "Stair must be north,x,y or south,x,y");
      ASSIGN_OR_RETURN(auto p, Tuple<2>(record.substr(split + 1)));
      outline.stairs.push_back({{p[0], p[1]}, facing == "north"});
    }
  }
  std::vector<WallObstacle> obstacles;
  if (auto protect = parser.GetString("protect")) {
    for (auto rect : absl::StrSplit(*protect, ';')) {
      ASSIGN_OR_RETURN(auto b, Tuple<4>(rect));
      if (!b[2] || !b[3] || b[0] + b[2] > 64 || b[1] + b[3] > 64)
        return absl::InvalidArgumentError(
            "Protected rectangle must fit the room and have positive area");
      obstacles.push_back({{b[0], b[1], b[2], b[3]}, "protected rectangle"});
    }
  }

  ASSIGN_OR_RETURN(auto stream, zelda3::ReadDungeonObjectStream(*rom, room_id));
  auto room = zelda3::LoadRoomFromRomWithObjectStream(rom, room_id,
                                                      stream.encoded_stream);
  const auto& objects = room.GetTileObjects();
  std::set<int> replace;
  if (auto indices = parser.GetString("replace")) {
    for (auto field : absl::StrSplit(*indices, ',')) {
      ASSIGN_OR_RETURN(int i,
                       Number(field, static_cast<int>(objects.size()) - 1));
      const auto& o = objects[i];
      if (!zelda3::UsesRoomObjectStream(o) || !WallOrStair(o.id_) ||
          !replace.insert(i).second)
        return absl::InvalidArgumentError(absl::StrFormat(
            "Index %d must name a distinct native wall or supported stair", i));
    }
  }
  for (size_t i = 0; i < objects.size(); ++i) {
    if (!replace.contains(i)) {
      ASSIGN_OR_RETURN(auto bounds, Fixture(objects[i]));
      if (bounds)
        obstacles.push_back(
            {*bounds, absl::StrFormat("room object $%03X, stream index %d",
                                      objects[i].id_, i)});
    }
  }
  zelda3::RoomLayout structural(rom);
  RETURN_IF_ERROR(structural.LoadLayout(room.layout_id()));
  for (const auto& o : structural.GetObjects()) {
    ASSIGN_OR_RETURN(auto bounds, Fixture(o));
    if (bounds)
      obstacles.push_back(
          {*bounds, absl::StrFormat("fixed layout object $%03X", o.id_)});
  }
  for (const auto& door : room.GetDoors()) {
    auto [x, y, w, h] = door.GetEditorBounds();
    obstacles.push_back({{x / 8, y / 8, w / 8, h / 8}, "door opening"});
  }
  room.LoadSprites(false);
  for (const auto& sprite : room.GetSprites())
    obstacles.push_back(
        {{2 * sprite.x(), 2 * sprite.y(), 2, 2},
         absl::StrFormat("sprite $%02X spawn at (%d,%d)", sprite.id(),
                         2 * sprite.x(), 2 * sprite.y())});

  ASSIGN_OR_RETURN(auto pieces,
                   zelda3::ComposeDungeonWalls(outline, obstacles));
  // Reuse selected slots in their original lists, so an unselected fixture
  // after the wall keeps drawing after it when the piece counts match.
  std::array<std::vector<int>, 3> slots;
  std::array<size_t, 3> used{};
  for (int i : replace)
    slots[objects[i].GetLayerValue()].push_back(i);
  auto original = [&](int i) {
    const auto& o = objects[i];
    return Object(o.id_, o.x(), o.y(), o.size(), o.GetLayerValue());
  };
  Json edits = Json::array();
  for (const auto& p : pieces) {
    Json next = Object(p.id, p.bounds.x, p.bounds.y, p.size, p.object_list);
    auto& cursor = used[p.object_list];
    const auto& list = slots[p.object_list];
    if (cursor == list.size()) {
      edits.push_back({{"op", "append"}, {"object", next}});
    } else {
      const int index = list[cursor++];
      edits.push_back({{"op", "replace"},
                       {"index", index},
                       {"before", original(index)},
                       {"object", next}});
    }
  }
  for (size_t list = 0; list < slots.size(); ++list) {
    for (size_t j = used[list]; j < slots[list].size(); ++j) {
      const int index = slots[list][j];
      edits.push_back(
          {{"op", "remove"}, {"index", index}, {"before", original(index)}});
    }
  }
  auto hash = [](const std::vector<uint8_t>& bytes) {
    return core::ComputeSourceArtifactSha256(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
  };
  formatter.AddField("version", 1);
  formatter.AddField("room", room_id);
  formatter.AddField("rom_sha256", hash(rom->vector()));
  formatter.AddField("object_stream_sha256", hash(stream.encoded_stream));
  formatter.AddRawJsonField("edits", edits.dump());
  return absl::OkStatus();
}
}  // namespace yaze::cli::handlers
