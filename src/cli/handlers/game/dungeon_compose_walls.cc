#include "cli/handlers/game/dungeon_compose_walls.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <iostream>
#include <map>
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
#include "zelda3/dungeon/room_pattern.h"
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

bool PlainFloor(int id) {
  return id == 0xC4 || id == 0xC5 || id == 0xC7 || id == 0xDB;
}

bool ThemeObject(std::string_view theme, const std::string& role) {
  if (role == "carpet" || role == "carpet-trim")
    return true;
  return theme != "rug" && (role == "furniture" || role == "ornament" ||
                            (theme == "furnishings" && role == "oracle-prop"));
}

// Preserve the donor's anchor spacing, intentional overlaps and draw order.
// Search for a translation only; rotating furniture changes native semantics.
absl::StatusOr<std::vector<zelda3::WallPiece>> FitDressing(
    Rom* rom, int donor_id, const std::string& theme, WallBounds sample,
    std::optional<zelda3::WallPoint> at, const zelda3::WallOutline& outline,
    const std::vector<WallObstacle>& reserved, bool oracle,
    const std::optional<zelda3::FurnishingAccess>& access,
    const std::vector<WallBounds>& new_walls) {
  ASSIGN_OR_RETURN(auto stream,
                   zelda3::ReadDungeonObjectStream(*rom, donor_id));
  auto room = zelda3::LoadRoomFromRomWithObjectStream(rom, donor_id,
                                                      stream.encoded_stream);
  std::vector<zelda3::WallPiece> props;
  std::vector<WallBounds> footprints;
  std::vector<bool> solid;
  bool bed = false, carpet = false;
  for (const auto& o : room.GetTileObjects()) {
    if (!zelda3::UsesRoomObjectStream(o))
      continue;
    auto description = zelda3::DescribePatternObject(o, oracle);
    if (!description.ok()) {
      if (zelda3::PatternIntersects({o.x(), o.y(), 1, 1}, sample))
        return description.status();
      continue;
    }
    const auto& d = *description;
    if (!zelda3::PatternIntersects(d.bounds, sample))
      continue;
    if (!ThemeObject(theme, d.role))
      continue;
    auto b = d.bounds;
    if (b.x < sample.x || b.y < sample.y ||
        b.x + b.width > sample.x + sample.width ||
        b.y + b.height > sample.y + sample.height)
      return absl::InvalidArgumentError(absl::StrFormat(
          "Donor crop cuts %s at (%d,%d)", d.name, o.x(), o.y()));
    props.push_back({o.id_,
                     o.size(),
                     o.GetLayerValue(),
                     {o.x() - sample.x, o.y() - sample.y, b.width, b.height}});
    b.x -= sample.x;
    b.y -= sample.y;
    footprints.push_back(b);
    solid.push_back(d.role == "furniture" || d.role == "oracle-prop");
    bed |= o.id_ == 0x128;
    carpet |= d.role == "carpet";
  }
  if (props.empty())
    return absl::InvalidArgumentError(
        "Donor crop contains no matching furnishings");
  if ((theme == "bedroom" && !bed) || (theme == "rug" && !carpet))
    return absl::InvalidArgumentError(
        "Donor crop lacks the bed or carpet required by its theme");
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x) {
      if (at && (x != at->x || y != at->y))
        continue;
      if (std::any_of(props.begin(), props.end(), [&](const auto& prop) {
            const int px = x + prop.bounds.x, py = y + prop.bounds.y;
            return px < 0 || px >= 64 || py < 0 || py >= 64;
          }))
        continue;
      bool fits = true;
      for (auto b : footprints) {
        b.x += x;
        b.y += y;
        if (!zelda3::InsideWallFloor(outline.vertices, b)) {
          fits = false;
          break;
        }
        for (const auto& obstacle : reserved)
          if (zelda3::PatternIntersects(b, obstacle.bounds)) {
            if (at)
              return absl::InvalidArgumentError(absl::StrFormat(
                  "Dressing at (%d,%d) obstructs %s", x, y, obstacle.label));
            fits = false;
            break;
          }
        if (!fits)
          break;
      }
      if (!fits)
        continue;
      std::vector<WallBounds> blockers = new_walls, goals;
      for (size_t i = 0; i < footprints.size(); ++i) {
        auto b = footprints[i];
        b.x += x;
        b.y += y;
        if (solid[i])
          blockers.push_back(b);
        if (solid[i] || props[i].id == 0xB2 || props[i].id == 0x33 ||
            props[i].id == 0x70)
          goals.push_back(b);
      }
      if (goals.empty())
        goals.push_back({x + footprints.front().x, y + footprints.front().y,
                         footprints.front().width, footprints.front().height});
      if (access && !zelda3::CanApproachFurnishings(*access, blockers, goals)) {
        if (at)
          return absl::FailedPreconditionError(absl::StrFormat(
              "No same-plane 2x2 walking approach from %s at (%d,%d) to all "
              "furnishings at (%d,%d); inspect the fixed layout and door "
              "alignment",
              access->origin, access->start.x, access->start.y, x, y));
        continue;
      }
      if (access)
        std::clog << absl::StrFormat(
            "Dressing fits at (%d,%d); %s (%d,%d) reaches %d furnishing "
            "approaches on foot in the layout model.\n",
            x, y, access->origin, access->start.x, access->start.y,
            goals.size());
      for (auto& p : props) {
        p.bounds.x += x;
        p.bounds.y += y;
      }
      return props;
    }
  return absl::InvalidArgumentError(
      "No placement satisfies the donor footprint, reserved floor and "
      "requested access");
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
      {"--scenery", "Compose an explicitly decorative, non-interactive display",
       ""},
      {"--access-entrance",
       "Direct entrance ID (hex) for a furnishing approach", ""},
      {"--access-door",
       "Existing normal door index (decimal) for a room entered from a "
       "neighbor",
       ""},
      {"--use-layout",
       "Borrow aligned segments of the fixed room layout when drawing walls",
       ""},
      {"--oracle-rails",
       "Use Oracle track stamps, resizable runs and custom collision as "
       "clearance",
       ""},
      {"--rail-margin",
       "Additional Tile8 clearance around Oracle rails (default 0)", ""},
      {"--strip-door-surrounds",
       "Plan removal of short manual jambs flanking stored doors. Review "
       "the hash-bound plan before applying. Use alone.",
       ""},
      {"--interior-only",
       "Furnish the supplied floor boundary inside existing walls", ""},
      {"--surface",
       "Fill the outline with floor1, floor2, floor3, floor4, ceiling, "
       "pit-mask, layer-mask, water-floor or swim-mask",
       ""},
      {"--floor-fill", "Fill available interior with native floor-one patches",
       ""},
      {"--dress", "Use a measured bedroom or rug arrangement from a donor", ""},
      {"--donor", "Donor room ID in the same ROM (hex)", ""},
      {"--sample", "Donor crop x,y,width,height in Tile8", ""},
      {"--at",
       "Translate the donor crop origin here; default first fitting position",
       ""},
      {"--bg",
       "Target the BG1 primary or BG2 overlay list; native dual-background "
       "pieces retain their routing",
       ""},
      {"--room", "Target room in hex", ""},
      {"--outline", "Floor-edge vertices, x,y separated by semicolons", ""},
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
  RETURN_IF_ERROR(parser.RequireArgs({"room"}));
  for (const char* key :
       {"bg", "family", "list", "stairs", "protect", "replace", "dress",
        "sample", "at", "donor", "rail-margin", "surface", "access-entrance",
        "access-door"}) {
    if (parser.HasFlag(key) && !parser.GetString(key))
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s requires a value", key));
  }
  const bool has_outline = parser.GetString("outline").has_value();
  const bool strip = parser.HasFlag("strip-door-surrounds");
  if (parser.HasExplicitValue("strip-door-surrounds") ||
      (strip && (has_outline || parser.GetString("replace") ||
                 parser.GetString("protect") || parser.GetString("stairs") ||
                 parser.GetString("door-cuts") || parser.GetString("list") ||
                 parser.GetString("family") || parser.GetString("bg") ||
                 parser.GetString("surface") || parser.GetString("dress") ||
                 parser.HasFlag("floor-fill") || parser.HasFlag("use-layout") ||
                 parser.HasFlag("oracle-rails") || parser.HasFlag("open")))) {
    return absl::InvalidArgumentError("Use --strip-door-surrounds alone");
  }
  if (!strip && !has_outline)
    return absl::InvalidArgumentError(
        "Provide --outline or --strip-door-surrounds");
  if (parser.HasExplicitValue("oracle-rails") ||
      parser.HasExplicitValue("use-layout") ||
      parser.HasExplicitValue("floor-fill") ||
      parser.HasExplicitValue("interior-only"))
    return absl::InvalidArgumentError("Boolean switches take no value");
  const bool fill =
      parser.HasFlag("floor-fill") || parser.GetString("surface").has_value();
  if (parser.HasFlag("floor-fill") && parser.GetString("surface"))
    return absl::InvalidArgumentError(
        "Choose either --floor-fill or --surface");
  if (parser.HasFlag("scenery") &&
      (!parser.GetString("dress") || parser.HasExplicitValue("scenery") ||
       parser.GetString("access-entrance") || parser.GetString("access-door")))
    return absl::InvalidArgumentError(
        "Use --scenery only for a decorative --dress arrangement without an "
        "entry point");
  if (parser.GetString("access-entrance") && parser.GetString("access-door"))
    return absl::InvalidArgumentError(
        "Choose one entry for the furnishing approach");
  if (!parser.GetString("dress") &&
      (parser.GetString("access-entrance") || parser.GetString("access-door")))
    return absl::InvalidArgumentError("Entry selection applies to --dress");
  if (auto material = parser.GetString("surface");
      material && parser.GetString("dress") && !material->starts_with("floor"))
    return absl::InvalidArgumentError(
        "Place furnishings on a dry floor surface");
  const bool dress = parser.GetString("dress").has_value();
  if (dress != parser.GetString("donor").has_value() ||
      dress != parser.GetString("sample").has_value() ||
      (!dress && parser.GetString("at")))
    return absl::InvalidArgumentError(
        "Use --dress, --donor and --sample together; --at is optional");
  if (parser.HasFlag("interior-only") &&
      ((!dress && !fill) || parser.GetString("replace") ||
       parser.GetString("stairs")))
    return absl::InvalidArgumentError(
        "--interior-only needs a floor fill or dressing and preserves existing "
        "walls and stairs");
  if ((dress || fill) && parser.HasFlag("open"))
    return absl::InvalidArgumentError(
        "A closed floor outline is required for the interior");
  if (parser.GetString("rail-margin") && !parser.HasFlag("oracle-rails"))
    return absl::InvalidArgumentError("--rail-margin requires --oracle-rails");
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

  const auto vertices = parser.GetString("outline").value_or("");
  for (auto vertex : absl::StrSplit(vertices, ';', absl::SkipEmpty())) {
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
  if (!room.object_load_status().ok())
    return room.object_load_status();
  std::set<int> replace;
  if (parser.HasFlag("strip-door-surrounds")) {
    for (size_t i = 0; i < objects.size(); ++i) {
      const auto& o = objects[i];
      if (o.is_expanded_ || !zelda3::UsesRoomObjectStream(o))
        continue;
      for (const auto& door : room.GetDoors()) {
        if (zelda3::DoorPositionManager::IsManualSurround(
                door.position, door.direction, door.type, o.id_, o.x(), o.y(),
                o.size())) {
          replace.insert(static_cast<int>(i));
          break;
        }
      }
    }
    if (replace.empty())
      return absl::NotFoundError("No short manual door surrounds in this room");
  }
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
  const bool oracle = parser.HasFlag("oracle-rails");
  const bool interior = parser.HasFlag("floor-fill") ||
                        parser.GetString("surface").has_value() ||
                        parser.GetString("dress").has_value();
  ASSIGN_OR_RETURN(int margin,
                   Number(parser.GetString("rail-margin").value_or("0"), 63));
  auto rail = [&](WallBounds b, std::string label) {
    obstacles.push_back({{b.x - margin, b.y - margin, b.width + 2 * margin,
                          b.height + 2 * margin},
                         std::move(label)});
  };
  if (oracle) {
    ASSIGN_OR_RETURN(auto collision, zelda3::CollisionRailBounds(rom, room_id));
    for (const auto& row : collision)
      rail(row.bounds, row.label);
  }
  std::vector<WallObstacle> decor_obstacles;
  auto collect = [&](const zelda3::RoomObject& o,
                     const std::string& label) -> absl::Status {
    if (oracle && zelda3::IsMinecartTrackVisualObject(o.id_, o.size())) {
      ASSIGN_OR_RETURN(auto d, zelda3::DescribePatternObject(o, true));
      rail(d.bounds, "cart rail " + label);
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(auto bounds, Fixture(o));
    if (bounds)
      obstacles.push_back({*bounds, label});
    if (oracle && (o.id_ == 0x34 || o.id_ == 0x71 || o.id_ == 0x8D ||
                   o.id_ == 0x8E || o.id_ == 0xB3 || o.id_ == 0xB4)) {
      ASSIGN_OR_RETURN(auto trim, zelda3::DescribePatternObject(o, true));
      obstacles.push_back({trim.bounds, "carpet trim " + label});
      return absl::OkStatus();
    }
    if (interior && !PlainFloor(o.id_) && !bounds) {
      ASSIGN_OR_RETURN(auto d, zelda3::DescribePatternObject(o, oracle));
      decor_obstacles.push_back({d.bounds, label});
    }
    return absl::OkStatus();
  };
  for (size_t i = 0; i < objects.size(); ++i)
    if (!replace.contains(i))
      RETURN_IF_ERROR(collect(
          objects[i],
          absl::StrFormat("room object $%03X, index %d", objects[i].id_, i)));
  zelda3::RoomLayout structural(rom);
  RETURN_IF_ERROR(structural.LoadLayout(room.layout_id()));
  const bool borrow = parser.HasFlag("use-layout");
  std::vector<zelda3::WallPiece> fixed;
  for (const auto& o : structural.GetObjects()) {
    if (borrow && WallOrStair(o.id_) && o.id_ != 0x132 && o.id_ != 0xF9C) {
      ASSIGN_OR_RETURN(auto b, Fixture(o));
      if (!b)
        return absl::InternalError("Missing fixed wall geometry");
      fixed.push_back({o.id_, o.size(), o.GetLayerValue(), *b});
      decor_obstacles.push_back({*b, "fixed layout wall"});
      continue;
    }
    RETURN_IF_ERROR(
        collect(o, absl::StrFormat("fixed layout object $%03X", o.id_)));
  }
  std::vector<WallObstacle> door_bounds;
  for (const auto& door : room.GetDoors()) {
    auto [x, y, w, h] = door.GetEditorBounds();
    WallBounds b{x / 8, y / 8, w / 8, h / 8};
    (borrow ? door_bounds : obstacles).push_back({b, "door opening"});
    switch (door.direction) {
      case zelda3::DoorDirection::North:
        b.height += 2;
        break;
      case zelda3::DoorDirection::South:
        b.y -= 2;
        b.height += 2;
        break;
      case zelda3::DoorDirection::West:
        b.width += 2;
        break;
      case zelda3::DoorDirection::East:
        b.x -= 2;
        b.width += 2;
        break;
    }
    decor_obstacles.push_back({b, "door approach"});
  }
  room.LoadSprites(false);
  for (const auto& sprite : room.GetSprites())
    obstacles.push_back(
        {{2 * sprite.x(), 2 * sprite.y(), 2, 2},
         absl::StrFormat("sprite $%02X spawn at (%d,%d)", sprite.id(),
                         2 * sprite.x(), 2 * sprite.y())});

  bool interior_only = parser.HasFlag("interior-only");
  std::vector<zelda3::WallPiece> pieces;
  if (parser.HasFlag("strip-door-surrounds")) {
    // Removal only. No new wall pieces.
  } else if (interior_only) {
    RETURN_IF_ERROR(zelda3::ValidateFloorOutline(outline));
  } else {
    ASSIGN_OR_RETURN(pieces, zelda3::ComposeDungeonWalls(outline, obstacles));
    if (borrow) {
      std::vector<zelda3::WallPiece> fresh;
      for (const auto& p : pieces) {
        int covered = 0;
        const auto b = p.bounds;
        for (int y = b.y; y < b.y + b.height; ++y)
          for (int x = b.x; x < b.x + b.width; ++x) {
            bool same = false;
            for (const auto& f : fixed)
              if (zelda3::PatternIntersects({x, y, 1, 1}, f.bounds)) {
                if (f.object_list != p.object_list)
                  continue;
                if (f.id != p.id)
                  return absl::InvalidArgumentError(absl::StrFormat(
                      "Tile8 (%d,%d): incompatible fixed layout wall; align "
                      "the wall face and list",
                      x, y));
                same = true;
              }
            covered += same;
          }
        if (covered == b.width * b.height)
          continue;
        if (covered)
          return absl::InvalidArgumentError(
              "Partial fixed wall overlap; align the outline to the complete "
              "layout face");
        for (const auto& door : door_bounds)
          if (zelda3::PatternIntersects(b, door.bounds))
            return absl::InvalidArgumentError(
                "New wall crosses an authored doorway");
        fresh.push_back(p);
      }
      pieces = std::move(fresh);
    }
  }
  std::vector<zelda3::WallPiece> floor, dressing;
  if (interior) {
    ASSIGN_OR_RETURN(auto shape,
                     zelda3::ReadFixedLayoutShape(*rom, room.layout_id()));
    decor_obstacles.insert(decor_obstacles.end(), obstacles.begin(),
                           obstacles.end());
    for (const auto& piece : pieces)
      decor_obstacles.push_back({piece.bounds, "generated wall"});
    for (const auto& stair : outline.stairs)
      decor_obstacles.push_back({{stair.anchor.x, stair.anchor.y - 2, 4, 8},
                                 "stair and standing aprons"});
    auto floor_obstacles = decor_obstacles;
    for (const auto& piece : shape.structure)
      floor_obstacles.push_back({piece.bounds, "fixed layout structure"});
    if (parser.HasFlag("floor-fill") || parser.GetString("surface")) {
      static const std::map<std::string, int> patches = {
          {"floor1", 0xC4},     {"floor2", 0xDB},      {"floor3", 0xC5},
          {"floor4", 0xC7},     {"ceiling", 0xC0},     {"pit-mask", 0xC2},
          {"layer-mask", 0xC6}, {"water-floor", 0xC8}, {"swim-mask", 0xD9}};
      const auto surface = parser.GetString("surface").value_or("floor1");
      auto selected = patches.find(surface);
      if (selected == patches.end())
        return absl::InvalidArgumentError("Unknown surface: " + surface);
      const zelda3::RoomObject stamp(selected->second, 0, 0, 0);
      const auto& reserved =
          zelda3::IsLayoutFloor(stamp) ? floor_obstacles : decor_obstacles;
      floor = zelda3::FillWallFloor(outline, reserved, selected->second);
      if (floor.empty())
        return absl::InvalidArgumentError(
            "No unobstructed 4x4 native floor stamp fits inside the outline");
    }
    if (auto theme = parser.GetString("dress")) {
      if (*theme != "bedroom" && *theme != "rug" && *theme != "furnishings")
        return absl::InvalidArgumentError(
            "Choose --dress=bedroom, furnishings or rug");
      int donor;
      if (!util::ParseHexString(*parser.GetString("donor"), &donor) ||
          !layout.contains_room(donor))
        return absl::InvalidArgumentError("Donor room outside ROM capacity");
      ASSIGN_OR_RETURN(auto b, Tuple<4>(*parser.GetString("sample")));
      if (!b[2] || !b[3] || b[0] + b[2] > 64 || b[1] + b[3] > 64)
        return absl::InvalidArgumentError("Donor crop must fit the room");
      std::optional<zelda3::WallPoint> at;
      if (auto loc = parser.GetString("at")) {
        ASSIGN_OR_RETURN(auto a, Tuple<2>(*loc));
        at = zelda3::WallPoint{a[0], a[1]};
      }
      std::optional<int> entrance, door;
      if (auto value = parser.GetString("access-entrance")) {
        int n;
        if (!util::ParseHexString(*value, &n))
          return absl::InvalidArgumentError("Invalid entrance ID");
        entrance = n;
      }
      if (auto value = parser.GetString("access-door")) {
        ASSIGN_OR_RETURN(auto n, Number(*value, 255));
        door = n;
      }
      std::optional<zelda3::FurnishingAccess> access;
      if (!parser.HasFlag("scenery")) {
        ASSIGN_OR_RETURN(
            access, zelda3::ReadFurnishingAccess(*rom, room, room_id, entrance,
                                                 door, oracle));
      }
      std::vector<WallBounds> new_walls;
      for (const auto& p : pieces)
        new_walls.push_back(p.bounds);
      ASSIGN_OR_RETURN(
          dressing,
          FitDressing(rom, donor, *theme, {b[0], b[1], b[2], b[3]}, at, outline,
                      floor_obstacles, oracle, access, new_walls));
      for (const auto& prop : dressing)
        if (!floor.empty() && prop.object_list < outline.object_list)
          return absl::InvalidArgumentError(
              "The floor list would paint over earlier donor furnishings; "
              "choose an earlier floor list");
    }
  }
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
  // Interior pieces occupy disjoint cells from the walls. Append floor first
  // so native stream order preserves the carpet surface and its trim.
  for (const auto* layer : {&floor, &dressing})
    for (const auto& p : *layer)
      edits.push_back({{"op", "append"},
                       {"object", Object(p.id, p.bounds.x, p.bounds.y, p.size,
                                         p.object_list)}});
  if (edits.empty())
    return absl::AlreadyExistsError(
        "The fixed layout already supplies the requested wall geometry");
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
