#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_DIAGNOSTICS_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_DIAGNOSTICS_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "nlohmann/json.hpp"
#include "zelda3/dungeon/room.h"

namespace yaze {
class Rom;
}

namespace yaze::zelda3 {

struct RoomLinkFacts;

// What reads each header stair slot of a room, from the same link rules as
// the connected room graph. A nonzero byte that nothing reads is unused, not a
// broken stair.
enum class RoomStairSlotUse : uint8_t {
  kUnknown = 0,     // Not classified; audited as a stair.
  kStair,           // A stair object uses it (staircase replay).
  kStairEstimated,  // A stair object uses it by placement order only.
  kTeleportDoor,    // An east or west teleport door reads slot 3 or 4.
  kWarpTag,         // A project warp tag reads it as a quadrant slot.
  kUnused,          // Nothing in the room reads it.
};
using RoomStairSlotUses = std::array<RoomStairSlotUse, 4>;

// Result of classifying a room's 4 header stair slots. When `uses` is empty,
// `error` explains why classification could not run (for example, a D4 water
// room that requires an explicit runtime water state).
struct RoomStairSlotUsesResolution {
  std::optional<RoomStairSlotUses> uses;
  std::string error;

  RoomStairSlotUsesResolution() = default;
  RoomStairSlotUsesResolution(std::nullopt_t) {}
  RoomStairSlotUsesResolution(RoomStairSlotUses resolved_uses)
      : uses(resolved_uses) {}
  RoomStairSlotUsesResolution(std::optional<RoomStairSlotUses> resolved_uses,
                              std::string reason = "")
      : uses(resolved_uses), error(std::move(reason)) {}

  static RoomStairSlotUsesResolution Unclassified(std::string reason) {
    return RoomStairSlotUsesResolution(std::nullopt, std::move(reason));
  }
};

struct UnclassifiedIncomingRoom {
  int room_id = -1;
  std::string reason;

  bool operator==(const UnclassifiedIncomingRoom&) const = default;
};

struct RoomStairSlotAudit {
  int slot_index = 0;              // 0..3
  uint8_t raw_room_byte = 0;       // Room header byte
  int destination_room = 0;        // Resolved room ID (incl. high byte)
  uint8_t plane = 0;               // Staircase plane byte
  bool is_configured = false;      // Non-zero raw byte or valid target
  bool destination_valid = false;  // Target room exists in [0, kNumberOfRooms)
  bool points_to_self = false;
  bool is_reciprocal = false;  // Target has a stair pointing back here
  RoomStairSlotUse use = RoomStairSlotUse::kUnknown;
  // Offered only for a slot a stair is known to use; never for an unused,
  // door or warp-tag slot, or one assigned by placement order.
  std::optional<int> suggested_return_room;
  std::string note;
};

struct RoomStairAuditReport {
  int room_id = -1;
  std::array<RoomStairSlotAudit, 4> slots{};
  std::vector<int> incoming_stair_rooms;
  // Other rooms whose header targets `room_id`, but whose stair slots could not
  // be classified (e.g. runtime water-state rooms). Excluded from
  // `incoming_stair_rooms` and Fix targets; any entry without a return slot
  // also withholds Fix suggestions.
  std::vector<UnclassifiedIncomingRoom> incoming_unclassified_rooms;
  int configured_count = 0;
  int unused_count = 0;  // Configured slots nothing in the room reads.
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

class ProjectWallKitResolver;

struct RoomConstructionFinding {
  std::string id;
  std::string message;
  int x = 0;
  int y = 0;
};

// Reviews the current object vector in encoded draw order. Coordinates are
// Tile8 units. Findings are advisory and never edit room or ROM data.
std::vector<RoomConstructionFinding> ReviewRoomConstruction(
    Rom& rom, const Room& room,
    const ProjectWallKitResolver* project_kits = nullptr);

// Said wherever a review ran without an earlier version of the room, so that a
// clean result is not read as covering this comparison.
inline constexpr char kPreviousVersionNotComparedNote[] =
    "Not compared with an earlier version. New ceilings or floors over walls "
    "were not checked.";

// Reports each ceiling ($060, $0C0) or floor ($0C4-$0C7) that is now the last
// cover on a wall cell the previous version left uncovered. Cells that were
// already covered, or that a later wall repaints, are not reported. Only the
// room's own objects are compared, not its fixed layout or doors. Returns an
// error, not a clean result, when either version cannot be traced.
absl::StatusOr<std::vector<RoomConstructionFinding>> ReviewNewWallCovers(
    Rom& rom, const Room& room, const ProjectWallKitResolver* project_kits,
    Rom& previous_rom, const Room& previous,
    const ProjectWallKitResolver* previous_kits);

// Returns true for ALTTP staircase room objects: the 15 inter-room header
// stairs ($06B0: 0x12D-0x12F, 0x138-0x13B, 0xF9E-0xFA1, 0xFA6-0xFA9) and the
// 10 intra-room auto/water-hop stairs ($06B8/$06EC: 0x130-0x133, 0x135-0x136,
// 0xF9B-0xF9D, 0xFB3).
bool IsStairObjectId(int16_t id);

// Classifies each header stair slot of `facts` (CollectRoomLinkFacts).
RoomStairSlotUses ClassifyRoomStairSlots(
    const RoomLinkFacts& facts, const std::set<uint8_t>& warp_tag_ids = {},
    int room_count = 0x128);

using RoomStairSlotUsesLookup = std::function<RoomStairSlotUsesResolution(int)>;

// Audits a room's 4 staircase destination slots against target reciprocity and
// incoming stairs from all other rooms in the dungeon room table. With
// `slot_uses`, unused, teleport-door and warp-tag slots are described but not
// counted as warnings. With `slot_uses_lookup`, candidate source rooms (whose
// header has a nonzero byte targeting `room_id`) are classified by the same
// rule so unused, teleport-door and warp-tag slots in other rooms are skipped
// for incoming stairs and reciprocity. Source rooms that `slot_uses_lookup`
// cannot classify are listed in `incoming_unclassified_rooms` and excluded from
// `incoming_stair_rooms` and Fix targets; any unclassified incoming source
// without a return slot also withholds Fix suggestions. When `slot_uses_lookup`
// is empty, every configured slot in other rooms is audited as a stair.
RoomStairAuditReport AuditRoomStairs(
    int room_id, const std::function<const Room*(int)>& room_lookup,
    const RoomStairSlotUses* slot_uses = nullptr,
    const RoomStairSlotUsesLookup& slot_uses_lookup = {});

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

