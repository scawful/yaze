#include "cli/handlers/game/dungeon_sprite_audits.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/service/project_render_data.h"
#include "cli/util/hex_util.h"
#include "core/project.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::cli::handlers {
namespace {
namespace fs = std::filesystem;
using World = zelda3::GfxSheetWindowWorld;
using Bytes = std::array<uint8_t, 4>;
using Json = nlohmann::json;

std::string Hex2(int value) {
  return absl::StrFormat("0x%02X", value);
}
std::string RowHex(const Bytes& b) {
  return absl::StrFormat("%02X%02X%02X%02X", b[0], b[1], b[2], b[3]);
}

struct User {
  int id;
  int phase;
  World world;
  std::string Key() const {
    return phase < 0 ? absl::StrFormat("room:%03X", id)
                     : absl::StrFormat("map:%02X:%d", id, phase);
  }
};
using Users = std::map<int, std::vector<User>>;

struct UserScan {
  Users rows;
  int room_count = 0;
  Json unresolved_rooms = Json::array();
  Json unresolved_phases = Json::array();
};

absl::StatusOr<UserScan> CollectUsers(
    Rom& rom, zelda3::GameData& data,
    const zelda3::SpriteBuildAssignments& source) {
  ASSIGN_OR_RETURN(const auto layout,
                   zelda3::ResolveDungeonRoomLayout(rom.vector()));
  const auto rooms = zelda3::CollectRoomGfx(rom, source.direct_c9_row);
  UserScan scan;
  scan.room_count = layout.room_count;
  for (int room = 0; room < layout.room_count; ++room) {
    const auto it = rooms.find(room);
    if (it == rooms.end() ||
        it->second.SpriteRow() >= static_cast<int>(zelda3::kNumSpritesets)) {
      scan.unresolved_rooms.push_back(absl::StrFormat("0x%03X", room));
      continue;
    }
    scan.rows[it->second.SpriteRow()].push_back(
        {room, -1, data.RoomWindowWorld(room)});
  }
  ASSIGN_OR_RETURN(const auto areas,
                   zelda3::CollectOverworldAreaGfxChecked(rom, &data));
  for (const auto& [map, info] : areas) {
    auto world = data.OverworldMapWindowWorld(map);
    if (!world)
      return absl::FailedPreconditionError("Unknown map window world");
    for (int phase = 0; phase < 3; ++phase) {
      const auto row = info.sprite_graphics[phase];
      if (row >= zelda3::kNumSpritesets)
        scan.unresolved_phases.push_back(
            {{"map", Hex2(map)}, {"phase", phase}});
      else
        scan.rows[row].push_back({map, phase, *world});
    }
  }
  return scan;
}

struct Edit {
  int row, slot, sheet;
  int expected = -1;
  std::optional<World> world;
  std::optional<Bytes> before;
  std::optional<Bytes> sheets;
  std::optional<int> donor;
  std::optional<Bytes> donor_before;
  std::set<std::string> users;
};

absl::StatusOr<int> ParseValue(const std::string& value, int limit) {
  int parsed = -1;
  if (value.empty() || value.size() > 4 ||
      !util::ParseHexString(value, &parsed) || parsed < 0 || parsed > limit)
    return absl::InvalidArgumentError("Invalid spriteset hex value: " + value);
  return parsed;
}
absl::StatusOr<Bytes> ParseRow(const Json& text) {
  Bytes result{};
  if (!text.is_string() || text.get_ref<const std::string&>().size() != 8)
    return absl::InvalidArgumentError(
        "Expected four table bytes as eight hex digits");
  const auto& hex = text.get_ref<const std::string&>();
  if (hex.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos)
    return absl::InvalidArgumentError("Non-hex spriteset row");
  for (int i = 0; i < 4; ++i) {
    ASSIGN_OR_RETURN(const int value, ParseValue(hex.substr(i * 2, 2), 255));
    result[i] = static_cast<uint8_t>(value);
  }
  return result;
}

// Each destination is pinned in full. Existing rows also pin their complete
// consumer set. Copying is permitted only into a previously unused row.
absl::StatusOr<std::vector<Edit>> ReadPlan(const std::string& filename) {
  std::error_code ec;
  if (!fs::is_regular_file(filename, ec) ||
      fs::file_size(filename, ec) > 65536 || ec)
    return absl::InvalidArgumentError(
        "Use a regular spriteset plan of at most 64 KiB");
  std::ifstream input(filename);
  const auto json = Json::parse(input, nullptr, false);
  if (input.bad() || !json.is_array() || json.empty() ||
      json.size() > zelda3::kNumSpritesets)
    return absl::InvalidArgumentError(
        "Expected a nonempty JSON array of spriteset edits");
  std::vector<Edit> edits;
  std::set<int> destinations;
  for (const auto& entry : json) {
    if (!entry.is_object() || !entry.contains("row") ||
        !entry.at("row").is_string() || !entry.contains("before"))
      return absl::InvalidArgumentError("Pin a row and its four current bytes");
    const bool complete = entry.contains("sheets");
    if (!complete &&
        (!entry.contains("slot") || !entry.at("slot").is_number_integer() ||
         entry.at("slot") < 0 || entry.at("slot") > 3 ||
         !entry.contains("sheet") || !entry.at("sheet").is_string()))
      return absl::InvalidArgumentError(
          "Choose a slot and sheet or four sheets for an existing row");
    Edit edit{};
    ASSIGN_OR_RETURN(edit.row, ParseValue(entry.at("row").get<std::string>(),
                                          zelda3::kNumSpritesets - 1));
    if (!destinations.insert(edit.row).second)
      return absl::InvalidArgumentError("Duplicate target row " +
                                        Hex2(edit.row));
    if (complete) {
      const auto& ids = entry.at("sheets");
      if (entry.contains("world") || !ids.is_array() || ids.size() != 4)
        return absl::InvalidArgumentError(
            "Expected four sheets for an existing row");
      auto& sheets = edit.sheets.emplace();
      for (int i = 0; i < 4; ++i) {
        if (!ids[i].is_string())
          return absl::InvalidArgumentError("Use a hex sheet ID in every slot");
        ASSIGN_OR_RETURN(const int id,
                         ParseValue(ids[i].get<std::string>(), 0xFE));
        sheets[i] = static_cast<uint8_t>(id);
      }
    } else {
      edit.slot = entry.at("slot").get<int>();
      ASSIGN_OR_RETURN(edit.sheet,
                       ParseValue(entry.at("sheet").get<std::string>(), 0xFE));
    }
    ASSIGN_OR_RETURN(edit.before, ParseRow(entry.at("before")));
    edit.expected = (*edit.before)[edit.slot];
    if (entry.contains("world")) {
      const auto& w = entry.at("world");
      if (entry.size() != 7 || !w.is_number_integer() || w < 0 || w > 4 ||
          !entry.contains("clone_from") ||
          !entry.at("clone_from").is_string() ||
          !entry.contains("source_before"))
        return absl::InvalidArgumentError(
            "A clone requires world 0..4, clone_from and source_before");
      edit.world = static_cast<World>(w.get<int>());
      ASSIGN_OR_RETURN(edit.donor,
                       ParseValue(entry.at("clone_from").get<std::string>(),
                                  zelda3::kNumSpritesets - 1));
      ASSIGN_OR_RETURN(edit.donor_before, ParseRow(entry.at("source_before")));
    } else {
      if (entry.size() != (complete ? 4 : 5) || !entry.contains("users") ||
          !entry.at("users").is_array() || entry.at("users").empty())
        return absl::InvalidArgumentError(
            "Pin all users, e.g. room:123 or map:22:1");
      for (const auto& user : entry.at("users")) {
        if (!user.is_string() ||
            !edit.users.insert(user.get<std::string>()).second)
          return absl::InvalidArgumentError("Invalid or duplicate row user");
      }
    }
    edits.push_back(edit);
  }
  for (const auto& edit : edits) {
    if (edit.donor && destinations.contains(*edit.donor))
      return absl::InvalidArgumentError(
          "A source row cannot also be a destination");
  }
  return edits;
}

absl::StatusOr<std::vector<Edit>> ReadEdits(
    const resources::ArgumentParser& parser) {
  if (auto plan = parser.GetString("plan")) {
    if (parser.GetStrings("plan").size() != 1)
      return absl::InvalidArgumentError("Specify one plan");
    for (const auto* key : {"row", "slot", "sheet", "expect-raw", "world"})
      if (parser.HasFlag(key) || !parser.GetStrings(key).empty())
        return absl::InvalidArgumentError("Use a plan or a single slot");
    return ReadPlan(*plan);
  }
  auto value = [&](const char* key, int max) -> absl::StatusOr<int> {
    const auto args = parser.GetStrings(key);
    if (args.size() != 1)
      return absl::InvalidArgumentError(std::string("Expected one --") + key);
    return ParseValue(args.front(), max);
  };
  Edit edit{};
  ASSIGN_OR_RETURN(edit.row, value("row", zelda3::kNumSpritesets - 1));
  ASSIGN_OR_RETURN(edit.slot, value("slot", 3));
  ASSIGN_OR_RETURN(edit.sheet, value("sheet", 0xFE));
  ASSIGN_OR_RETURN(edit.expected, value("expect-raw", 255));
  const auto worlds = parser.GetStrings("world");
  if (parser.HasFlag("world") || !worlds.empty()) {
    if (worlds.size() != 1)
      return absl::InvalidArgumentError("Specify one world for an unused row");
    ASSIGN_OR_RETURN(edit.world,
                     zelda3::ParseGfxSheetWindowWorld(worlds.front()));
  }
  return std::vector<Edit>{edit};
}

void AddSharedUsers(const std::vector<User>& users,
                    resources::OutputFormatter& formatter) {
  formatter.BeginArray("shared_users");
  for (const auto& u : users) {
    formatter.BeginObject();
    if (u.phase < 0)
      formatter.AddField("room", absl::StrFormat("0x%03X", u.id));
    else {
      formatter.AddField("map", Hex2(u.id));
      formatter.AddField("phase", u.phase);
    }
    formatter.AddField("world", static_cast<int>(u.world));
    formatter.EndObject();
  }
  formatter.EndArray();
}

// The assignment belongs to the compiler even when Saved and Build happen
// to agree today. Include all of its users, including rooms with no sprites.
void InspectRow(int row, const Bytes& saved,
                const zelda3::SpriteBuildAssignments& assignments,
                const std::vector<User>& users, bool only_assigned,
                resources::OutputFormatter& formatter) {
  Bytes built = saved;
  Json slots = Json::array();
  for (int slot = 0; slot < 4; ++slot) {
    if (const auto forced = assignments.RawByte(row, slot)) {
      built[slot] = *forced;
      slots.push_back(slot);
    }
  }
  if (only_assigned && slots.empty())
    return;
  formatter.BeginObject();
  formatter.AddField("row", Hex2(row));
  formatter.AddField("saved_row", RowHex(saved));
  formatter.AddField("build_row", RowHex(built));
  formatter.AddRawJsonField("source_slots", slots.dump());
  AddSharedUsers(users, formatter);
  formatter.EndObject();
}

absl::StatusOr<Bytes> CheckEdit(
    const Edit& edit, const zelda3::GameData& data,
    const zelda3::SpriteBuildAssignments& assignments, Users& users,
    resources::OutputFormatter& formatter) {
  const auto before = data.spriteset_ids[edit.row];
  if (before[edit.slot] != edit.expected ||
      (edit.before && *edit.before != before))
    return absl::FailedPreconditionError("Target row changed: " +
                                         Hex2(edit.row));
  formatter.AddField("row", Hex2(edit.row));
  formatter.AddField("before", RowHex(before));
  std::set<std::string> actual;
  std::set<World> worlds;
  AddSharedUsers(users[edit.row], formatter);
  for (const auto& u : users[edit.row]) {
    worlds.insert(u.world);
    actual.insert(u.Key());
  }
  if (edit.world) {
    if (!actual.empty())
      return absl::FailedPreconditionError(
          "A room or map uses this row. Omit --world to check all its users");
    worlds.insert(*edit.world);
    formatter.AddField("unused_row_world", static_cast<int>(*edit.world));
  } else if (worlds.empty()) {
    return absl::FailedPreconditionError(
        "No known users to resolve sheet world. Specify --world for an unused "
        "row");
  } else if (edit.before && actual != edit.users) {
    return absl::FailedPreconditionError("Consumer list changed: " +
                                         Hex2(edit.row));
  }
  Bytes after = before;
  if (edit.donor) {
    const auto& donors = users[*edit.donor];
    if (!edit.world || !edit.donor_before ||
        data.spriteset_ids[*edit.donor] != *edit.donor_before ||
        std::none_of(donors.begin(), donors.end(),
                     [&](const User& u) { return u.world == *edit.world; }))
      return absl::FailedPreconditionError(
          "Clone source changed or has no user in selected world");
    for (int slot = 0; slot < 4; ++slot)
      if (assignments.RawByte(*edit.donor, slot) ||
          assignments.RawByte(edit.row, slot))
        return absl::FailedPreconditionError(
            "A compiler-owned row cannot be cloned");
    after = *edit.donor_before;
    formatter.AddField("clone_from", Hex2(*edit.donor));
  }
  for (int slot = 0; slot < 4; ++slot) {
    if (!edit.sheets && slot != edit.slot)
      continue;
    if (assignments.RawByte(edit.row, slot))
      return absl::FailedPreconditionError(
          "Build assigns this sprite slot. Edit its source assignment "
          "instead.");
    const int sheet = edit.sheets ? (*edit.sheets)[slot] : edit.sheet;
    if (sheet <= zelda3::kSpriteBlocksetGlobalSheetBase ||
        zelda3::GetGfxSheetStorageKind(sheet) ==
            zelda3::GfxSheetStorageKind::kCompressed2bpp)
      return absl::InvalidArgumentError(
          "Expected a 3bpp sprite sheet above $73");
    after[slot] =
        static_cast<uint8_t>(sheet - zelda3::kSpriteBlocksetGlobalSheetBase);
  }
  if (edit.sheets) {
    formatter.AddField("sheets", RowHex(*edit.sheets));
  } else {
    formatter.AddField("slot", edit.slot);
    formatter.AddField("old_raw", Hex2(edit.expected));
    formatter.AddField("new_raw", Hex2(after[edit.slot]));
    formatter.AddField("sheet", Hex2(edit.sheet));
  }
  for (auto world : worlds) {
    for (int slot = 0; slot < 4; ++slot) {
      if (!edit.donor && !edit.sheets && slot != edit.slot)
        continue;
      if (after[slot] &&
          !zelda3::IsUsableSpriteSheet(
              data, after[slot] + zelda3::kSpriteBlocksetGlobalSheetBase,
              world))
        return absl::FailedPreconditionError(absl::StrFormat(
            "Missing or invalid 3bpp sheet in world %d, row $%02X slot %d",
            static_cast<int>(world), edit.row, slot));
    }
  }
  formatter.AddField("after", RowHex(after));
  return after;
}

}  // namespace

