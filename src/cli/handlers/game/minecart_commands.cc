#include "cli/handlers/game/minecart_commands.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/service/ai/subprocess_runner.h"
#include "cli/util/hex_util.h"
#include "core/dungeon_stream_layout_adapter.h"
#include "core/hack_manifest.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/transaction.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_action_route.h"
#include "zelda3/dungeon/dungeon_fun_metrics.h"
#include "zelda3/dungeon/dungeon_kit_route.h"
#include "zelda3/dungeon/dungeon_path_audit.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/minecart_audit.h"
#include "zelda3/dungeon/minecart_edit_ops.h"
#include "zelda3/dungeon/minecart_route_model.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/dungeon/track_collision_generator.h"

#include <fstream>
#include <map>
#include <optional>
#include <sstream>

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
  if (finding.code == "cart_bypass_on_foot" ||
      finding.code == "cart_bypass_with_feather") {
    formatter.AddField("scope", "geometry_advisory");
    formatter.AddField("gameplay_verdict", "unknown");
  }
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

bool HasKitRouteArgs(const resources::ArgumentParser& parser) {
  for (const char* name : {"from", "to", "kit", "without", "entry-profiles",
                           "entry-stop", "allow-cart"})
    if (parser.GetString(name) || parser.HasFlag(name))
      return true;
  return false;
}

absl::StatusOr<zelda3::KitRouteEndpoint> ParseKitEndpoint(
    const std::string& text) {
  zelda3::KitRouteEndpoint point;
  const auto split = text.find('@');
  if (split == std::string::npos) {
    if (text.empty())
      return absl::InvalidArgumentError("Empty endpoint");
    point.portal = text;
    return point;
  }
  std::vector<std::string> coords = absl::StrSplit(text.substr(split + 1), ',');
  if (!ParseHexString(text.substr(0, split), &point.room) ||
      coords.size() != 3 || !absl::SimpleAtoi(coords[0], &point.x) ||
      !absl::SimpleAtoi(coords[1], &point.y) ||
      !absl::SimpleAtoi(coords[2], &point.layer) || point.x < 0 ||
      point.x > 62 || point.y < 0 || point.y > 62 || point.layer < 0 ||
      point.layer > 1)
    return absl::InvalidArgumentError(
        "Use a portal ID or hex_room@decimal_x,y,layer");
  return point;
}

absl::StatusOr<std::set<std::string>> ParseKitNames(const std::string& text) {
  std::set<std::string> names;
  for (absl::string_view name : absl::StrSplit(text, ',')) {
    if (name.empty() || name.size() > 64 ||
        !std::all_of(name.begin(), name.end(), [](char c) {
          return absl::ascii_islower(c) || absl::ascii_isdigit(c) || c == '_';
        }))
      return absl::InvalidArgumentError(
          "Kit capabilities use lower_case identifiers joined by commas");
    names.emplace(name);
  }
  return names;
}

bool ActionOptionPresent(const resources::ArgumentParser& p, const char* key) {
  return p.HasFlag(key) || p.GetString(key).has_value();
}

bool HasActionRouteArgs(const resources::ArgumentParser& p) {
  for (auto key : {"action-graph", "scenario", "optional-items", "hp", "magic",
                   "mail", "magic-upgrade"})
    if (ActionOptionPresent(p, key))
      return true;
  return false;
}

