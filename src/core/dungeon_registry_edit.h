#ifndef YAZE_CORE_DUNGEON_REGISTRY_EDIT_H_
#define YAZE_CORE_DUNGEON_REGISTRY_EDIT_H_

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::core {

// Edits to a project's dungeon list (Docs/Dev/Planning/dungeons.json).
//
// The plans work on the raw file, not on HackManifest's ProjectRegistry: the
// registry drops fields other tools read, and a save must keep them.
//
// A connection listed under a dungeon always joins two of its own rooms. When
// an edit splits one, it moves to the top-level "_parked" object and comes
// back once both rooms share a dungeon again, so moving a wing one room at a
// time loses nothing.

// Header facts for a room the list has never described.
struct DungeonRegistryRoomFacts {
  std::string name;
  int palette = 0;
  int blockset = 0;
  int spriteset = 0;
  int tag1 = 0;
  int tag2 = 0;
};

struct NewDungeon {
  std::string id;    // Short code, e.g. "CRYPT".
  std::string name;  // e.g. "Church Crypt".
};

struct DungeonRegistryEdit {
  std::string before;
  std::string after;
  std::string from_dungeon;  // Names; empty when unassigned.
  std::string to_dungeon;
  int parked = 0;    // Connections set aside because they now cross dungeons.
  int restored = 0;  // Parked connections that came back.
  bool changed() const { return before != after; }
};

// Moves `room_id` to the dungeon with `dungeon_id`, or to none when empty.
// With `create`, adds that dungeon first and ignores `dungeon_id`.
absl::StatusOr<DungeonRegistryEdit> PlanDungeonRoomAssignment(
    std::string_view contents, int room_id, std::string_view dungeon_id,
    const DungeonRegistryRoomFacts& facts,
    const std::optional<NewDungeon>& create = std::nullopt);

// Room contents moved between two numbers: names, types and dungeons follow
// them. Entrances, doors and arrivals belong to the number and stay put.
absl::StatusOr<DungeonRegistryEdit> PlanDungeonRoomSwap(
    std::string_view contents, int first, int second);

// Names of `features` lists that mention the room ("D4 water_fill"). Edits
// leave these lists alone, so reviews show what still points at the number.
std::vector<std::string> DungeonFeaturesNamingRoom(std::string_view contents,
                                                   int room_id);

absl::StatusOr<std::string> ReadDungeonRegistry(
    const std::filesystem::path& path);

// Atomically replaces the file, only while it still holds `expected`.
absl::Status PublishDungeonRegistry(const std::filesystem::path& path,
                                    std::string_view expected,
                                    std::string_view replacement);

}  // namespace yaze::core

#endif  // YAZE_CORE_DUNGEON_REGISTRY_EDIT_H_
