#include "zelda3/dungeon/dungeon_room_diagnostics.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>
#include <system_error>
#include <unordered_map>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "rom/rom.h"
#include "zelda3/dungeon/pit_damage_table.h"

namespace yaze::zelda3 {
namespace {

using ordered_json = nlohmann::ordered_json;

bool IsPitObjectId(int16_t id) {
  // 0x0A4 = Floor Pit, 0x0C2 = Large Pit / Layer-2 Pit.
  return id == 0x0A4 || id == 0x0C2;
}

bool IsStairObjectId(int16_t id) {
  switch (id) {
    case 0x05D:
    case 0x05E:
    case 0x05F:
    case 0x071:
    case 0x072:
    case 0x12D:
    case 0x12E:
    case 0x133:
    case 0x138:
    case 0x139:
    case 0x13A:
    case 0x13B:
    case 0x13C:
    case 0x13D:
      return true;
    default:
      return false;
  }
}

std::optional<int> ParseRoomIdJson(const ordered_json& value,
                                   bool* saw_0x_prefix = nullptr) {
  if (value.is_number_integer()) {
    const int64_t n = value.get<int64_t>();
    if (n >= 0 && n < kNumberOfRooms) {
      return static_cast<int>(n);
    }
    return std::nullopt;
  }
  if (!value.is_string()) {
    return std::nullopt;
  }
  std::string text = std::string(
      absl::StripAsciiWhitespace(value.get_ref<const std::string&>()));
  if (text.empty()) {
    return std::nullopt;
  }
  std::string hex = text;
  if (text.size() >= 2 && text[0] == '0' &&
      (text[1] == 'x' || text[1] == 'X')) {
    if (saw_0x_prefix != nullptr) {
      *saw_0x_prefix = true;
    }
    hex = text.substr(2);
  } else if (text[0] == '$') {
    hex = text.substr(1);
  } else {
    if (saw_0x_prefix != nullptr) {
      *saw_0x_prefix = false;
    }
  }
  if (hex.empty()) {
    return std::nullopt;
  }
  for (char c : hex) {
    if (!std::isxdigit(static_cast<unsigned char>(c))) {
      return std::nullopt;
    }
  }
  try {
    size_t used = 0;
    const long long parsed = std::stoll(hex, &used, 16);
    if (used != hex.size() || parsed < 0 || parsed >= kNumberOfRooms) {
      return std::nullopt;
    }
    return static_cast<int>(parsed);
  } catch (...) {
    return std::nullopt;
  }
}

std::filesystem::path MakeTempPath(const std::filesystem::path& target) {
  static std::atomic<uint64_t> seq{0};
  const uint64_t id = seq.fetch_add(1, std::memory_order_relaxed);
  return target.parent_path() /
         (target.filename().string() + ".yaze-tmp." + std::to_string(id));
}

absl::Status AtomicWriteString(const std::filesystem::path& path,
                               std::string_view contents) {
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::InternalError(
          absl::StrFormat("Could not create directory '%s': %s",
                          path.parent_path().string(), ec.message()));
    }
  }
  const std::filesystem::path tmp = MakeTempPath(path);
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::InternalError(
          absl::StrFormat("Could not open temp file '%s'", tmp.string()));
    }
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.flush();
    if (!out) {
      out.close();
      std::filesystem::remove(tmp, ec);
      return absl::InternalError(
          absl::StrFormat("Failed writing temp file '%s'", tmp.string()));
    }
  }
#if defined(_WIN32)
  if (!MoveFileExW(tmp.c_str(), path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::filesystem::remove(tmp, ec);
    return absl::InternalError(
        absl::StrFormat("Failed to replace '%s'", path.string()));
  }
#else
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    return absl::InternalError(absl::StrFormat("Failed to replace '%s': %s",
                                               path.string(), ec.message()));
  }
#endif
  return absl::OkStatus();
}

bool RoomPointsTo(const Room* candidate, int target_room_id) {
  if (candidate == nullptr) {
    return false;
  }
  for (int i = 0; i < 4; ++i) {
    if (candidate->staircase_room(i) == 0 &&
        candidate->staircase_destination_room(i) != target_room_id) {
      continue;
    }
    if (candidate->staircase_destination_room(i) == target_room_id &&
        candidate->staircase_room(i) != 0) {
      return true;
    }
  }
  return false;
}

}  // namespace

