#include "cli/handlers/game/minecart_commands.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/util/hex_util.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_path_audit.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/minecart_audit.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/dungeon/track_collision_generator.h"

namespace yaze {
namespace cli {
namespace handlers {

using util::ParseHexString;

namespace {

constexpr int kCollisionWidth = 64;
constexpr int kCollisionHeight = 64;

absl::StatusOr<int> ParseOptionalHexArg(const resources::ArgumentParser& parser,
                                        const std::string& name,
                                        int default_value) {
  auto s = parser.GetString(name);
  if (!s.has_value()) {
    return default_value;
  }
  int v = 0;
  if (!ParseHexString(s.value(), &v)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid %s format. Must be hex (e.g., 0x31).", name));
  }
  return v;
}

absl::StatusOr<std::set<int>> ParseOptionalHexSet(
    const resources::ArgumentParser& parser, const std::string& name) {
  std::set<int> result;
  auto opt = parser.GetString(name);
  if (!opt.has_value()) {
    return result;
  }
  for (absl::string_view token :
       absl::StrSplit(opt.value(), ',', absl::SkipEmpty())) {
    std::string t = std::string(absl::StripAsciiWhitespace(token));
    int v = 0;
    if (!ParseHexString(t, &v)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid hex room in --%s: %s", name, t));
    }
    result.insert(v);
  }
  return result;
}

absl::StatusOr<std::vector<int>> ParseRooms(
    const Rom* rom, const resources::ArgumentParser& parser) {
  std::vector<int> rooms;

  if (parser.HasFlag("all")) {
    const int room_count = (rom != nullptr && rom->is_loaded())
                               ? zelda3::ResolveRoomCount(rom->vector())
                               : zelda3::kDungeonRoomCount;
    rooms.reserve(static_cast<size_t>(room_count));
    for (int i = 0; i < room_count; ++i) {
      rooms.push_back(i);
    }
    return rooms;
  }

  auto room_opt = parser.GetString("room");
  if (room_opt.has_value()) {
    int room = 0;
    if (!ParseHexString(room_opt.value(), &room)) {
      return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
    }
    rooms.push_back(room);
    return rooms;
  }

  auto rooms_opt = parser.GetString("rooms");
  if (!rooms_opt.has_value()) {
    return absl::InvalidArgumentError(
        "Missing required args. Use --room, --rooms, or --all.");
  }

  for (absl::string_view token :
       absl::StrSplit(rooms_opt.value(), ',', absl::SkipEmpty())) {
    std::string t = std::string(absl::StripAsciiWhitespace(token));
    int room = 0;
    if (!ParseHexString(t, &room)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid room in --rooms list: %s", t));
    }
    rooms.push_back(room);
  }

  return rooms;
}

void EmitFinding(resources::OutputFormatter& formatter,
                 const zelda3::MinecartAuditFinding& finding) {
  formatter.BeginObject();
  formatter.AddField("code", finding.code);
  formatter.AddField("id", finding.code);
  formatter.AddField("severity",
                     zelda3::MinecartAuditSeverityName(finding.severity));
  formatter.AddField("room_id", finding.room_id);
  formatter.AddHexField("room_id_hex", finding.room_id, 2);
  if (finding.neighbor_room_id >= 0) {
    formatter.AddField("neighbor_room_id", finding.neighbor_room_id);
    formatter.AddHexField("neighbor_room_id_hex", finding.neighbor_room_id, 2);
  }
  if (finding.x >= 0 && finding.y >= 0) {
    formatter.AddField("x", finding.x);
    formatter.AddField("y", finding.y);
  }
  formatter.AddField("location", finding.location);
  formatter.AddField("finding_key", finding.finding_key);
  formatter.AddField("message", finding.message);
  formatter.EndObject();
}

}  // namespace

absl::Status DungeonMinecartAuditCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (parser.HasFlag("all")) {
    return absl::OkStatus();
  }
  if (parser.GetString("room").has_value()) {
    return absl::OkStatus();
  }
  if (parser.GetString("rooms").has_value()) {
    return absl::OkStatus();
  }
  return absl::InvalidArgumentError(
      "Missing required args. Use --room, --rooms, or --all.");
}

absl::Status DungeonMinecartAuditCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(auto rooms, ParseRooms(rom, parser));