resources::CommandHandler::Descriptor SpritesetSlotCommandHandler::Describe()
    const {
  Descriptor d;
  d.display_name = GetName();
  d.summary =
      "Inspect every shared room and map phase before staging 3bpp "
      "spriteset rows in a detached copy.";
  d.entries = {
      {"--inspect",
       "List Saved, Build and all room or map users. Omit --row to inspect "
       "every compiler-assigned row.",
       ""},
      {"--plan",
       "JSON array of pinned row edits. See the spriteset slot guide.", ""},
      {"--row",
       "Effective row (hex). With --inspect use all for the full table.", ""},
      {"--slot", "Slot 0 through 3.", ""},
      {"--expect-raw", "Current encoded table byte (hex).", ""},
      {"--sheet", "Global sheet ID, e.g. 0xFD for raw 0x8A.", ""},
      {"--world",
       "Only for rows with no users. Light 0, Dark 1, Special 2, "
       "Dungeon 3, Minish 4.",
       ""},
      {"--project-context", "Matching authoring project.", ""},
      {"--write", "Publish a new temporary copy only.", ""},
      {"--out", "New .sfc below the system temporary directory.", ""}};
  return d;
}

absl::Status SpritesetSlotCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  namespace fs = std::filesystem;
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError("Load a ROM");

  const bool inspect = parser.HasFlag("inspect");
  std::optional<int> row_to_inspect;
  bool assigned_only = true;
  std::vector<Edit> edits;
  if (parser.HasExplicitValue("inspect"))
    return absl::InvalidArgumentError("Use --inspect without a value");
  if (inspect) {
    for (const auto* key :
         {"slot", "sheet", "expect-raw", "world", "plan", "write", "out"}) {
      if (parser.HasFlag(key) || !parser.GetStrings(key).empty())
        return absl::InvalidArgumentError(
            "Inspection accepts no edit or output arguments");
    }
    const auto rows = parser.GetStrings("row");
    if (!rows.empty() || parser.HasFlag("row")) {
      if (rows.size() != 1)
        return absl::InvalidArgumentError("Specify one --row");
      assigned_only = false;
      if (rows.front() != "all") {
        ASSIGN_OR_RETURN(row_to_inspect,
                         ParseValue(rows.front(), zelda3::kNumSpritesets - 1));
      }
    }
  } else {
    ASSIGN_OR_RETURN(edits, ReadEdits(parser));
  }
  const auto context = parser.GetString("project-context");
  const auto out = parser.GetString("out");
  const bool plan = parser.GetString("plan").has_value();
  if (!context || parser.GetStrings("project-context").size() != 1 ||
      parser.HasFlag("write") != out.has_value() ||
      parser.GetStrings("out").size() > 1)
    return absl::InvalidArgumentError(
        "Use one project and specify --write and --out together or omit both");
  project::YazeProject project;
  RETURN_IF_ERROR(project.Open(*context));
  std::error_code ec;
  if (!fs::equivalent(rom->filename(),
                      project.GetAbsolutePath(project.rom_filename), ec))
    return absl::FailedPreconditionError("Project and input ROM do not match");
  const bool native =
      rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout());
  if (inspect && project.code_folder.empty())
    return absl::FailedPreconditionError(
        "Inspection needs a project code folder");
  if (plan && (!native || project.code_folder.empty()))
    return absl::FailedPreconditionError(
        "Plans require a native layout and project code folder");
  auto data = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(
      app::service::LoadProjectRenderGameData(*rom, &project, *data));
  if (!data->gfx_groups_loaded || (native && !data->saved_spriteset_ids))
    return absl::FailedPreconditionError("Spriteset table unavailable");
  zelda3::SpriteBuildAssignments assignments;
  if (!project.code_folder.empty())
    assignments = zelda3::ReadSpriteBuildAssignments(
        project.GetAbsolutePath(project.code_folder));
  ASSIGN_OR_RETURN(auto scan, CollectUsers(*rom, *data, assignments));
  auto& users = scan.rows;
  formatter.AddField("dry_run", !out.has_value());
  if (inspect) {
    formatter.AddField("room_count", scan.room_count);
    formatter.AddRawJsonField("unresolved_rooms", scan.unresolved_rooms.dump());
    formatter.AddRawJsonField("unresolved_phases",
                              scan.unresolved_phases.dump());
    formatter.BeginArray("rows");
    for (int row = 0; row < zelda3::kNumSpritesets; ++row) {
      if (row_to_inspect && row != *row_to_inspect)
        continue;
      InspectRow(row, data->spriteset_ids[row], assignments, users[row],
                 assigned_only, formatter);
    }
    formatter.EndArray();
    formatter.AddField("changed_bytes", 0);
    return absl::OkStatus();
  }
  // Apply each operation to the same detached copy. A late rejection never
  // publishes earlier changes. No project header or map selector is edited.
  Rom staged;
  RETURN_IF_ERROR(staged.LoadFromData(rom->vector()));
  staged.AdoptExperimentalPageTile16(*rom);
  int changed = 0;
  if (plan)
    formatter.BeginArray("edits");
  for (const auto& edit : edits) {
    if (plan)
      formatter.BeginObject();
    if (auto forced = assignments.RawByte(edit.row, edit.slot)) {
      if (out || plan)
        return absl::FailedPreconditionError(
            "Build assigns this sprite slot. Edit its source assignment "
            "instead.");
      if (data->spriteset_ids[edit.row][edit.slot] != edit.expected)
        return absl::FailedPreconditionError("Expected byte changed");
      formatter.AddField("row", Hex2(edit.row));
      formatter.AddField("slot", edit.slot);
      formatter.AddField("old_raw", Hex2(edit.expected));
      formatter.AddField("build_raw", Hex2(*forced));
      formatter.AddField("source_owned", true);
      formatter.AddField("editable", false);
      AddSharedUsers(users[edit.row], formatter);
      formatter.AddField("changed_bytes", 0);
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(const auto after,
                     CheckEdit(edit, *data, assignments, users, formatter));
    auto& row = data->spriteset_ids[edit.row];
    int count = 0;
    for (int s = 0; s < 4; ++s)
      count += row[s] != after[s];
    // A handoff must preserve child map phases and rooms with no current
    // actors. Build the reusable plan from the same full scan we just checked.
    if (!plan && !out && native && !project.code_folder.empty() &&
        !edit.world && count > 0) {
      Json consumers = Json::array();
      for (const auto& user : users.at(edit.row))
        consumers.push_back(user.Key());
      const Json pinned = {{"row", absl::StrFormat("%02X", edit.row)},
                           {"before", RowHex(row)},
                           {"slot", edit.slot},
                           {"sheet", absl::StrFormat("%02X", edit.sheet)},
                           {"users", consumers}};
      formatter.AddRawJsonField("review_plan", Json::array({pinned}).dump());
    }
    row = after;
    ASSIGN_OR_RETURN(auto diff, zelda3::DiffGfxGroups(staged, *data));
    if (diff.changed_bytes != count || diff.main_blocksets ||
        diff.room_blocksets || diff.palettesets)
      return absl::FailedPreconditionError("Unrelated group changes detected");
    if (native) {
      std::optional<zelda3::UnusedSpritesetWorld> unused_row;
      if (edit.world)
        unused_row = zelda3::UnusedSpritesetWorld{edit.row, *edit.world};
      RETURN_IF_ERROR(zelda3::WriteNativeSpritesetChanges(
          staged, *data, assignments, unused_row));
    } else {
      RETURN_IF_ERROR(zelda3::SaveGfxGroups(staged, *data));
    }
    ASSIGN_OR_RETURN(auto verified, zelda3::DiffGfxGroups(staged, *data));
    if (verified.any())
      return absl::DataLossError("Spriteset readback differs");
    if (native)
      (*data->saved_spriteset_ids)[edit.row] = after;
    changed += count;
    if (plan) {
      formatter.AddField("changed_bytes", count);
      formatter.EndObject();
    }
  }
  if (plan)
    formatter.EndArray();
  if (staged.size() != rom->size())
    return absl::DataLossError("Unexpected size change");
  int actual_changes = 0;
  for (size_t i = 0; i < staged.size(); ++i)
    actual_changes += staged.data()[i] != rom->data()[i];
  if (actual_changes != changed)
    return absl::DataLossError(
        "Unrelated data changed outside the planned rows");
  formatter.AddField("changed_bytes", changed);
  if (!out)
    return absl::OkStatus();
  auto temp = fs::temp_directory_path(ec);
  if (ec)
    return absl::FailedPreconditionError("Temporary folder unavailable");
  const auto target = fs::path(*out);
  auto parent = fs::canonical(target.parent_path(), ec);
  if (ec || target.extension() != ".sfc")
    return absl::InvalidArgumentError("Choose a new temporary .sfc");
  auto is_under = [](const fs::path& child, const fs::path& root) {
    std::error_code rel_ec;
    const auto canon_root = fs::canonical(root, rel_ec);
    if (rel_ec) {
      return false;
    }
    const auto rel = fs::relative(child, canon_root, rel_ec);
    return !rel_ec && !rel.empty() && !rel.is_absolute() &&
           *rel.begin() != "..";
  };
  const bool in_temp = is_under(parent, temp) || is_under(parent, "/tmp");
  if (!in_temp)
    return absl::InvalidArgumentError(
        "Output must be inside the temporary folder");
  const auto path = (parent / target.filename()).string();
  auto* fp = std::fopen(path.c_str(), "wbx");
  if (!fp)
    return absl::AlreadyExistsError("Cannot create exclusive output");
  const auto count = std::fwrite(staged.data(), 1, staged.size(), fp);
  if (std::fclose(fp) != 0 || count != staged.size()) {
    fs::remove(path, ec);
    return absl::DataLossError("Incomplete private output");
  }
  Rom saved;
  const auto status = saved.LoadFromFile(path);
  if (!status.ok() || saved.vector() != staged.vector()) {
    fs::remove(path, ec);
    return absl::DataLossError("Private output readback differs");
  }
  formatter.AddField("verified_output", path);
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