RoomStairAuditReport AuditRoomStairs(
    int room_id, const std::function<const Room*(int)>& room_lookup) {
  RoomStairAuditReport report;
  report.room_id = room_id;
  if (!room_lookup || room_id < 0 || room_id >= kNumberOfRooms) {
    return report;
  }

  const Room* room = room_lookup(room_id);
  if (room == nullptr) {
    return report;
  }

  for (const auto& obj : room->GetTileObjects()) {
    if (IsStairObjectId(obj.id_)) {
      ++report.stair_object_count;
    }
  }

  // Scan all rooms to discover incoming staircase references into `room_id`.
  for (int other_id = 0; other_id < kNumberOfRooms; ++other_id) {
    if (other_id == room_id) {
      continue;
    }
    const Room* other = room_lookup(other_id);
    if (other == nullptr) {
      continue;
    }
    if (RoomPointsTo(other, room_id)) {
      report.incoming_stair_rooms.push_back(other_id);
    }
  }

  // Collect outgoing destinations so we can identify unreciprocated incoming
  // candidates (e.g., Room $84 -> $86 while $86 points to stale $74).
  std::set<int> outgoing_dests;
  for (int i = 0; i < 4; ++i) {
    const uint8_t raw = room->staircase_room(i);
    if (raw != 0) {
      outgoing_dests.insert(room->staircase_destination_room(i));
    }
  }
  std::vector<int> unreciprocated_incoming;
  for (int inc : report.incoming_stair_rooms) {
    if (!outgoing_dests.contains(inc)) {
      unreciprocated_incoming.push_back(inc);
    }
  }

  for (int i = 0; i < 4; ++i) {
    RoomStairSlotAudit& slot = report.slots[static_cast<size_t>(i)];
    slot.slot_index = i;
    slot.raw_room_byte = room->staircase_room(i);
    slot.plane = room->staircase_plane(i);
    slot.destination_room = room->staircase_destination_room(i);
    slot.is_configured = (slot.raw_room_byte != 0);

    if (!slot.is_configured) {
      slot.note = "Unassigned (0x00)";
      continue;
    }

    ++report.configured_count;
    slot.destination_valid =
        (slot.destination_room >= 0 && slot.destination_room < kNumberOfRooms);
    slot.points_to_self = (slot.destination_room == room_id);

    if (!slot.destination_valid) {
      ++report.warning_count;
      slot.note = absl::StrFormat("Out-of-range destination 0x%03X",
                                  slot.destination_room);
      continue;
    }
    if (slot.points_to_self) {
      ++report.warning_count;
      slot.note = "Points to self (softlock risk)";
      if (unreciprocated_incoming.size() == 1) {
        slot.suggested_return_room = unreciprocated_incoming.front();
      }
      continue;
    }

    const Room* dest = room_lookup(slot.destination_room);
    if (dest != nullptr && RoomPointsTo(dest, room_id)) {
      slot.is_reciprocal = true;
      slot.note =
          absl::StrFormat("Reciprocal with $%03X", slot.destination_room);
    } else {
      ++report.warning_count;
      if (unreciprocated_incoming.size() == 1 &&
          (unreciprocated_incoming.front() >> 8) == (room_id >> 8)) {
        slot.suggested_return_room = unreciprocated_incoming.front();
        slot.note = absl::StrFormat(
            "One-way -> $%03X (incoming from $%03X has no return!)",
            slot.destination_room, *slot.suggested_return_room);
      } else {
        slot.note = absl::StrFormat("One-way ($%03X does not link back)",
                                    slot.destination_room);
      }
    }
  }

  return report;
}