  ASSIGN_OR_RETURN(int track_object_id,
                   ParseOptionalHexArg(parser, "track-object-id", 0x31));
  ASSIGN_OR_RETURN(int minecart_sprite_id,
                   ParseOptionalHexArg(parser, "minecart-sprite-id", 0xA3));
  ASSIGN_OR_RETURN(auto ignore_disconnected,
                   ParseOptionalHexSet(parser, "ignore-disconnected-rooms"));

  const bool only_issues = parser.HasFlag("only-issues");
  const bool only_matches = parser.HasFlag("only-matches");
  const bool include_track_objects = parser.HasFlag("include-track-objects");
  const bool no_style_warnings = parser.HasFlag("no-style-warnings");

  zelda3::MinecartAuditOptions options;
  options.track_object_id = track_object_id;
  options.minecart_sprite_id = minecart_sprite_id;
  options.include_track_objects_without_collision = include_track_objects;
  options.include_style_warnings = !no_style_warnings;
  options.ignore_disconnected_rooms = std::move(ignore_disconnected);

  const zelda3::MinecartAuditReport report =
      zelda3::AuditMinecartRooms(rom, rooms, options);

  formatter.BeginObject("Dungeon Minecart Audit");
  formatter.AddField("total_rooms_requested", static_cast<int>(rooms.size()));
  formatter.AddHexField("track_object_id", track_object_id, 2);
  formatter.AddHexField("minecart_sprite_id", minecart_sprite_id, 2);

  int rooms_emitted = 0;
  int rooms_with_issues = 0;
  std::vector<zelda3::MinecartAuditFinding> emitted_findings;

  formatter.BeginArray("rooms");
  for (const auto& audit : report.rooms) {
    const bool has_track_collision =
        (audit.track_collision_tiles + audit.stop_tiles + audit.switch_tiles) >
            0 ||
        audit.resizable_track_object_count > 0;
    const bool has_track_objects = audit.track_object_count > 0;
    const bool has_minecart_sprites = !audit.minecart_sprites.empty();

    if (!audit.issues.empty()) {
      ++rooms_with_issues;
    }
    if (only_issues && audit.issues.empty()) {
      continue;
    }
    if (only_matches && !has_track_collision &&
        !(include_track_objects && has_track_objects) &&
        !has_minecart_sprites) {
      continue;
    }

    formatter.BeginObject();
    formatter.AddField("room_id", audit.room_id);
    formatter.AddHexField("room_id_hex", audit.room_id, 2);
    formatter.AddField("has_custom_collision_data",
                       audit.has_custom_collision_data);
    formatter.AddField("track_collision_tiles", audit.track_collision_tiles);
    formatter.AddField("stop_tiles", audit.stop_tiles);
    formatter.AddField("switch_tiles", audit.switch_tiles);
    formatter.AddField("track_object_count", audit.track_object_count);
    formatter.AddField("t_junction_object_count",
                       audit.t_junction_object_count);
    formatter.AddField("resizable_track_object_count",
                       audit.resizable_track_object_count);
    formatter.AddField("track_component_count", audit.track_component_count);
    formatter.AddField("min_parallel_rail_gap", audit.min_parallel_rail_gap);
    formatter.AddField("track_bend_count", audit.track_bend_count);

    formatter.BeginArray("track_object_subtypes");
    for (int subtype : audit.track_object_subtypes) {
      formatter.AddArrayItem(absl::StrFormat("%d", subtype));
    }
    formatter.EndArray();

    formatter.BeginArray("minecart_sprites");
    for (const auto& spr : audit.minecart_sprites) {
      formatter.BeginObject();
      formatter.AddHexField("sprite_id", spr.sprite_id, 2);
      formatter.AddField("x", spr.x);
      formatter.AddField("y", spr.y);
      formatter.AddField("subtype", spr.subtype);
      formatter.AddField("layer", spr.layer);
      formatter.AddField("tile_x", spr.tile_x);
      formatter.AddField("tile_y", spr.tile_y);
      formatter.AddField("on_stop_tile", spr.on_stop_tile);
      formatter.EndObject();
    }
    formatter.EndArray();

    formatter.BeginArray("issues");
    for (const auto& issue : audit.issues) {
      formatter.AddArrayItem(issue);
    }
    formatter.EndArray();

    formatter.BeginArray("findings");
    for (const auto& finding : audit.findings) {
      EmitFinding(formatter, finding);
      emitted_findings.push_back(finding);
    }
    formatter.EndArray();

    formatter.EndObject();
    ++rooms_emitted;
  }
  formatter.EndArray();