  // Registers a new profile (and optional room group) into a
  // kWallProfileGroups manifest. Returns the assigned 1-based profile ID.
  absl::StatusOr<uint8_t> AddProfile(
      std::string_view name, std::string_view words_file,
      std::string_view kit_name = "",
      std::optional<int> initial_room = std::nullopt);

  // Creates a new room group bound to an existing profile in a
  // kWallProfileGroups manifest and optionally assigns `initial_room`.
  absl::Status CreateGroupForProfile(
      std::string_view group_name, std::string_view profile_name,
      std::optional<int> initial_room = std::nullopt);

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

// Describes the 2D tile grid dimensions & word storage order for a wall class.
struct WallClassGridLayout {
  int cols = 1;
  int rows = 1;
  bool column_major = true;
  const char* role_group = "Other";
  const char* label = "Wall Class";
};

// Returns the ALTTP tile-matrix geometry for a wall-profile object class ID
// (e.g., $001-$004 = 2x4 col-major, $061-$064 = 4x2 row-major, $100-$10F =
// 4x4 col-major, $009-$014 = 1x5 col-major, $03A/$03B/$076/$077/$081/$082 =
// 2x6 or 3x4).
WallClassGridLayout DescribeWallClassGrid(uint16_t class_id, size_t word_count);

// Generic JSON loader/editor/saver for per-profile wall tile-word files
// (`*.words.json`: {"profile": "...", "classes": {"100": ["$1453", ...]}}).
// Preserves unknown metadata fields verbatim on save.
class DungeonWallWordsFile {
 public:
  static std::vector<std::filesystem::path> DiscoverForProject(
      const std::filesystem::path& code_folder);

  static absl::StatusOr<DungeonWallWordsFile> Parse(std::string_view json_text);
  static absl::StatusOr<DungeonWallWordsFile> LoadFromFile(
      const std::filesystem::path& path);

  absl::Status SaveToFile(const std::filesystem::path& path) const;
  std::string Serialize() const;

  bool loaded() const { return loaded_; }
  bool dirty() const { return dirty_; }
  void ClearDirty() { dirty_ = false; }
  const std::string& profile_name() const { return profile_name_; }
  const std::string& note() const { return note_; }
  const std::string& source_path() const { return source_path_; }
  const std::map<uint16_t, std::vector<uint16_t>>& classes() const {
    return classes_;
  }

  const std::vector<uint16_t>* FindClass(uint16_t class_id) const;
  absl::Status SetWord(uint16_t class_id, size_t word_index, uint16_t word);
  absl::Status SetClassWords(uint16_t class_id,
                             const std::vector<uint16_t>& words);
  absl::Status CopyClass(uint16_t src_class, uint16_t dst_class);
  absl::Status SwapClasses(uint16_t class_a, uint16_t class_b);

  // Swaps outer ($100-$103 or $108-$10B) and inner ($104-$107 or $10C-$10F)
  // corner quads in one operation.
  absl::Status SwapOuterAndInnerCorners(bool lower_tier = false);

  // Given a 4x4 NW corner class ($100, $104, $108, or $10C), derives exact
  // V-flipped SW (+1), H-flipped NE (+2), and HV-flipped SE (+3) classes.
  absl::Status DeriveCornerQuadFromNw(uint16_t nw_class);

  // Given a 4x2 West wall class ($061 or $063), derives H-flipped East (+1).
  absl::Status DeriveEastFromWest(uint16_t west_class);

  // Given a 5-word NW diagonal class ($009, $00D, or $011), derives SW/NE/SE.
  absl::Status DeriveDiagQuadFromNw(uint16_t nw_diag_class);

 private:
  void SyncClassToJson(uint16_t class_id);

  bool loaded_ = false;
  bool dirty_ = false;
  std::string profile_name_;
  std::string note_;
  std::string source_path_;
  nlohmann::ordered_json root_;
  std::map<uint16_t, std::vector<uint16_t>> classes_;
};

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_DIAGNOSTICS_H_