RoomPitAuditReport AuditRoomPits(const Rom* rom, const Room& room) {
  RoomPitAuditReport report;
  report.room_id = room.id();
  report.raw_holewarp = room.holewarp();
  report.holewarp_destination_room = room.holewarp_destination_room();

  for (const auto& obj : room.GetTileObjects()) {
    if (IsPitObjectId(obj.id_)) {
      ++report.pit_object_count;
    }
  }
  if (room.has_custom_collision()) {
    for (uint8_t tile : room.custom_collision().tiles) {
      if (tile == 0x20) {
        ++report.custom_collision_pit_tiles;
      }
    }
  }

  if (rom != nullptr && rom->is_loaded()) {
    PitDamageTable table;
    // PitDamageTable::LoadFromRom takes non-const Rom* only for historical
    // signature compatibility; it strictly reads rom->vector().
    if (PitDamageTable::LoadFromRom(const_cast<Rom*>(rom), &table).ok()) {
      report.pit_table_loaded = true;
      report.in_pit_damage_table =
          table.Contains(static_cast<uint16_t>(room.id()));
    }
  }

  const bool has_pits =
      report.pit_object_count > 0 || report.custom_collision_pit_tiles > 0;
  if (!has_pits) {
    report.classification = RoomPitClassification::kNoPits;
    report.summary = report.in_pit_damage_table
                         ? "No pit objects (room listed in RoomsWithPitDamage)"
                         : "No pit objects or pit collision tiles";
    return report;
  }

  if (report.in_pit_damage_table) {
    report.classification = RoomPitClassification::kDamageReset;
    report.summary = absl::StrFormat(
        "Damage Pit (in RoomsWithPitDamage; %d obj / %d custom tiles)",
        report.pit_object_count, report.custom_collision_pit_tiles);
    return report;
  }

  const bool valid_hw = report.raw_holewarp != 0 &&
                        report.holewarp_destination_room >= 0 &&
                        report.holewarp_destination_room < kNumberOfRooms &&
                        report.holewarp_destination_room != room.id();
  if (valid_hw) {
    report.classification = RoomPitClassification::kHolewarpValid;
    report.summary = absl::StrFormat("Holewarp -> Room $%03X (%d pit obj)",
                                     report.holewarp_destination_room,
                                     report.pit_object_count);
  } else {
    report.classification = RoomPitClassification::kHolewarpRisk;
    report.summary = absl::StrFormat(
        "Pit Risk: not in RoomsWithPitDamage and holewarp=$%02X -> $%03X!",
        report.raw_holewarp, report.holewarp_destination_room);
  }
  return report;
}

int CountRoomCustomCollisionOverrides(const Room& room) {
  if (!room.has_custom_collision()) {
    return 0;
  }
  int count = 0;
  for (uint8_t tile : room.custom_collision().tiles) {
    if (tile != 0) {
      ++count;
    }
  }
  return count;
}

std::vector<std::filesystem::path> DungeonStyleManifest::DiscoverForProject(
    const std::filesystem::path& code_folder) {
  std::vector<std::filesystem::path> found;
  if (code_folder.empty()) {
    return found;
  }
  std::error_code ec;
  if (!std::filesystem::exists(code_folder, ec) ||
      !std::filesystem::is_directory(code_folder, ec)) {
    return found;
  }

  const std::array<std::filesystem::path, 3> roots = {
      code_folder / "Dungeons" / "Data",
      code_folder / "Data" / "dungeon",
      code_folder / "Data" / "dungeons",
  };
  for (const auto& root : roots) {
    if (!std::filesystem::exists(root, ec) ||
        !std::filesystem::is_directory(root, ec)) {
      continue;
    }
    auto it = std::filesystem::recursive_directory_iterator(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    for (; !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
      if (it.depth() > 3) {
        it.disable_recursion_pending();
        continue;
      }
      if (!it->is_regular_file(ec)) {
        continue;
      }
      const auto ext = it->path().extension().string();
      if (ext != ".json") {
        continue;
      }
      const auto fname = it->path().filename().string();
      if (fname == "wall_profiles.json" || fname == "styles.json") {
        found.push_back(it->path());
      }
    }
  }
  std::sort(found.begin(), found.end());
  found.erase(std::unique(found.begin(), found.end()), found.end());
  return found;
}

absl::StatusOr<DungeonStyleManifest> DungeonStyleManifest::Parse(
    std::string_view json_text) {
  ordered_json parsed;
  try {
    parsed = ordered_json::parse(json_text.begin(), json_text.end());
  } catch (const ordered_json::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid dungeon style manifest JSON: %s", e.what()));
  }
  if (!parsed.is_object()) {
    return absl::InvalidArgumentError(
        "Dungeon style manifest root must be a JSON object");
  }

  DungeonStyleManifest manifest;
  if (parsed.contains("profiles") && parsed["profiles"].is_array() &&
      parsed.contains("groups") && parsed["groups"].is_array()) {
    manifest.kind_ = Kind::kWallProfileGroups;
  } else if (parsed.contains("styles") && parsed["styles"].is_array()) {
    manifest.kind_ = Kind::kRoomStyles;
  } else {
    return absl::InvalidArgumentError(
        "Unrecognized manifest schema (expected 'profiles'+'groups' or "
        "'styles')");
  }

  manifest.root_ = std::move(parsed);
  manifest.RebuildIndexFromJson();
  manifest.dirty_ = false;
  return manifest;
}

absl::StatusOr<DungeonStyleManifest> DungeonStyleManifest::LoadFromFile(
    const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Could not open manifest file '%s'", path.string()));
  }
  const std::string bytes((std::istreambuf_iterator<char>(in)), {});
  auto manifest = Parse(bytes);
  if (!manifest.ok()) {
    return manifest.status();
  }
  manifest->source_path_ = path.string();
  return manifest;
}