absl::Status ValidateActionRoute(const resources::ArgumentParser& p) {
  RETURN_IF_ERROR(p.RequireArgs({"action-graph", "from", "to"}));
  for (auto key : {"all", "assert", "receipt", "oracle-root", "room", "rooms",
                   "entrance", "only-issues", "feather-span", "allow-cart"})
    if (ActionOptionPresent(p, key))
      return absl::InvalidArgumentError(
          "Action graph cannot be combined with --" + std::string(key));
  for (auto key : {"action-graph", "from", "to", "entry-profiles", "entry-stop",
                   "scenario", "optional-items", "kit", "without", "hp",
                   "magic", "mail", "magic-upgrade"}) {
    if (!ActionOptionPresent(p, key))
      continue;
    auto value = p.GetString(key);
    if (!value || value->empty() || value->starts_with("--") ||
        p.GetStrings(key).size() != 1)
      return absl::InvalidArgumentError("Expected one value for --" +
                                        std::string(key));
  }
  if (ActionOptionPresent(p, "entry-profiles") ||
      ActionOptionPresent(p, "entry-stop") ||
      ActionOptionPresent(p, "scenario") ||
      ActionOptionPresent(p, "optional-items")) {
    RETURN_IF_ERROR(
        p.RequireArgs({"entry-profiles", "entry-stop", "scenario"}));
    if (ActionOptionPresent(p, "kit") || ActionOptionPresent(p, "hp") ||
        ActionOptionPresent(p, "magic"))
      return absl::InvalidArgumentError(
          "Choose an entry scenario or explicit kit and resource amounts");
  } else {
    RETURN_IF_ERROR(p.RequireArgs({"kit", "hp", "magic"}));
  }
  return absl::OkStatus();
}
absl::Status EmitActionRoute(Rom& rom, const resources::ArgumentParser& p,
                             resources::OutputFormatter& out) {
  zelda3::DungeonActionBudget q;
  q.from = *p.GetString("from");
  q.to = *p.GetString("to");
  nlohmann::json metadata;
  std::optional<zelda3::DungeonEntryProfile> profile;
  if (auto path = p.GetString("entry-profiles")) {
    ASSIGN_OR_RETURN(auto before, core::ComputeSourceArtifactFileSha256(*path));
    ASSIGN_OR_RETURN(profile, zelda3::ReadDungeonEntryProfile(
                                  *path, *p.GetString("entry-stop")));
    ASSIGN_OR_RETURN(auto after, core::ComputeSourceArtifactFileSha256(*path));
    if (before != after)
      return absl::AbortedError("Entry profiles changed during read");
    auto scenario = *p.GetString("scenario");
    if (scenario == "low") {
      q.hp = profile->current_hp_min;
      q.magic = profile->magic_min;
    } else if (scenario == "typical") {
      q.hp = 8 * profile->capacity_reference;
      q.magic = (profile->magic_min + profile->magic_max) / 2;
    } else if (scenario == "high") {
      q.hp = 8 * profile->capacity_max;
      q.magic = profile->magic_max;
    } else
      return absl::InvalidArgumentError(
          "Expected scenario low, typical, or high");
    q.inventory.insert(profile->available_items.begin(),
                       profile->available_items.end());
    std::set<std::string> selected;
    if (auto s = p.GetString("optional-items")) {
      ASSIGN_OR_RETURN(selected, ParseKitNames(*s));
      for (const auto& item : selected) {
        if (std::find(profile->optional_items.begin(),
                      profile->optional_items.end(),
                      item) == profile->optional_items.end())
          return absl::InvalidArgumentError(
              "Item is outside the profile's optional inventory: " + item);
        q.inventory.insert(item);
      }
    }
    metadata = {
        {"stop", profile->stop},
        {"scenario", scenario},
        {"catalog_sha256", after},
        {"source", profile->source},
        {"selected_optional_items", selected},
        {"resource_policy",
         "low: minimum current HP and magic; typical: full reference hearts "
         "and midpoint magic; high: full maximum hearts and magic"}};
  } else {
    ASSIGN_OR_RETURN(q.inventory, ParseKitNames(*p.GetString("kit")));
    ASSIGN_OR_RETURN(q.hp, p.GetInt("hp"));
    ASSIGN_OR_RETURN(q.magic, p.GetInt("magic"));
  }
  if (auto s = p.GetString("without")) {
    ASSIGN_OR_RETURN(q.withheld, ParseKitNames(*s));
  }
  const auto carried = [&](const std::string& item) {
    return q.inventory.contains(item) && !q.withheld.contains(item);
  };
  q.mail = p.GetString("mail").value_or(carried("red_mail")    ? "red"
                                        : carried("blue_mail") ? "blue"
                                                               : "green");
  q.magic_upgrade = p.GetString("magic-upgrade")
                        .value_or(carried("quarter_magic") ? "quarter"
                                  : carried("half_magic")  ? "half"
                                                           : "normal");
  if (profile) {
    const auto mail = zelda3::ParseMailTier(q.mail);
    if (!mail ||
        std::find(profile->mail.begin(), profile->mail.end(), *mail) ==
            profile->mail.end() ||
        std::find(profile->magic_upgrades.begin(),
                  profile->magic_upgrades.end(),
                  q.magic_upgrade) == profile->magic_upgrades.end())
      return absl::InvalidArgumentError(
          "Selected mail or upgrade outside the entry profile");
  }
  std::ifstream f(*p.GetString("action-graph"),
                  std::ios::binary | std::ios::ate);
  if (!f)
    return absl::NotFoundError("Cannot open action graph");
  auto size = f.tellg();
  if (size < 0 || size > 4 * 1024 * 1024)
    return absl::InvalidArgumentError(
        "Action graph exceeds 4 MiB or cannot be read");
  std::string bytes(static_cast<size_t>(size), char{});
  f.seekg(0);
  if (!f.read(bytes.data(), size))
    return absl::DataLossError("Cannot read action graph");
  const auto sha = core::ComputeSourceArtifactSha256(
      {reinterpret_cast<const char*>(rom.data()), rom.size()});
  ASSIGN_OR_RETURN(auto result,
                   zelda3::FindDeclaredDungeonActionRoutes(bytes, sha, q));
  result["action_graph_sha256"] = core::ComputeSourceArtifactSha256(bytes);
  if (profile)
    result["entry_profile"] = std::move(metadata);
  out.BeginObject("Dungeon Action Route");
  for (auto i = result.begin(); i != result.end(); ++i)
    out.AddRawJsonField(i.key(), i.value().dump());
  out.EndObject();
  return absl::OkStatus();
}