  formatter.BeginArray("findings");
  for (const auto& finding : emitted_findings) {
    EmitFinding(formatter, finding);
  }
  formatter.EndArray();

  formatter.AddField("finding_count",
                     static_cast<int>(emitted_findings.size()));
  formatter.AddField("rooms_emitted", rooms_emitted);
  formatter.AddField("rooms_with_issues", rooms_with_issues);
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

namespace {

bool IsTrackTile(uint8_t v) {
  return zelda3::IsMinecartTrackCollisionTile(v);
}

std::string TrackTileTypeName(uint8_t v) {
  using T = zelda3::TrackTileType;
  switch (static_cast<T>(v)) {
    case T::HorizStraight:
      return "HorizStraight";
    case T::VertStraight:
      return "VertStraight";
    case T::CornerTL:
      return "CornerTL";
    case T::CornerBL:
      return "CornerBL";
    case T::CornerTR:
      return "CornerTR";
    case T::CornerBR:
      return "CornerBR";
    case T::Intersection:
      return "Intersection";
    case T::StopNorth:
      return "StopNorth";
    case T::StopSouth:
      return "StopSouth";
    case T::StopWest:
      return "StopWest";
    case T::StopEast:
      return "StopEast";
    case T::TJuncNorth:
      return "TJuncNorth";
    case T::TJuncSouth:
      return "TJuncSouth";
    case T::TJuncEast:
      return "TJuncEast";
    case T::TJuncWest:
      return "TJuncWest";
    case T::SwitchTL:
      return "SwitchTL";
    case T::SwitchBL:
      return "SwitchBL";
    case T::SwitchTR:
      return "SwitchTR";
    case T::SwitchBR:
      return "SwitchBR";
    default:
      return absl::StrFormat("unknown(0x%02X)", v);
  }
}

char TrackTileChar(uint8_t v) {
  using T = zelda3::TrackTileType;
  switch (static_cast<T>(v)) {
    case T::HorizStraight:
      return '-';
    case T::VertStraight:
      return '|';
    case T::CornerTL:
      return '/';
    case T::CornerBL:
      return '\\';
    case T::CornerTR:
      return '\\';
    case T::CornerBR:
      return '/';
    case T::Intersection:
      return '+';
    case T::StopNorth:
      return 'N';
    case T::StopSouth:
      return 's';
    case T::StopWest:
      return 'W';
    case T::StopEast:
      return 'E';
    case T::TJuncNorth:
    case T::TJuncSouth:
    case T::TJuncEast:
    case T::TJuncWest:
      return 'T';
    case T::SwitchTL:
    case T::SwitchBL:
    case T::SwitchTR:
    case T::SwitchBR:
      return 'X';
    default:
      return '?';
  }
}

std::string TrackTileCategory(uint8_t v) {
  if (v >= 0xB0 && v <= 0xB6)
    return "track";
  if (v >= 0xB7 && v <= 0xBA)
    return "stop";
  if (v >= 0xBB && v <= 0xBE)
    return "junction";
  if (v >= 0xD0 && v <= 0xD3)
    return "switch";
  return "unknown";
}

}  // namespace

absl::Status DungeonMinecartMapCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_str = parser.GetString("room");
  if (!room_str.has_value()) {
    return absl::InvalidArgumentError("Missing required argument --room");
  }
  int room_id = 0;
  if (!ParseHexString(room_str.value(), &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID format. Must be hex.");
  }

  auto map_or = zelda3::LoadCustomCollisionMap(rom, room_id);
  if (!map_or.ok()) {
    return map_or.status();
  }
  const auto& cmap = map_or.value();

  formatter.BeginObject("Dungeon Minecart Map");
  formatter.AddField("room_id", room_id);
  formatter.AddHexField("room_id_hex", room_id, 2);
  formatter.AddField("has_custom_collision_data", cmap.has_data);

  if (!cmap.has_data) {
    formatter.AddField("tile_count", 0);
    formatter.EndObject();
    return absl::OkStatus();
  }

  // Collect track tiles and compute bounding box.
  struct TrackTile {
    int x, y;
    uint8_t value;
  };
  std::vector<TrackTile> tiles;
  int min_x = 64, max_x = -1, min_y = 64, max_y = -1;

  for (int y = 0; y < kCollisionHeight; ++y) {
    for (int x = 0; x < kCollisionWidth; ++x) {
      uint8_t v = cmap.tiles[static_cast<size_t>(y * kCollisionWidth + x)];
      if (IsTrackTile(v)) {
        tiles.push_back({x, y, v});
        min_x = std::min(min_x, x);
        max_x = std::max(max_x, x);
        min_y = std::min(min_y, y);
        max_y = std::max(max_y, y);
      }
    }
  }

  formatter.AddField("tile_count", static_cast<int>(tiles.size()));

  if (tiles.empty()) {
    formatter.EndObject();
    return absl::OkStatus();
  }

  // Bounding box.
  formatter.BeginObject("bounding_box");
  formatter.AddField("min_x", min_x);
  formatter.AddField("max_x", max_x);
  formatter.AddField("min_y", min_y);
  formatter.AddField("max_y", max_y);
  formatter.EndObject();

  // Tile list.
  formatter.BeginArray("tiles");
  for (const auto& t : tiles) {
    formatter.BeginObject();
    formatter.AddField("x", t.x);
    formatter.AddField("y", t.y);
    formatter.AddHexField("value", t.value, 2);
    formatter.AddField("type", TrackTileTypeName(t.value));
    formatter.AddField("category", TrackTileCategory(t.value));
    formatter.EndObject();
  }
  formatter.EndArray();

  // Bounded ASCII grid: column header (tens, units) then one row per tile_y.
  // Each cell is one character wide at 1:1 scale. Agents can cross-reference
  // (x, y) from the tile list against this grid to reason about adjacency.
  {
    std::unordered_map<int, uint8_t> tile_map;
    for (const auto& t : tiles) {
      tile_map[t.y * kCollisionWidth + t.x] = t.value;
    }

    const int pad = 4;  // "NNN " row label width
    std::string tens_hdr(pad, ' '), units_hdr(pad, ' ');
    for (int x = min_x; x <= max_x; ++x) {
      tens_hdr += (x % 10 == 0) ? static_cast<char>('0' + (x / 10) % 10) : ' ';
      units_hdr += static_cast<char>('0' + x % 10);
    }

    std::vector<std::string> grid_lines;
    grid_lines.push_back(tens_hdr);
    grid_lines.push_back(units_hdr);

    for (int y = min_y; y <= max_y; ++y) {
      std::string row = absl::StrFormat("%3d ", y);
      for (int x = min_x; x <= max_x; ++x) {
        auto it = tile_map.find(y * kCollisionWidth + x);
        row += (it != tile_map.end()) ? TrackTileChar(it->second) : ' ';
      }
      grid_lines.push_back(row);
    }

    formatter.BeginArray("ascii_grid");
    for (const auto& line : grid_lines) {
      formatter.AddArrayItem(line);
    }
    formatter.EndArray();
  }

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

namespace {

void EmitWitnessPath(resources::OutputFormatter& formatter,
                     const std::vector<zelda3::PathWitnessStep>& path) {
  formatter.BeginArray("witness_path");
  for (const auto& step : path) {
    formatter.BeginObject();
    formatter.AddField("room_id", step.room_id);
    formatter.AddHexField("room_id_hex", step.room_id, 2);
    formatter.AddField("x", step.x);
    formatter.AddField("y", step.y);
    formatter.AddField("layer", step.layer);
    formatter.AddField("mode", step.mode);
    formatter.EndObject();
  }
  formatter.EndArray();
}

void EmitPathFinding(resources::OutputFormatter& formatter,
                     const zelda3::DungeonPathAuditFinding& finding) {
  formatter.BeginObject();
  formatter.AddField("code", finding.code);
  formatter.AddField("id", finding.code);
  formatter.AddField("severity",
                     zelda3::MinecartAuditSeverityName(finding.severity));
  formatter.AddField("room_id", finding.room_id);
  formatter.AddHexField("room_id_hex", finding.room_id, 2);
  if (finding.target_room_id >= 0) {
    formatter.AddField("target_room_id", finding.target_room_id);
    formatter.AddHexField("target_room_id_hex", finding.target_room_id, 2);
  }
  if (finding.x >= 0 && finding.y >= 0) {
    formatter.AddField("x", finding.x);
    formatter.AddField("y", finding.y);
  }
  if (!finding.from_portal_id.empty()) {
    formatter.AddField("from_portal_id", finding.from_portal_id);
  }
  if (!finding.to_portal_id.empty()) {
    formatter.AddField("to_portal_id", finding.to_portal_id);
  }
  formatter.AddField("min_capability",
                     zelda3::PathCapabilityName(finding.min_capability));
  formatter.AddField("location", finding.location);
  formatter.AddField("finding_key", finding.finding_key);
  formatter.AddField("message", finding.message);
  formatter.AddField("witness_length",
                     static_cast<int>(finding.witness_path.size()));
  EmitWitnessPath(formatter, finding.witness_path);
  formatter.EndObject();
}

void EmitPortalPair(resources::OutputFormatter& formatter,
                    const zelda3::DungeonPortalPairSummary& pair) {
  formatter.BeginObject();
  formatter.AddField("from_room_id", pair.from_room_id);
  formatter.AddHexField("from_room_id_hex", pair.from_room_id, 2);
  formatter.AddField("to_room_id", pair.to_room_id);
  formatter.AddHexField("to_room_id_hex", pair.to_room_id, 2);
  formatter.AddField("from_portal_id", pair.from_portal_id);
  formatter.AddField("to_portal_id", pair.to_portal_id);
  formatter.AddField("min_capability",
                     zelda3::PathCapabilityName(pair.min_capability));
  formatter.AddField("cart_connected", pair.cart_connected);
  formatter.AddField("cart_crosses_hazard", pair.cart_crosses_hazard);
  formatter.AddField("cart_rail_steps", pair.cart_rail_steps);
  formatter.AddField("witness_length",
                     static_cast<int>(pair.witness_path.size()));
  EmitWitnessPath(formatter, pair.witness_path);
  formatter.EndObject();
}

}  // namespace

absl::Status DungeonPathAuditCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (auto span = parser.GetInt("feather-span"); span.ok()) {
    if (span.value() < 0 || span.value() > 16) {
      return absl::InvalidArgumentError(
          "--feather-span must be an integer in [0, 16].");
    }
  } else if (parser.GetString("feather-span").has_value()) {
    return absl::InvalidArgumentError(
        "Invalid --feather-span value; expected an integer in [0, 16].");
  }

  if (parser.HasFlag("all") || parser.GetString("room").has_value() ||
      parser.GetString("rooms").has_value() ||
      parser.GetString("entrance").has_value()) {
    return absl::OkStatus();
  }
  return absl::InvalidArgumentError(
      "Missing required args. Use --room, --rooms, --entrance, or --all.");
}

absl::Status DungeonPathAuditCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  zelda3::DungeonPathAuditOptions options;
  if (auto span = parser.GetInt("feather-span"); span.ok()) {
    options.feather_span_tiles = span.value();
  }
  const bool only_issues = parser.HasFlag("only-issues");