std::string DungeonStyleManifest::Serialize() const {
  return root_.dump(2) + "\n";
}

absl::Status DungeonStyleManifest::SaveToFile(
    const std::filesystem::path& path) const {
  if (!loaded()) {
    return absl::FailedPreconditionError("No dungeon style manifest loaded");
  }
  return AtomicWriteString(path, Serialize());
}

void DungeonStyleManifest::RebuildIndexFromJson() {
  profiles_.clear();
  entries_.clear();
  description_.clear();
  uses_0x_prefix_ = (kind_ == Kind::kRoomStyles);
  bool saw_prefix_hint = false;

  if (root_.contains("description") && root_["description"].is_string()) {
    description_ = root_["description"].get<std::string>();
  } else if (root_.contains("_doc") && root_["_doc"].is_string()) {
    description_ = root_["_doc"].get<std::string>();
  }

  std::unordered_map<std::string, uint8_t> profile_name_to_id;
  if (kind_ == Kind::kWallProfileGroups) {
    for (const auto& item : root_["profiles"]) {
      if (!item.is_object()) {
        continue;
      }
      ProfileInfo info;
      if (item.contains("id") && item["id"].is_number_unsigned()) {
        info.id = static_cast<uint8_t>(item["id"].get<uint64_t>());
      }
      if (item.contains("name") && item["name"].is_string()) {
        info.name = item["name"].get<std::string>();
      }
      if (item.contains("kit") && item["kit"].is_string()) {
        info.kit = item["kit"].get<std::string>();
      }
      if (item.contains("words") && item["words"].is_string()) {
        info.words_file = item["words"].get<std::string>();
      }
      if (!info.name.empty()) {
        profile_name_to_id[info.name] = info.id;
      }
      profiles_.push_back(std::move(info));
    }

    for (const auto& grp : root_["groups"]) {
      if (!grp.is_object()) {
        continue;
      }
      GroupEntry entry;
      if (grp.contains("name") && grp["name"].is_string()) {
        entry.name = grp["name"].get<std::string>();
      }
      if (grp.contains("profile") && grp["profile"].is_string()) {
        entry.profile_name = grp["profile"].get<std::string>();
        auto it = profile_name_to_id.find(entry.profile_name);
        if (it != profile_name_to_id.end()) {
          entry.profile_id = it->second;
        }
      }
      if (grp.contains("world") && grp["world"].is_string()) {
        entry.world_filter = grp["world"].get<std::string>();
      }
      if (grp.contains("rooms") && grp["rooms"].is_array()) {
        for (const auto& r : grp["rooms"]) {
          bool pref = false;
          if (auto rid = ParseRoomIdJson(r, &pref); rid.has_value()) {
            if (!saw_prefix_hint) {
              uses_0x_prefix_ = pref;
              saw_prefix_hint = true;
            }
            entry.rooms.push_back(*rid);
          }
        }
      }
      entries_.push_back(std::move(entry));
    }
  } else if (kind_ == Kind::kRoomStyles) {
    uint8_t style_index = 1;
    for (const auto& st : root_["styles"]) {
      if (!st.is_object()) {
        ++style_index;
        continue;
      }
      GroupEntry entry;
      entry.profile_id = style_index++;
      if (st.contains("name") && st["name"].is_string()) {
        entry.name = st["name"].get<std::string>();
        entry.profile_name = entry.name;
      }
      if (st.contains("notes") && st["notes"].is_string()) {
        entry.notes = st["notes"].get<std::string>();
      }
      auto collect_list = [&](const char* key) {
        if (st.contains(key) && st[key].is_array()) {
          for (const auto& r : st[key]) {
            bool pref = true;
            if (auto rid = ParseRoomIdJson(r, &pref); rid.has_value()) {
              if (!saw_prefix_hint) {
                uses_0x_prefix_ = pref;
                saw_prefix_hint = true;
              }
              entry.rooms.push_back(*rid);
            }
          }
        }
      };
      collect_list("rooms");
      collect_list("more_rooms");
      entries_.push_back(std::move(entry));
    }
  }
}