absl::Status EmitKitRoute(Rom& rom, const std::vector<int>& rooms,
                          const zelda3::DungeonPathAuditOptions& options,
                          const resources::ArgumentParser& parser,
                          resources::OutputFormatter& out) {
  zelda3::DungeonKitRouteQuery query;
  const auto from = *parser.GetString("from");
  const auto to = *parser.GetString("to");
  ASSIGN_OR_RETURN(query.from, ParseKitEndpoint(from));
  ASSIGN_OR_RETURN(query.to, ParseKitEndpoint(to));
  std::optional<zelda3::DungeonEntryProfile> profile;
  std::string profile_sha256;
  if (const auto path = parser.GetString("entry-profiles")) {
    ASSIGN_OR_RETURN(profile_sha256,
                     core::ComputeSourceArtifactFileSha256(*path));
    ASSIGN_OR_RETURN(profile, zelda3::ReadDungeonEntryProfile(
                                  *path, *parser.GetString("entry-stop")));
    ASSIGN_OR_RETURN(auto after_sha256,
                     core::ComputeSourceArtifactFileSha256(*path));
    if (after_sha256 != profile_sha256)
      return absl::AbortedError("Entry profiles changed during read");
    query.inventory.insert(profile->available_items.begin(),
                           profile->available_items.end());
  } else {
    ASSIGN_OR_RETURN(query.inventory, ParseKitNames(*parser.GetString("kit")));
  }
  const bool allow_cart = parser.HasFlag("allow-cart");
  if (allow_cart)
    query.inventory.insert("cart");
  if (auto withheld = parser.GetString("without")) {
    ASSIGN_OR_RETURN(query.withheld, ParseKitNames(*withheld));
  }
  ASSIGN_OR_RETURN(auto result, zelda3::FindDungeonKitRouteFromRom(
                                    rom, rooms, query, options));
  out.BeginObject("Dungeon Kit Route");
  out.AddField("schema", "yaze.dungeon.kit_route.v1");
  out.AddField("from", from);
  out.AddField("to", to);
  out.AddField("rom_sha256",
               core::ComputeSourceArtifactSha256(
                   {reinterpret_cast<const char*>(rom.data()), rom.size()}));
  out.AddRawJsonField("rooms", nlohmann::json(rooms).dump());
  if (profile) {
    out.BeginObject("entry_profile");
    out.AddField("stop", profile->stop);
    out.AddField("source", profile->source);
    out.AddField("catalog_sha256", profile_sha256);
    out.AddRawJsonField("baseline_items",
                        nlohmann::json(profile->available_items).dump());
    out.AddRawJsonField("optional_items_not_assumed",
                        nlohmann::json(profile->optional_items).dump());
    out.AddRawJsonField("earned_inside_not_assumed",
                        nlohmann::json(profile->earned_inside).dump());
    out.EndObject();
  }
  out.AddRawJsonField("inventory", nlohmann::json(query.inventory).dump());
  out.AddField("cart_boarding_admitted", query.inventory.count("cart") != 0 &&
                                             !query.withheld.count("cart"));
  out.AddField("feather_jumps_admitted",
               query.inventory.count("feather") != 0 &&
                   !query.withheld.count("feather") &&
                   options.feather_span_tiles > 0);
  out.AddRawJsonField("withheld", nlohmann::json(query.withheld).dump());
  out.AddRawJsonField("unmodeled_active_inventory",
                      nlohmann::json(result.unmodeled_inventory).dump());
  out.AddRawJsonField("missing_collision_rooms",
                      nlohmann::json(result.missing_collision_rooms).dump());
  out.AddField("status",
               result.status == zelda3::KitRouteStatus::kPotentialRoute
                   ? "potential_route"
               : result.status == zelda3::KitRouteStatus::kAbsentInModel
                   ? "absent_in_model"
                   : "unknown");
  out.AddField("reason", result.reason);
  out.AddField("states_reached", result.states_reached);
  out.AddField("feather_span_tiles", options.feather_span_tiles);
  out.AddField("gameplay_verdict", "unknown");
  out.AddField("scope",
               "Static 2x2 foot anchors on both layers, modeled Feather jumps, "
               "boarding and dismounting at rail stops, open doors, seams and "
               "unique reciprocal stairs within selected rooms.");
  out.AddField("unmodeled",
               "Cart spawn and momentum, dynamic forms, switches, locks, "
               "damage and health, enemies, warps, falls, reloads and ROM "
               "script effects. Portal endpoints denote approaches.");
  EmitWitnessPath(out, result.witness);
  out.EndObject();
  return absl::OkStatus();
}

