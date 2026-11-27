#include "cli/handlers/game/dungeon_design_audit_commands.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/handlers/game/dungeon_expanded_commands.h"
#include "cli/util/hex_util.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_design_audit.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze {
namespace cli {
namespace handlers {

using util::ParseHexString;

namespace {

absl::StatusOr<std::set<int>> ParseRoomList(const std::string& text,
                                            int room_count) {
  std::set<int> rooms;
  for (absl::string_view token : absl::StrSplit(text, ',', absl::SkipEmpty())) {
    int room_id = 0;
    const std::string trimmed(absl::StripAsciiWhitespace(token));
    if (!ParseHexString(trimmed, &room_id) || room_id < 0) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Invalid room id '%s'. Must be hex (e.g., 0x25).", trimmed));
    }
    if (room_id >= room_count) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Dungeon room ID must be in 0x000..0x%03X", room_count - 1));
    }
    rooms.insert(room_id);
  }
  if (rooms.empty()) {
    return absl::InvalidArgumentError("No rooms were listed.");
  }
  return rooms;
}

void EmitFinding(resources::OutputFormatter& formatter,
                 const zelda3::DungeonDesignFinding& finding) {
  formatter.BeginObject();
  formatter.AddField("rule", finding.rule);
  formatter.AddField("id", finding.rule);
  formatter.AddField("severity",
                     zelda3::DungeonDesignSeverityName(finding.severity));
  formatter.AddField("room_id", finding.room_id);
  formatter.AddHexField("room_id_hex", finding.room_id, 3);
  if (finding.x >= 0 && finding.y >= 0) {
    formatter.AddField("x", finding.x);
    formatter.AddField("y", finding.y);
  }
  if (finding.related_room_id >= 0) {
    formatter.AddField("related_room_id", finding.related_room_id);
    formatter.AddHexField("related_room_id_hex", finding.related_room_id, 3);
  }
  formatter.AddField("finding_key", finding.finding_key);
  formatter.AddField("message", finding.message);
  formatter.EndObject();
}

}  // namespace

absl::Status DungeonDesignAuditCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (parser.HasFlag("all") || parser.GetString("room").has_value() ||
      parser.GetString("rooms").has_value()) {
    return absl::OkStatus();
  }
  return absl::InvalidArgumentError(
      "Missing required args. Use --room <hex>, --rooms <hex,...> or --all.");
}

absl::Status DungeonDesignAuditCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("A loaded ROM is required");
  }
  const int room_count = zelda3::ResolveRoomCount(rom->vector());
  const bool only_issues = parser.HasFlag("only-issues");

  zelda3::DungeonDesignAuditOptions options;
  options.room_count = room_count;
  if (const auto rules = parser.GetString("rule"); rules.has_value()) {
    const auto& known = zelda3::DungeonDesignAuditRuleIds();
    for (absl::string_view token :
         absl::StrSplit(*rules, ',', absl::SkipEmpty())) {
      const std::string rule(absl::StripAsciiWhitespace(token));
      if (std::find(known.begin(), known.end(), rule) == known.end()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Unknown --rule '%s'.", rule));
      }
      options.rules.insert(rule);
    }
  }

  std::set<int> report_rooms;
  if (parser.HasFlag("all")) {
    for (int room_id = 0; room_id < room_count; ++room_id) {
      report_rooms.insert(room_id);
    }
  } else {
    if (const auto room = parser.GetString("room"); room.has_value()) {
      auto parsed = ParseRoomList(*room, room_count);
      if (!parsed.ok()) {
        return parsed.status();
      }
      report_rooms.insert(parsed->begin(), parsed->end());
    }
    if (const auto rooms = parser.GetString("rooms"); rooms.has_value()) {
      auto parsed = ParseRoomList(*rooms, room_count);
      if (!parsed.ok()) {
        return parsed.status();
      }
      report_rooms.insert(parsed->begin(), parsed->end());
    }
  }

  // $F7 footprints (ceiling and overlap rules) come from the OOSO catalog.
  const auto expanded_catalog = TryLoadExpandedCliCatalog(*rom, parser);
  zelda3::ExpandedEntityCatalog::ScopedActiveCatalog active_catalog(
      expanded_catalog.has_value() ? &expanded_catalog->catalog : nullptr);

  // Load the requested rooms, then the neighbors the cross-room rules read.
  std::map<int, zelda3::DungeonDesignRoomInput> loaded;
  std::vector<std::string> load_errors;
  const auto load = [&](int room_id) {
    if (loaded.contains(room_id)) {
      return;
    }
    auto input = zelda3::LoadDungeonDesignRoomInput(rom, room_id);
    if (!input.ok()) {
      load_errors.push_back(absl::StrFormat(
          "0x%03X: %s", room_id, std::string(input.status().message())));
      return;
    }
    loaded.emplace(room_id, std::move(*input));
  };
  for (const int room_id : report_rooms) {
    load(room_id);
  }
  const std::vector<int> requested(report_rooms.begin(), report_rooms.end());
  for (const int room_id : requested) {
    const auto it = loaded.find(room_id);
    if (it == loaded.end()) {
      continue;
    }
    for (const int context :
         zelda3::DungeonDesignContextRooms(it->second, room_count)) {
      load(context);
    }
  }
  std::vector<zelda3::DungeonDesignRoomInput> inputs;
  inputs.reserve(loaded.size());
  for (auto& [room_id, input] : loaded) {
    inputs.push_back(std::move(input));
  }

  const zelda3::DungeonDesignAuditReport report =
      zelda3::AuditDungeonDesign(inputs, report_rooms, options);

  formatter.BeginObject("Dungeon Design Audit");
  formatter.AddField("schema_version", 1);
  formatter.AddField("rooms_requested", static_cast<int>(report_rooms.size()));
  formatter.AddField("rooms_audited", static_cast<int>(report.rooms.size()));
  formatter.AddField("room_count", room_count);

  formatter.BeginArray("rules_run");
  for (const auto& rule : report.rules_run) {
    formatter.AddArrayItem(rule);
  }
  formatter.EndArray();

  formatter.BeginArray("unmodeled_checks");
  for (const auto& check : report.unmodeled_checks) {
    formatter.AddArrayItem(check);
  }
  formatter.EndArray();

  formatter.BeginArray("load_errors");
  for (const auto& error : load_errors) {
    formatter.AddArrayItem(error);
  }
  formatter.EndArray();

  int rooms_with_issues = 0;
  formatter.BeginArray("rooms");
  for (const auto& room : report.rooms) {
    if (!room.findings.empty()) {
      ++rooms_with_issues;
    }
    if (only_issues && room.findings.empty()) {
      continue;
    }
    formatter.BeginObject();
    formatter.AddField("room_id", room.room_id);
    formatter.AddHexField("room_id_hex", room.room_id, 3);
    formatter.AddField("object_count", room.object_count);
    formatter.AddField("sprite_count", room.sprite_count);
    formatter.AddField("door_count", room.door_count);
    formatter.AddField("pot_item_count", room.pot_item_count);
    formatter.AddField("finding_count", static_cast<int>(room.findings.size()));
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("findings");
  for (const auto& finding : report.findings) {
    EmitFinding(formatter, finding);
  }
  formatter.EndArray();

  formatter.AddField("error_count", report.error_count);
  formatter.AddField("warning_count", report.warning_count);
  formatter.AddField("info_count", report.info_count);
  formatter.AddField("finding_count", static_cast<int>(report.findings.size()));
  formatter.AddField("rooms_with_issues", rooms_with_issues);
  formatter.AddField("status", load_errors.empty() ? "success" : "partial");
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