  std::vector<int> rooms;
  auto entrance_opt = parser.GetString("entrance");
  if (entrance_opt.has_value()) {
    int entrance_id = 0;
    if (!ParseHexString(entrance_opt.value(), &entrance_id) ||
        entrance_id < 0) {
      return absl::InvalidArgumentError(
          "Invalid --entrance format. Must be hex (e.g., 0x25).");
    }
    rooms =
        zelda3::DiscoverDungeonRoomsFromEntrance(rom, entrance_id, &options);
    if (rooms.empty()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Could not resolve dungeon rooms from entrance 0x%02X.",
          entrance_id));
    }
  }
  if (parser.HasFlag("all") || parser.GetString("room").has_value() ||
      parser.GetString("rooms").has_value()) {
    ASSIGN_OR_RETURN(rooms, ParseRooms(rom, parser));
  }

  const zelda3::DungeonPathAuditReport report =
      zelda3::AuditDungeonPathsFromRom(rom, rooms, options);

  formatter.BeginObject("Dungeon Path Audit");
  formatter.AddField("total_rooms_requested", static_cast<int>(rooms.size()));
  formatter.AddField("feather_span_tiles", report.feather_span_tiles);

  int rooms_emitted = 0;
  int rooms_with_issues = 0;
  std::vector<zelda3::DungeonPathAuditFinding> emitted_findings;

  formatter.BeginArray("rooms");
  for (const auto& r : report.rooms) {
    if (!r.findings.empty()) {
      ++rooms_with_issues;
    }
    if (only_issues && r.findings.empty()) {
      continue;
    }
    formatter.BeginObject();
    formatter.AddField("room_id", r.room_id);
    formatter.AddHexField("room_id_hex", r.room_id, 2);
    formatter.AddField("has_collision_maps", r.has_collision_maps);
    formatter.AddField("has_minecart_rails", r.has_minecart_rails);
    formatter.AddField("walkable_cells_upper", r.walkable_cells_upper);
    formatter.AddField("walkable_cells_lower", r.walkable_cells_lower);
    formatter.AddField("pit_cells_upper", r.pit_cells_upper);
    formatter.AddField("rail_cells", r.rail_cells);
    formatter.AddField("stop_tiles", r.stop_tiles);

    formatter.BeginArray("portals");
    for (const auto& p : r.portals) {
      formatter.BeginObject();
      formatter.AddField("id", p.id);
      formatter.AddField("kind", p.kind);
      formatter.AddField("label", p.label);
      formatter.AddField("x", p.x);
      formatter.AddField("y", p.y);
      formatter.AddField("layer", p.layer);
      formatter.AddField("approach_x", p.approach_x);
      formatter.AddField("approach_y", p.approach_y);
      formatter.AddField("rail_x", p.rail_x);
      formatter.AddField("rail_y", p.rail_y);
      if (p.kind == "door") {
        formatter.AddHexField("door_type", p.door_type, 2);
        formatter.AddField("door_direction", p.door_direction);
        formatter.AddField("door_position", p.door_position);
        formatter.AddField("is_outer", p.is_outer);
        formatter.AddField("is_minecart_portal", p.is_minecart_portal);
        formatter.AddField("is_minecart_shutter", p.is_minecart_shutter);
      }
      if (p.target_room_id >= 0) {
        formatter.AddField("target_room_id", p.target_room_id);
        formatter.AddHexField("target_room_id_hex", p.target_room_id, 2);
      }
      formatter.EndObject();
    }
    formatter.EndArray();

    formatter.BeginArray("portal_pairs");
    for (const auto& pair : r.portal_pairs) {
      EmitPortalPair(formatter, pair);
    }
    formatter.EndArray();

    formatter.BeginArray("findings");
    for (const auto& f : r.findings) {
      EmitPathFinding(formatter, f);
      emitted_findings.push_back(f);
    }
    formatter.EndArray();

    formatter.EndObject();
    ++rooms_emitted;
  }
  formatter.EndArray();

  formatter.BeginArray("inter_room_pairs");
  for (const auto& pair : report.inter_room_pairs) {
    EmitPortalPair(formatter, pair);
  }
  formatter.EndArray();

  formatter.BeginArray("inter_room_findings");
  for (const auto& f : report.inter_room_findings) {
    EmitPathFinding(formatter, f);
    emitted_findings.push_back(f);
  }
  formatter.EndArray();

  formatter.BeginArray("findings");
  for (const auto& f : emitted_findings) {
    EmitPathFinding(formatter, f);
  }
  formatter.EndArray();

  formatter.AddField("finding_count",
                     static_cast<int>(emitted_findings.size()));
  formatter.AddField("rooms_emitted", rooms_emitted);
  formatter.AddField("rooms_with_issues", rooms_with_issues);
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