// This mode uses the same project-owned replay evaluator as the Oracle Review
// Board. The project path is executable input chosen explicitly by the caller.
// Do not discover it via the ROM, project metadata, or receipt contents.
absl::Status EvaluateD4Replay(const Rom& rom,
                              const resources::ArgumentParser& parser,
                              resources::OutputFormatter& formatter) {
  namespace fs = std::filesystem;
  const auto check = *parser.GetString("assert");
  const fs::path root = *parser.GetString("oracle-root");
  const fs::path receipt = *parser.GetString("receipt");
  const fs::path evaluator = root / "Scripts/QA/d4_route_regression.py";
  const fs::path intent = root / "Tests/progression/d4_key_intent.json";

  ASSIGN_OR_RETURN(auto receipt_sha,
                   core::ComputeSourceArtifactFileSha256(receipt));
  ASSIGN_OR_RETURN(auto evaluator_sha,
                   core::ComputeSourceArtifactFileSha256(evaluator));
  ASSIGN_OR_RETURN(auto intent_sha,
                   core::ComputeSourceArtifactFileSha256(intent));
  const auto rom_sha = core::ComputeSourceArtifactSha256(
      {reinterpret_cast<const char*>(rom.data()), rom.size()});

  std::string verdict = "unknown";
  std::string reason;
  auto python = ResolveCliBinary("python3");
  if (!python.ok()) {
    reason = std::string(python.status().message());
  } else {
    SubprocessOptions process;
    process.executable = *python;
    process.args = {
        "-E",           "-s",    "-B",        evaluator.string(), check,
        "--rom-sha256", rom_sha, "--receipt", receipt.string()};
    process.timeout = std::chrono::seconds(60);
    process.max_output_bytes = 64 * 1024;
    // Direct argv on POSIX and Windows; the browser cannot launch an evaluator.
    auto result = RunSubprocess(process);
    if (!result.ok()) {
      reason = std::string(result.status().message());
    } else {
      const auto report =
          nlohmann::json::parse(result->stdout_output, nullptr, false);
      if (result->output_truncated || !report.is_object() ||
          !report.contains("status") || !report["status"].is_string() ||
          !report.contains("reason") || !report["reason"].is_string()) {
        return absl::FailedPreconditionError("Invalid D4 evaluator output: " +
                                             result->stderr_output);
      }
      const auto& status = report["status"];
      if (status == "passed" && result->exit_code == 0)
        verdict = "satisfied";
      else if (status == "failed" && result->exit_code == 1)
        verdict = "violated";
      else if (status != "unverified" || result->exit_code != 2)
        return absl::DataLossError(
            "D4 evaluator status and exit code disagree");
      reason = report["reason"].get<std::string>();
    }
  }
  for (const auto& [path, before] : std::array{
           std::pair{receipt, receipt_sha}, std::pair{intent, intent_sha},
           std::pair{evaluator, evaluator_sha}}) {
    ASSIGN_OR_RETURN(auto after, core::ComputeSourceArtifactFileSha256(path));
    if (before != after)
      return absl::AbortedError(path.string() + " changed during evaluation");
  }

  formatter.BeginObject("Dungeon Route Assertion");
  formatter.AddField("schema", "yaze.dungeon.route_assertion.v1");
  formatter.AddField("contract", "d4_key_origin");
  formatter.AddField("check", check);
  formatter.AddField("scope", "recorded_interaction");
  formatter.AddField("verdict", verdict);
  formatter.AddField("reason", reason);
  formatter.AddField("rom_sha256", rom_sha);
  formatter.AddField("receipt", receipt.string());
  formatter.AddField("receipt_sha256", receipt_sha);
  formatter.AddField("evaluator_sha256", evaluator_sha);
  formatter.AddField("intent_sha256", intent_sha);
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace

absl::Status DungeonPathAuditCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (HasActionRouteArgs(parser))
    return ValidateActionRoute(parser);
  if (parser.GetString("assert") || parser.GetString("receipt") ||
      parser.GetString("oracle-root") || parser.HasFlag("assert") ||
      parser.HasFlag("receipt") || parser.HasFlag("oracle-root")) {
    RETURN_IF_ERROR(parser.RequireArgs({"assert", "receipt", "oracle-root"}));
    if (parser.GetString("room") || parser.GetString("rooms") ||
        parser.GetString("entrance") || parser.HasFlag("all") ||
        parser.GetString("feather-span") || parser.HasFlag("only-issues") ||
        HasKitRouteArgs(parser))
      return absl::InvalidArgumentError(
          "Choose a replay assertion or a static path audit");
    return absl::OkStatus();
  }
  if (HasKitRouteArgs(parser)) {
    RETURN_IF_ERROR(parser.RequireArgs({"from", "to"}));
    if (parser.GetString("entry-profiles") ||
        parser.HasFlag("entry-profiles") || parser.GetString("entry-stop") ||
        parser.HasFlag("entry-stop")) {
      RETURN_IF_ERROR(parser.RequireArgs({"entry-profiles", "entry-stop"}));
      if (parser.GetString("kit") || parser.HasFlag("kit"))
        return absl::InvalidArgumentError("Choose --kit or an entry profile");
    } else {
      RETURN_IF_ERROR(parser.RequireArgs({"kit"}));
    }
    if (parser.HasExplicitValue("allow-cart") || parser.HasFlag("all") ||
        parser.GetString("entrance") || parser.HasFlag("only-issues") ||
        parser.GetString("room").has_value() ==
            parser.GetString("rooms").has_value() ||
        (parser.HasFlag("without") && !parser.GetString("without")))
      return absl::InvalidArgumentError(
          "Kit routes require --room or --rooms and explicit valued flags");
  }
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
  if (parser.GetString("action-graph"))
    return EmitActionRoute(*rom, parser, formatter);
  if (parser.GetString("assert"))
    return EvaluateD4Replay(*rom, parser, formatter);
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

  if (HasKitRouteArgs(parser))
    return EmitKitRoute(*rom, rooms, options, parser, formatter);

  // An unreadable stream must not become an empty, apparently safe path map.
  for (int room_id : rooms) {
    RETURN_IF_ERROR(zelda3::InspectDungeonObjectStream(*rom, room_id).status());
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

namespace {

std::string FormatRoomHex(int room_id) {
  return absl::StrFormat("0x%03X", room_id);
}

std::string FormatByteHex(uint8_t value) {
  return absl::StrFormat("0x%02X", value);
}

absl::StatusOr<std::vector<zelda3::MinecartTrackStart>> MaybeLoadStartsFile(
    const resources::ArgumentParser& parser) {
  std::vector<zelda3::MinecartTrackStart> starts;
  auto path = parser.GetString("starts-file");
  if (!path.has_value() || path->empty()) {
    return starts;
  }
  std::ifstream in(*path);
  if (!in.is_open()) {
    return absl::NotFoundError(
        absl::StrFormat("Could not open --starts-file: %s", *path));
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return zelda3::ParseMinecartStartTableFromAsm(ss.str());
}

absl::StatusOr<std::optional<zelda3::DungeonStreamLayout>> MaybeLoadLayout(
    const resources::ArgumentParser& parser, core::DungeonStreamType kind) {
  auto manifest_path = parser.GetString("manifest");
  if (!manifest_path.has_value() || manifest_path->empty()) {
    return std::optional<zelda3::DungeonStreamLayout>{};
  }
  core::HackManifest manifest;
  RETURN_IF_ERROR(manifest.LoadFromFile(*manifest_path));
  const core::DungeonStreamLayout* declared =
      manifest.GetDungeonStreamLayout(kind);
  if (declared == nullptr) {
    return absl::FailedPreconditionError(
        "Manifest does not declare requested dungeon stream layout");
  }
  ASSIGN_OR_RETURN(auto converted,
                   core::ToDungeonStreamAllocatorLayout(kind, *declared));
  return converted;
}

absl::StatusOr<int> ParseTileInt(std::string_view token, const char* label) {
  int val = 0;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(token), &val)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid integer for %s: '%s'", label, token));
  }
  return val;
}

absl::StatusOr<uint8_t> ParseStopTileSpec(std::string_view spec) {
  std::string lower = absl::AsciiStrToLower(absl::StripAsciiWhitespace(spec));
  if (lower == "north" || lower == "n") {
    return uint8_t{0xB8};  // StopSouth -> departs North
  }
  if (lower == "south" || lower == "s") {
    return uint8_t{0xB7};  // StopNorth -> departs South
  }
  if (lower == "east" || lower == "e") {
    return uint8_t{0xB9};  // StopWest -> departs East
  }
  if (lower == "west" || lower == "w") {
    return uint8_t{0xBA};  // StopEast -> departs West
  }
  int tile = 0;
  if (!cli::util::ParseHexString(spec, &tile) || tile < 0xB7 || tile > 0xBA) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid --stop '%s'; use north|south|west|east or 0xB7..0xBA", spec));
  }
  return static_cast<uint8_t>(tile);
}

absl::Status SaveSpritesAndOptionalCollision(
    Rom* rom, int room_id, const std::vector<zelda3::Sprite>& sprites_after,
    const zelda3::CustomCollisionMap* collision_after,
    const zelda3::DungeonStreamLayout* layout_ptr,
    resources::OutputFormatter& formatter) {
  ScopedRomTransaction tx(*rom);
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();
  room.GetSprites() = sprites_after;
  room.MarkSpritesDirty();
  absl::Status sprite_status = room.SaveSprites(layout_ptr);
  if (!sprite_status.ok() && layout_ptr == nullptr &&
      (absl::IsFailedPrecondition(sprite_status) ||
       absl::IsResourceExhausted(sprite_status))) {
    // Allow relocation onto tail free space when room sprite payload grew
    // beyond in-place slot without a HackManifest layout.
    sprite_status =
        zelda3::RelocateSpriteData(rom, room_id, room.EncodeSprites());
  }
  RETURN_IF_ERROR(sprite_status);

  if (collision_after != nullptr) {
    RETURN_IF_ERROR(
        zelda3::WriteTrackCollision(rom, room_id, *collision_after));
  }

  // Reopen cold from mutated ROM bytes to prove persistence parity.
  zelda3::Room reopened = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  reopened.LoadSprites();
  if (reopened.GetSprites().size() != sprites_after.size()) {
    return absl::InternalError("Cold reopen sprite count mismatch after write");
  }
  if (collision_after != nullptr) {
    ASSIGN_OR_RETURN(const auto col_back,
                     zelda3::LoadCustomCollisionMap(rom, room_id));
    for (int i = 0; i < 64 * 64; ++i) {
      if (col_back.HasOverride(i) != collision_after->HasOverride(i) ||
          (col_back.HasOverride(i) &&
           col_back.tiles[i] != collision_after->tiles[i])) {
        return absl::InternalError(
            "Cold reopen custom collision mismatch after write");
      }
    }
  }

  if (!rom->filename().empty()) {
    Rom::SaveSettings settings;
    settings.require_backup = true;
    RETURN_IF_ERROR(rom->SaveToFile(settings));
    formatter.AddField("saved_to_disk", true);
  }
  tx.Commit();
  return absl::OkStatus();
}

}  // namespace

