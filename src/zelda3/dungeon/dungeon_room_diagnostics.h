#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_DIAGNOSTICS_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_DIAGNOSTICS_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "nlohmann/json.hpp"
#include "zelda3/dungeon/room.h"

namespace yaze {
class Rom;
}

namespace yaze::zelda3 {

struct RoomStairSlotAudit {
  int slot_index = 0;              // 0..3
  uint8_t raw_room_byte = 0;       // Room header byte
  int destination_room = 0;        // Resolved room ID (incl. high byte)
  uint8_t plane = 0;               // Staircase plane byte
  bool is_configured = false;      // Non-zero raw byte or valid target
  bool destination_valid = false;  // Target room exists in [0, kNumberOfRooms)
  bool points_to_self = false;
  bool is_reciprocal = false;  // Target has a stair pointing back here
  std::optional<int> suggested_return_room;
  std::string note;
};

struct RoomStairAuditReport {
  int room_id = -1;
  std::array<RoomStairSlotAudit, 4> slots{};
  std::vector<int> incoming_stair_rooms;
  int configured_count = 0;
  int warning_count = 0;
  int stair_object_count = 0;
};

enum class RoomPitClassification : uint8_t {
  kNoPits = 0,
  kDamageReset = 1,
  kHolewarpValid = 2,
  kHolewarpRisk = 3,
};

struct RoomPitAuditReport {
  int room_id = -1;
  RoomPitClassification classification = RoomPitClassification::kNoPits;
  int pit_object_count = 0;
  int custom_collision_pit_tiles = 0;
  bool in_pit_damage_table = false;
  bool pit_table_loaded = false;
  uint8_t raw_holewarp = 0;
  int holewarp_destination_room = 0;
  std::string summary;
};

// Audits a room's 4 staircase destination slots against target reciprocity and
// incoming stairs from all other rooms in the dungeon room table.
RoomStairAuditReport AuditRoomStairs(
    int room_id, const std::function<const Room*(int)>& room_lookup);

// Audits a room's pit objects, custom-collision pit tiles, RoomsWithPitDamage
// membership, and holewarp destination safety.
RoomPitAuditReport AuditRoomPits(const Rom* rom, const Room& room);

// Counts non-zero tile overrides in a room's custom collision map.
int CountRoomCustomCollisionOverrides(const Room& room);

// Generic JSON manifest loader/editor/saver supporting two declarative project
// dungeon styling schemas without hardcoding any hack-specific names:
//   1. Wall-profile groups: {"profiles": [{"id", "name", ...}],
//                            "groups": [{"name", "profile", "rooms": [...]}]}
//   2. Room style kits:     {"styles": [{"name", "notes", "rooms": [...],
//                                        "more_rooms": [...]}]}
// Unknown keys in the underlying JSON document are preserved verbatim on save.
class DungeonStyleManifest {
 public:
  enum class Kind : uint8_t {
    kNone = 0,
    kWallProfileGroups = 1,
    kRoomStyles = 2,
  };

  struct ProfileInfo {
    uint8_t id = 0;
    std::string name;
    std::string kit;
    std::string words_file;
  };

  struct GroupEntry {
    std::string name;
    std::string profile_name;
    uint8_t profile_id = 0;
    std::string notes;
    std::string world_filter;
    std::vector<int> rooms;
  };

  struct RoomAssignment {
    std::string group_or_style;
    std::string profile_name;
    uint8_t profile_id = 0;
    bool from_secondary_list = false;
  };

  // Generically scans a project code folder (depth <= 3 under common data
  // subdirectories) for candidate style or wall-profile JSON manifests.
  static std::vector<std::filesystem::path> DiscoverForProject(
      const std::filesystem::path& code_folder);

  static absl::StatusOr<DungeonStyleManifest> Parse(std::string_view json_text);
  static absl::StatusOr<DungeonStyleManifest> LoadFromFile(
      const std::filesystem::path& path);

  absl::Status SaveToFile(const std::filesystem::path& path) const;
  std::string Serialize() const;

  Kind kind() const { return kind_; }
  bool loaded() const { return kind_ != Kind::kNone; }
  bool dirty() const { return dirty_; }
  void ClearDirty() { dirty_ = false; }
  const std::string& source_path() const { return source_path_; }
  const std::string& description() const { return description_; }

  const std::vector<ProfileInfo>& profiles() const { return profiles_; }
  const std::vector<GroupEntry>& entries() const { return entries_; }

  // Returns human-readable name for a 1-based compiled WKPM profile ID if
  // present in the manifest's "profiles" array.
  std::optional<std::string> ProfileNameForId(uint8_t profile_id) const;

  // Finds the group/style currently claiming `room_id`, if any.
  std::optional<RoomAssignment> FindRoomAssignment(int room_id) const;

  // Reassigns `room_id` to `target_name` (removing it from any previous entry),
  // or unassigns it when `target_name` is empty. Preserves the manifest's
  // existing room-ID hex formatting convention ("0x00C" vs "00C").
  absl::Status AssignRoom(int room_id, std::string_view target_name);

 private:
  void RebuildIndexFromJson();
  std::string FormatRoomId(int room_id) const;

  Kind kind_ = Kind::kNone;
  bool dirty_ = false;
  bool uses_0x_prefix_ = true;
  std::string source_path_;
  std::string description_;
  nlohmann::ordered_json root_;
  std::vector<ProfileInfo> profiles_;
  std::vector<GroupEntry> entries_;
};

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_DIAGNOSTICS_H_