std::string DungeonStyleManifest::FormatRoomId(int room_id) const {
  if (uses_0x_prefix_) {
    return absl::StrFormat("0x%03X", room_id);
  }
  return absl::StrFormat("%03X", room_id);
}

std::optional<std::string> DungeonStyleManifest::ProfileNameForId(
    uint8_t profile_id) const {
  if (profile_id == 0) {
    return std::nullopt;
  }
  for (const auto& p : profiles_) {
    if (p.id == profile_id && !p.name.empty()) {
      return p.name;
    }
  }
  return std::nullopt;
}

std::optional<DungeonStyleManifest::RoomAssignment>
DungeonStyleManifest::FindRoomAssignment(int room_id) const {
  if (!loaded() || room_id < 0 || room_id >= kNumberOfRooms) {
    return std::nullopt;
  }
  for (const auto& entry : entries_) {
    if (std::find(entry.rooms.begin(), entry.rooms.end(), room_id) !=
        entry.rooms.end()) {
      RoomAssignment result;
      result.group_or_style = entry.name;
      result.profile_name = entry.profile_name;
      result.profile_id = entry.profile_id;
      return result;
    }
  }
  return std::nullopt;
}

absl::Status DungeonStyleManifest::AssignRoom(int room_id,
                                              std::string_view target_name) {
  if (!loaded()) {
    return absl::FailedPreconditionError("No dungeon style manifest loaded");
  }
  if (room_id < 0 || room_id >= kNumberOfRooms) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Room ID 0x%03X out of range", room_id));
  }

  const char* array_key =
      (kind_ == Kind::kWallProfileGroups) ? "groups" : "styles";
  ordered_json& arr = root_[array_key];

  // Validate target exists before mutating anything.
  int target_index = -1;
  if (!target_name.empty()) {
    for (size_t i = 0; i < arr.size(); ++i) {
      if (arr[i].is_object() && arr[i].contains("name") &&
          arr[i]["name"].is_string() &&
          arr[i]["name"].get<std::string>() == target_name) {
        target_index = static_cast<int>(i);
        break;
      }
    }
    if (target_index < 0) {
      return absl::NotFoundError(
          absl::StrFormat("Unknown style/group '%s'", target_name));
    }
  }

  auto erase_room_from = [&](ordered_json& obj, const char* list_key) {
    if (!obj.contains(list_key) || !obj[list_key].is_array()) {
      return false;
    }
    ordered_json filtered = ordered_json::array();
    bool removed = false;
    for (const auto& item : obj[list_key]) {
      auto parsed = ParseRoomIdJson(item);
      if (parsed.has_value() && *parsed == room_id) {
        removed = true;
        continue;
      }
      filtered.push_back(item);
    }
    if (removed) {
      obj[list_key] = std::move(filtered);
    }
    return removed;
  };

  bool changed = false;
  for (size_t i = 0; i < arr.size(); ++i) {
    if (!arr[i].is_object()) {
      continue;
    }
    if (static_cast<int>(i) == target_index) {
      continue;
    }
    if (erase_room_from(arr[i], "rooms")) {
      changed = true;
    }
    if (kind_ == Kind::kRoomStyles && erase_room_from(arr[i], "more_rooms")) {
      changed = true;
    }
  }

  if (target_index >= 0) {
    ordered_json& target_obj = arr[static_cast<size_t>(target_index)];
    bool already_present = false;
    auto check_list = [&](const char* key) {
      if (!target_obj.contains(key) || !target_obj[key].is_array()) {
        return;
      }
      for (const auto& item : target_obj[key]) {
        if (auto parsed = ParseRoomIdJson(item);
            parsed.has_value() && *parsed == room_id) {
          already_present = true;
        }
      }
    };
    check_list("rooms");
    if (kind_ == Kind::kRoomStyles) {
      check_list("more_rooms");
    }
    if (!already_present) {
      if (!target_obj.contains("rooms") || !target_obj["rooms"].is_array()) {
        target_obj["rooms"] = ordered_json::array();
      }
      target_obj["rooms"].push_back(FormatRoomId(room_id));
      changed = true;
    }
  }

  if (changed) {
    dirty_ = true;
    RebuildIndexFromJson();
  }
  return absl::OkStatus();
}

}  // namespace yaze::zelda3