absl::Status DungeonMinecartRouteCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (parser.HasFlag("all") || parser.GetString("room").has_value() ||
      parser.GetString("rooms").has_value()) {
    return absl::OkStatus();
  }
  return absl::InvalidArgumentError(
      "Missing required args. Use --room, --rooms, or --all.");
}

absl::Status DungeonMinecartRouteCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(auto rooms, ParseRooms(rom, parser));
  ASSIGN_OR_RETURN(auto starts, MaybeLoadStartsFile(parser));

  zelda3::MinecartAuditOptions opts;
  opts.room_count = zelda3::ResolveRoomCount(rom->vector());
  const auto inputs = zelda3::BuildMinecartRoomInputsFromRom(rom, rooms);
  const auto network = zelda3::BuildMinecartNetworkModel(inputs, starts, opts);

  uint32_t switch_mask = 0;
  if (auto sm = parser.GetString("switch-mask"); sm.has_value()) {
    int val = 0;
    if (!cli::util::ParseHexString(*sm, &val)) {
      if (!absl::SimpleAtoi(*sm, &val)) {
        return absl::InvalidArgumentError("Invalid --switch-mask value");
      }
    }
    switch_mask = static_cast<uint32_t>(val);
  }
  std::map<std::pair<int, size_t>, zelda3::RubbleSimState> rubble_states;
  if (auto rc = parser.GetString("rubble-cleared"); rc.has_value()) {
    for (std::string_view item : absl::StrSplit(*rc, ',', absl::SkipEmpty())) {
      auto parts = absl::StrSplit(item, ':');
      std::vector<std::string_view> vec(parts.begin(), parts.end());
      if (vec.size() != 2) {
        return absl::InvalidArgumentError(
            "Expected room:object_idx in --rubble-cleared");
      }
      int r_id = 0;
      int o_idx = 0;
      if (!cli::util::ParseHexString(vec[0], &r_id) ||
          !absl::SimpleAtoi(vec[1], &o_idx) || o_idx < 0) {
        return absl::InvalidArgumentError(
            "Invalid room:object_idx in --rubble-cleared");
      }
      rubble_states[{r_id, static_cast<size_t>(o_idx)}] =
          zelda3::RubbleSimState::kCleared;
    }
  }

  formatter.BeginObject("Minecart Route Network");
  formatter.AddField("room_count", static_cast<int>(network.rooms.size()));
  formatter.AddField("route_count", static_cast<int>(network.routes.size()));
  formatter.AddField("channel_count",
                     static_cast<int>(network.channels.size()));

  formatter.BeginArray("rooms");
  for (const auto& [r_id, view] : network.rooms) {
    formatter.BeginObject();
    formatter.AddField("room_id", FormatRoomHex(r_id));
    // Optional additive projection of the resolved native view for iPad drafts.
    if (parser.HasFlag("tablet-rails")) {
      formatter.BeginObject("tablet");
      formatter.BeginArray("rails");
      for (int floor = 0; floor < 2; ++floor) {
        for (int i = 0; i < 4096; ++i) {
          const auto tile = view.RailTileAt(i % 64, i / 64, floor);
          if (!tile)
            continue;
          formatter.BeginObject();
          formatter.AddField("layer", floor);
          formatter.AddField("cell", i);
          formatter.AddField("tile", static_cast<int>(tile));
          formatter.EndObject();
        }
      }
      formatter.EndArray();
      formatter.BeginArray("blocked");
      for (int i = 0; i < 4096; ++i) {
        if (view.solid_decor_floor0[i])
          formatter.AddArrayItem(absl::StrFormat("%d", i));
      }
      formatter.EndArray();
      formatter.BeginArray("joins");
      for (const auto& join : view.edge_joins) {
        if (join.to_room < 0 || join.to_room >= opts.room_count)
          continue;
        formatter.BeginObject();
        formatter.AddField("cell", join.tile_y * 64 + join.tile_x);
        formatter.AddField("neighbor",
                           join.neighbor_tile_y * 64 + join.neighbor_tile_x);
        formatter.AddField("room", join.to_room);
        formatter.AddField("direction", static_cast<int>(join.dir));
        formatter.AddField("compatible", join.compatible);
        formatter.EndObject();
      }
      formatter.EndArray();
      formatter.EndObject();
    }
    formatter.AddField("interactive_slot_count", view.interactive_slot_count);
    formatter.AddField("max_interactive_slots",
                       zelda3::kMaxRoomInteractiveSlots);

    formatter.BeginArray("docks");
    for (const auto& d : view.docks) {
      formatter.BeginObject();
      formatter.AddField("sprite_index", static_cast<int>(d.sprite_index));
      formatter.AddField("route_id", d.route_id);
      formatter.AddField("role", zelda3::MinecartDockRoleName(d.role));
      formatter.AddField("x", d.tile_x);
      formatter.AddField("y", d.tile_y);
      formatter.AddField("stop_tile", FormatByteHex(d.stop_tile));
      formatter.AddField("depart_dir", zelda3::MinecartDirName(d.depart_dir));
      formatter.AddField("valid_stop", d.has_valid_stop);
      formatter.EndObject();
    }
    formatter.EndArray();

    formatter.BeginArray("roadblocks");
    for (const auto& rb : view.roadblocks) {
      formatter.BeginObject();
      formatter.AddField("object_index", static_cast<int>(rb.object_index));
      formatter.AddField("x", rb.tile_x);
      formatter.AddField("y", rb.tile_y);
      formatter.AddField("layer", rb.layer);
      formatter.AddField("interactive_slot_index", rb.interactive_slot_index);
      formatter.AddField("registered", rb.is_registered_rubble);
      formatter.EndObject();
    }
    formatter.EndArray();

    formatter.BeginArray("levers");
    for (const auto& l : view.levers) {
      formatter.BeginObject();
      formatter.AddField("sprite_index", static_cast<int>(l.sprite_index));
      formatter.AddField("channel", l.channel);
      formatter.AddField("x", l.tile_x);
      formatter.AddField("y", l.tile_y);
      formatter.EndObject();
    }
    formatter.EndArray();

    formatter.BeginArray("switch_tracks");
    for (const auto& sw : view.switch_tracks) {
      formatter.BeginObject();
      formatter.AddField("sprite_index", static_cast<int>(sw.sprite_index));
      formatter.AddField("channel", sw.channel);
      formatter.AddField("x", sw.tile_x);
      formatter.AddField("y", sw.tile_y);
      formatter.AddField("switch_tile", FormatByteHex(sw.switch_tile));
      formatter.EndObject();
    }
    formatter.EndArray();

    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("routes");
  for (const auto& [route_id, route] : network.routes) {
    formatter.BeginObject();
    formatter.AddField("route_id", route_id);
    if (route.home_dock) {
      formatter.AddField("home_room", FormatRoomHex(route.home_dock->room_id));
      formatter.AddField("home_x", route.home_dock->tile_x);
      formatter.AddField("home_y", route.home_dock->tile_y);
    }
    formatter.AddField("return_dock_count",
                       static_cast<int>(route.return_docks.size()));
    formatter.BeginArray("connected_rooms");
    for (int cr : route.connected_rooms) {
      formatter.AddArrayItem(FormatRoomHex(cr));
    }
    formatter.EndArray();
    formatter.BeginArray("missing_restoration_rooms");
    for (int mr : route.missing_restoration_rooms) {
      formatter.AddArrayItem(FormatRoomHex(mr));
    }
    formatter.EndArray();
    formatter.BeginArray("competing_route_ids");
    for (int cid : route.competing_route_ids) {
      formatter.AddArrayItem(absl::StrFormat("%d", cid));
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("network_findings");
  for (const auto& f : network.network_findings) {
    formatter.BeginObject();
    formatter.AddField("code", f.code);
    formatter.AddField("severity",
                       zelda3::MinecartAuditSeverityName(f.severity));
    formatter.AddField("room_id", FormatRoomHex(f.room_id));
    formatter.AddField("x", f.x);
    formatter.AddField("y", f.y);
    formatter.AddField("message", f.message);
    formatter.EndObject();
  }
  formatter.EndArray();

  if (parser.HasFlag("trace")) {
    formatter.BeginArray("traces");
    for (const auto& [r_id, view] : network.rooms) {
      for (const auto& d : view.docks) {
        zelda3::MinecartRideTraceOptions topts;
        topts.start_room_id = r_id;
        topts.start_tile_x = d.tile_x;
        topts.start_tile_y = d.tile_y;
        topts.start_dir = d.depart_dir;
        topts.start_floor = d.layer == 1 ? 1 : 0;
        topts.route_id = d.route_id;
        topts.switch_channel_mask = switch_mask;
        topts.rubble_states = rubble_states;
        const auto tr = zelda3::TraceMinecartRide(network, topts);
        formatter.BeginObject();
        formatter.AddField("start_room", FormatRoomHex(r_id));
        formatter.AddField("route_id", d.route_id);
        formatter.AddField("role", zelda3::MinecartDockRoleName(d.role));
        formatter.AddField("start_x", d.tile_x);
        formatter.AddField("start_y", d.tile_y);
        formatter.AddField("outcome",
                           zelda3::MinecartRideOutcomeName(tr.outcome));
        formatter.AddField("end_room", FormatRoomHex(tr.end_room_id));
        formatter.AddField("end_x", tr.end_tile_x);
        formatter.AddField("end_y", tr.end_tile_y);
        formatter.AddField("step_count", static_cast<int>(tr.steps.size()));
        if (tr.blocking_rubble) {
          formatter.AddField("blocking_rubble_room",
                             FormatRoomHex(tr.blocking_rubble->room_id));
          formatter.AddField("blocking_rubble_x", tr.blocking_rubble->tile_x);
          formatter.AddField("blocking_rubble_y", tr.blocking_rubble->tile_y);
        }
        formatter.BeginArray("issues");
        for (const auto& issue : tr.issues) {
          formatter.BeginObject();
          formatter.AddField("code", issue.code);
          formatter.AddField("room_id", FormatRoomHex(issue.room_id));
          formatter.AddField("x", issue.tile_x);
          formatter.AddField("y", issue.tile_y);
          formatter.AddField("message", issue.message);
          formatter.EndObject();
        }
        formatter.EndArray();
        formatter.EndObject();
      }
    }
    formatter.EndArray();
  }

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status DungeonMinecartAttachDockCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return parser.RequireArgs({"room", "route-id", "x", "y", "stop"});
}

absl::Status DungeonMinecartAttachDockCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  if (!cli::util::ParseHexString(parser.GetString("room").value(), &room_id)) {
    return absl::InvalidArgumentError("Invalid --room hex ID");
  }
  ASSIGN_OR_RETURN(
      const int route_id,
      ParseTileInt(parser.GetString("route-id").value(), "route-id"));
  ASSIGN_OR_RETURN(const int x,
                   ParseTileInt(parser.GetString("x").value(), "x"));
  ASSIGN_OR_RETURN(const int y,
                   ParseTileInt(parser.GetString("y").value(), "y"));
  ASSIGN_OR_RETURN(const uint8_t stop_tile,
                   ParseStopTileSpec(parser.GetString("stop").value()));
  ASSIGN_OR_RETURN(auto starts, MaybeLoadStartsFile(parser));
  ASSIGN_OR_RETURN(const auto layout,
                   MaybeLoadLayout(parser, core::DungeonStreamType::kSprites));

  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();
  if (auto col = zelda3::LoadCustomCollisionMap(rom, room_id); col.ok()) {
    room.custom_collision() = *col;
  }

  std::optional<std::pair<int, int>> move_from;
  if (auto mf = parser.GetString("move-from"); mf.has_value()) {
    std::vector<std::string_view> parts =
        absl::StrSplit(*mf, ',', absl::SkipEmpty());
    if (parts.size() != 2) {
      return absl::InvalidArgumentError("Expected X,Y in --move-from");
    }
    ASSIGN_OR_RETURN(int sx, ParseTileInt(parts[0], "move-from.x"));
    ASSIGN_OR_RETURN(int sy, ParseTileInt(parts[1], "move-from.y"));
    move_from = std::make_pair(sx, sy);
  } else if (starts.empty()) {
    // Allow explicit single-route attach tests when --starts-file wasn't given.
    starts.push_back(zelda3::MinecartTrackStart{route_id, 0xFFFF, 0, 0});
  }

  zelda3::MinecartDockEditPlan plan;
  if (move_from) {
    for (const auto& row : starts) {
      if (row.id == route_id && row.room_id != room_id) {
        RETURN_IF_ERROR(zelda3::ValidateRemoteDockHome(*rom, row));
      }
    }
    ASSIGN_OR_RETURN(plan, zelda3::PlanMoveReturnDock(
                               room, move_from->first, move_from->second, x, y,
                               route_id, stop_tile, starts));
  } else {
    ASSIGN_OR_RETURN(plan, zelda3::PlanAttachReturnDock(room, x, y, route_id,
                                                        stop_tile, starts));
  }

  const bool do_write = parser.HasFlag("write");
  formatter.BeginObject("Minecart Attach/Move Return Dock");
  formatter.AddField("mode", move_from ? "move" : "attach");
  formatter.AddField("room_id", FormatRoomHex(room_id));
  formatter.AddField("route_id", route_id);
  formatter.AddField("x", x);
  formatter.AddField("y", y);
  formatter.AddField("stop_tile", FormatByteHex(stop_tile));
  formatter.AddField("sprite_count",
                     static_cast<int>(plan.sprites_after.size()));
  formatter.AddField("write", do_write);

  if (do_write) {
    RETURN_IF_ERROR(SaveSpritesAndOptionalCollision(
        rom, room_id, plan.sprites_after, &plan.collision_after,
        layout ? &(*layout) : nullptr, formatter));
  }

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status DungeonMinecartDrawRailCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return parser.RequireArgs({"room", "path"});
}

absl::Status DungeonMinecartDrawRailCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  if (!cli::util::ParseHexString(parser.GetString("room").value(), &room_id)) {
    return absl::InvalidArgumentError("Invalid --room hex ID");
  }

  std::vector<std::pair<int, int>> path;
  for (std::string_view pt : absl::StrSplit(parser.GetString("path").value(),
                                            ';', absl::SkipEmpty())) {
    std::vector<std::string_view> coords =
        absl::StrSplit(pt, ',', absl::SkipEmpty());
    if (coords.size() != 2) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid path point '%s'; expected x,y", pt));
    }
    ASSIGN_OR_RETURN(int px, ParseTileInt(coords[0], "path.x"));
    ASSIGN_OR_RETURN(int py, ParseTileInt(coords[1], "path.y"));
    path.emplace_back(px, py);
  }

  zelda3::RailStrokeStyle style = zelda3::RailStrokeStyle::kFloor;
  if (auto st = parser.GetString("style"); st.has_value()) {
    std::string low = absl::AsciiStrToLower(*st);
    if (low == "pit") {
      style = zelda3::RailStrokeStyle::kPit;
    } else if (low != "floor") {
      return absl::InvalidArgumentError("Use --style floor|pit");
    }
  }

  zelda3::RailCrossingPolicy crossing =
      zelda3::RailCrossingPolicy::kAskAmbiguous;
  if (auto cr = parser.GetString("crossing"); cr.has_value()) {
    std::string low = absl::AsciiStrToLower(*cr);
    if (low == "junction") {
      crossing = zelda3::RailCrossingPolicy::kJunction;
    } else if (low == "separate-floor") {
      crossing = zelda3::RailCrossingPolicy::kSeparateFloor;
    } else if (low != "ask") {
      return absl::InvalidArgumentError(
          "Use --crossing ask|junction|separate-floor");
    }
  }

  const bool cap_endpoints = parser.HasFlag("cap-endpoints");
  const bool do_write = parser.HasFlag("write");
  ASSIGN_OR_RETURN(const auto obj_layout,
                   MaybeLoadLayout(parser, core::DungeonStreamType::kObjects));

  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadObjects();
  if (auto col = zelda3::LoadCustomCollisionMap(rom, room_id); col.ok()) {
    room.custom_collision() = *col;
  }
  const int objects_before = static_cast<int>(room.GetTileObjects().size());

  ASSIGN_OR_RETURN(const auto plan,
                   zelda3::PlanRailCenterlineStroke(room, path, style, crossing,
                                                    cap_endpoints));

  formatter.BeginObject("Minecart Draw Rail Stroke");
  formatter.AddField("room_id", FormatRoomHex(room_id));
  formatter.AddField("touched_cell_count",
                     static_cast<int>(plan.touched_cells.size()));
  formatter.AddField("objects_before", objects_before);
  formatter.AddField("objects_after",
                     static_cast<int>(plan.objects_after.size()));
  formatter.BeginArray("ambiguous_crossings");
  for (const auto& [cx, cy] : plan.ambiguous_crossings) {
    formatter.BeginObject();
    formatter.AddField("x", cx);
    formatter.AddField("y", cy);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.AddField("write", do_write);

  if (do_write) {
    if (!plan.ambiguous_crossings.empty()) {
      formatter.AddField("status", "ambiguous_crossing");
      formatter.EndObject();
      return absl::FailedPreconditionError(
          "Ambiguous crossing detected; specify --crossing junction or "
          "--crossing separate-floor before --write");
    }
    ScopedRomTransaction tx(*rom);
    zelda3::Room mutable_room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
    mutable_room.LoadObjects();
    mutable_room.SetTileObjects(plan.objects_after);
    mutable_room.MarkObjectsDirty();
    RETURN_IF_ERROR(
        mutable_room.SaveObjects(obj_layout ? &(*obj_layout) : nullptr));
    RETURN_IF_ERROR(
        zelda3::WriteTrackCollision(rom, room_id, plan.collision_after));
    if (!rom->filename().empty()) {
      Rom::SaveSettings settings;
      settings.require_backup = true;
      RETURN_IF_ERROR(rom->SaveToFile(settings));
      formatter.AddField("saved_to_disk", true);
    }
    tx.Commit();
  }

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status DungeonMinecartLinkSwitchCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"room", "channel"}));
  if (parser.GetString("sprite-index").has_value() ||
      (parser.GetString("x").has_value() &&
       parser.GetString("y").has_value())) {
    return absl::OkStatus();
  }
  return absl::InvalidArgumentError(
      "Specify --sprite-index <idx> or --x <even> --y <even>");
}

absl::Status DungeonMinecartLinkSwitchCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  if (!cli::util::ParseHexString(parser.GetString("room").value(), &room_id)) {
    return absl::InvalidArgumentError("Invalid --room hex ID");
  }
  ASSIGN_OR_RETURN(
      const int channel,
      ParseTileInt(parser.GetString("channel").value(), "channel"));
  ASSIGN_OR_RETURN(auto starts, MaybeLoadStartsFile(parser));
  ASSIGN_OR_RETURN(const auto layout,
                   MaybeLoadLayout(parser, core::DungeonStreamType::kSprites));

  std::vector<int> scan_rooms = {room_id};
  if (parser.GetString("rooms").has_value()) {
    ASSIGN_OR_RETURN(scan_rooms, ParseRooms(rom, parser));
    if (std::find(scan_rooms.begin(), scan_rooms.end(), room_id) ==
        scan_rooms.end()) {
      scan_rooms.push_back(room_id);
    }
  }

  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();
  const auto& sprites = room.GetSprites();

  size_t sprite_index = 0;
  if (auto si = parser.GetString("sprite-index"); si.has_value()) {
    ASSIGN_OR_RETURN(int idx, ParseTileInt(*si, "sprite-index"));
    if (idx < 0 || static_cast<size_t>(idx) >= sprites.size()) {
      return absl::OutOfRangeError("--sprite-index out of range");
    }
    sprite_index = static_cast<size_t>(idx);
  } else {
    ASSIGN_OR_RETURN(int tx, ParseTileInt(parser.GetString("x").value(), "x"));
    ASSIGN_OR_RETURN(int ty, ParseTileInt(parser.GetString("y").value(), "y"));
    bool found = false;
    for (size_t i = 0; i < sprites.size(); ++i) {
      const auto& s = sprites[i];
      if (s.deleted())
        continue;
      if (s.x() * 2 == (tx & ~1) && s.y() * 2 == (ty & ~1) &&
          (s.id() == zelda3::kMinecartLeverSpriteId ||
           s.id() == zelda3::kMinecartSwitchTrackSpriteId)) {
        sprite_index = i;
        found = true;
        break;
      }
    }
    if (!found) {
      return absl::NotFoundError(
          "No lever ($AF) or switch track ($B0) found at given coordinates");
    }
  }

  const auto inputs = zelda3::BuildMinecartRoomInputsFromRom(rom, scan_rooms);
  const auto network = zelda3::BuildMinecartNetworkModel(inputs, starts);
  const auto preview = zelda3::PreviewSwitchChannelChange(
      network, room_id, sprites[sprite_index].x() * 2,
      sprites[sprite_index].y() * 2, channel);
  ASSIGN_OR_RETURN(const auto sprites_after, zelda3::PlanSetSpriteSwitchChannel(
                                                 room, sprite_index, channel));

  const bool do_write = parser.HasFlag("write");
  formatter.BeginObject("Minecart Link Switch Channel");
  formatter.AddField("room_id", FormatRoomHex(room_id));
  formatter.AddField("sprite_index", static_cast<int>(sprite_index));
  formatter.AddField("old_channel", preview.old_channel);
  formatter.AddField("new_channel", preview.new_channel);
  formatter.BeginArray("affected_rooms");
  for (int ar : preview.affected_rooms) {
    formatter.AddArrayItem(FormatRoomHex(ar));
  }
  formatter.EndArray();
  formatter.AddField("write", do_write);

  if (do_write) {
    RETURN_IF_ERROR(SaveSpritesAndOptionalCollision(
        rom, room_id, sprites_after, nullptr, layout ? &(*layout) : nullptr,
        formatter));
  }

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
