#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_OWNERSHIP_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_OWNERSHIP_H_

#include <cstdlib>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "zelda3/dungeon/room_links.h"

// What a room swap or a new dungeon owner does to the rooms around it.
namespace yaze::editor::room_ownership {

inline constexpr size_t kListed = 4;

inline std::string JoinLimited(const std::vector<std::string>& parts) {
  std::string text;
  for (size_t i = 0; i < parts.size() && i < kListed; ++i)
    text += (i ? ", " : "") + parts[i];
  if (parts.size() > kListed)
    text += absl::StrFormat(", +%zu more", parts.size() - kListed);
  return text;
}

// Same rule CollectRoomLinks uses for a mutual door.
inline bool HasPartnerDoor(const zelda3::RoomLinkFacts::Door& door,
                           const zelda3::RoomLinkFacts* neighbor) {
  if (!neighbor)
    return false;
  for (const auto& back : neighbor->doors) {
    if (back.outer &&
        (back.role == zelda3::RoomDoorRole::kNeighbor ||
         back.role == zelda3::RoomDoorRole::kTeleport) &&
        back.direction == (door.direction ^ 1) &&
        std::abs(back.along - door.along) <= 3)
      return true;
  }
  return false;
}

// Doors that open onto a matching door now and won't after `first` and
// `second` trade contents, as "$025 east". Named by room number after the
// swap, since doors lead to whatever sits next to that number.
inline std::vector<std::string> DoorsLeftUnmatched(
    int first, int second, const zelda3::RoomLinkFactsLookup& facts,
    int room_count) {
  static constexpr const char* kSides[] = {"north", "south", "west", "east"};
  const auto content = [&](int id) {
    return id == first ? second : id == second ? first : id;
  };
  std::vector<std::string> lost;
  std::set<std::pair<int, int>> seen;
  const auto check = [&](int room) {
    const auto* moved = facts(content(room));
    if (!moved)
      return;
    for (const auto& door : moved->doors) {
      if (!door.outer || door.role != zelda3::RoomDoorRole::kNeighbor ||
          door.direction < 0 || door.direction > 3)
        continue;
      const int before = zelda3::DungeonNeighborRoom(
          content(room), door.direction, room_count);
      const int after =
          zelda3::DungeonNeighborRoom(room, door.direction, room_count);
      if (before < 0 || !HasPartnerDoor(door, facts(before)))
        continue;
      if (after >= 0 && HasPartnerDoor(door, facts(content(after))))
        continue;
      if (seen.emplace(room, door.direction).second)
        lost.push_back(
            absl::StrFormat("$%03X %s", room, kSides[door.direction]));
    }
  };
  std::set<int> rooms = {first, second};
  for (const int id : {first, second}) {
    for (int direction = 0; direction < 4; ++direction) {
      const int next = zelda3::DungeonNeighborRoom(id, direction, room_count);
      if (next >= 0)
        rooms.insert(next);
    }
  }
  for (const int room : rooms)
    check(room);
  return lost;
}

// Rooms joined to `room_id` by a usable door, stair or fall whose owner
// differs from `owner_id` (empty = no dungeon), as "$026 (D6 Goron Mines)".
inline std::vector<std::string> LinksAcrossDungeons(
    int room_id, const std::string& owner_id,
    const project::YazeProject* project,
    const zelda3::RoomLinkFactsLookup& facts, int room_count) {
  std::set<int> joined;
  for (const auto& link :
       zelda3::CollectRoomLinks(room_id, facts, {}, room_count)) {
    if (link.strong && link.to >= 0 && link.to != room_id)
      joined.insert(link.to);
  }
  std::vector<std::string> crossing;
  for (const int other : joined) {
    const auto* dungeon =
        dungeon_project_labels::FindDungeonForRoom(project, other);
    if (!dungeon || dungeon->id == owner_id)
      continue;
    crossing.push_back(
        absl::StrFormat("$%03X (%s)", other,
                        dungeon_project_labels::FormatDungeonName(*dungeon)));
  }
  return crossing;
}

}  // namespace yaze::editor::room_ownership

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_ROOM_OWNERSHIP_H_
