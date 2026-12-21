#include "zelda3/dungeon/room_default_entrance.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_spawn_point.h"
#include "zelda3/dungeon/overworld_entrance_context.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/screen/dungeon_map.h"

namespace yaze::zelda3 {
namespace {

constexpr uint8_t kEmptyMapRoom = 0x0F;

}  // namespace

const char* RoomEntranceSourceName(RoomEntranceSource source) {
  switch (source) {
    case RoomEntranceSource::kNone:
      return "none";
    case RoomEntranceSource::kDirect:
      return "direct";
    case RoomEntranceSource::kDungeonMap:
      return "dungeon_map";
    case RoomEntranceSource::kNeighbour:
      return "neighbour";
  }
  return "none";
}

int SelectRoomEntranceCandidate(
    const std::vector<RoomEntranceCandidate>& candidates,
    uint8_t header_blockset) {
  for (size_t i = 0; i < candidates.size(); ++i) {
    if (candidates[i].main_blockset == header_blockset) {
      return static_cast<int>(i);
    }
  }
  return candidates.empty() ? -1 : 0;
}

int DungeonBackgroundPaletteOffset(uint8_t main_blockset,
                                   int destination_slot) {
  if (destination_slot < 0 || destination_slot >= 8)
    return 0;
  const int runtime_slot = 7 - destination_slot;
  const bool right = main_blockset < 0x20
                         ? runtime_slot >= 4
                         : runtime_slot == 2 || runtime_slot == 3 ||
                               runtime_slot == 4 || runtime_slot == 7;
  return right ? 8 : 0;
}

RoomMainBlocksetResolution ResolveRoomMainBlockset(
    int room_id, uint8_t header_blockset, uint8_t requested_main_blockset,
    const GameData& game_data) {
  const auto valid = [&game_data](uint8_t group) {
    return group != 0xFF && group < game_data.main_blockset_ids.size();
  };
  if (valid(requested_main_blockset)) {
    return {requested_main_blockset, RoomMainBlocksetSource::kExplicitPreview};
  }
  if (room_id >= 0 &&
      room_id < static_cast<int>(game_data.room_default_entrances.size())) {
    const auto& entrance = game_data.room_default_entrances[room_id];
    if (valid(entrance.main_blockset)) {
      return {entrance.main_blockset,
              entrance.source == RoomEntranceSource::kDirect
                  ? RoomMainBlocksetSource::kDirectDefault
                  : RoomMainBlocksetSource::kInferredDefault};
    }
  }
  if (valid(header_blockset)) {
    return {header_blockset, RoomMainBlocksetSource::kHeaderFallback};
  }
  return {0, RoomMainBlocksetSource::kZeroFallback};
}

absl::StatusOr<EntrancePlacementMaps> ReadEntrancePlacementMaps(Rom& rom) {
  ASSIGN_OR_RETURN(auto entrances, LoadEntrances(&rom));
  ASSIGN_OR_RETURN(auto holes, LoadHoles(&rom));
  EntrancePlacementMaps maps;
  for (const auto* list : {&entrances, &holes})
    for (const auto& row : *list)
      if (!row.deleted)
        maps[row.entrance_id_].insert(row.map_id_);
  return maps;
}

RoomReachingWorlds ResolveRoomReachingWorlds(
    const RoomDefaultEntrance& default_entrance,
    const EntrancePlacementMaps& placements) {
  RoomReachingWorlds result;
  std::set<int> candidate_ids;
  if (!default_entrance.candidates.empty()) {
    for (const auto& candidate : default_entrance.candidates) {
      if (candidate.entrance_id >= 0) {
        candidate_ids.insert(candidate.entrance_id);
      }
    }
  } else if (default_entrance.entrance_id >= 0) {
    candidate_ids.insert(default_entrance.entrance_id);
  }

  std::set<int> maps;
  std::set<uint8_t> worlds;
  for (int id : candidate_ids) {
    const auto it = placements.find(id);
    if (it == placements.end() || it->second.empty()) {
      continue;
    }
    result.entrance_ids.push_back(id);
    for (int map_id : it->second) {
      maps.insert(map_id);
      if (map_id >= 0 && map_id < kDarkWorldMapIdStart) {
        worlds.insert(0x00);
      } else if (map_id >= kDarkWorldMapIdStart &&
                 map_id < kSpecialWorldMapIdStart) {
        worlds.insert(0x40);
      } else {
        result.has_unknown_world = true;
      }
    }
  }
  result.overworld_maps.assign(maps.begin(), maps.end());
  result.worlds.assign(worlds.begin(), worlds.end());
  return result;
}

std::vector<RoomDefaultEntrance> ComputeRoomDefaultEntrances(Rom& rom) {
  const int room_count =
      rom.is_loaded() ? ResolveRoomCount(rom.vector()) : kNumberOfRooms;
  std::vector<RoomDefaultEntrance> result(room_count);
  if (!rom.is_loaded()) {
    return result;
  }
  const auto layout =
      ResolveEntranceLayout(rom.vector(), EntranceLayoutAccess::kInspect);
  if (!layout.ok()) {
    // Do not infer defaults from the populated but inactive legacy tables.
    return result;
  }

  struct EntranceInfo {
    int id;
    int room;
    uint8_t main_blockset;
    uint8_t dungeon_id;
  };
  std::vector<EntranceInfo> entrances;
  const int entrance_count = ActiveRegularEntranceCount(*layout);
  entrances.reserve(entrance_count);
  for (int id = 0; id < entrance_count; ++id) {
    RoomEntrance entrance(&rom, static_cast<uint8_t>(id), false);
    if (!entrance.load_status().ok()) {
      continue;
    }
    entrances.push_back(
        {id, entrance.room_, entrance.blockset_, entrance.dungeon_id_});
  }

  const auto placements = ReadEntrancePlacementMaps(rom);
  auto placed = [&](int id) {
    return placements.ok() && placements->contains(id);
  };
  // Prefer a placed direct entrance when multiple records point here.
  for (const EntranceInfo& entrance : entrances) {
    if (entrance.room < 0 || entrance.room >= room_count) {
      continue;
    }
    RoomDefaultEntrance& slot = result[static_cast<size_t>(entrance.room)];
    if (slot.source == RoomEntranceSource::kNone ||
        (!placed(slot.entrance_id) && placed(entrance.id))) {
      slot.entrance_id = entrance.id;
      slot.main_blockset = entrance.main_blockset;
      slot.source = RoomEntranceSource::kDirect;
    }
    slot.candidates.push_back({entrance.id, entrance.main_blockset});
  }

  // 2. Pause-menu dungeon maps.
  std::map<int, std::vector<RoomEntranceCandidate>> map_candidates;
  DungeonMapLabels labels;
  auto maps = LoadDungeonMaps(rom, labels);
  if (maps.ok()) {
    for (const DungeonMap& map : *maps) {
      std::set<int> rooms;
      for (const auto& floor : map.floor_rooms) {
        for (uint8_t room : floor) {
          if (room != kEmptyMapRoom) {
            rooms.insert(room);
          }
        }
      }
      // The map's dungeon ID: the most common one among entrances that lead
      // straight into its rooms. Other entrances can share the ID without
      // being part of this map, so they never represent it.
      std::map<uint8_t, int> votes;
      for (const EntranceInfo& entrance : entrances) {
        if (rooms.contains(entrance.room) && entrance.dungeon_id != 0xFF) {
          ++votes[entrance.dungeon_id];
        }
      }
      if (votes.empty()) {
        continue;
      }
      uint8_t dungeon_id = votes.begin()->first;
      for (const auto& [id, count] : votes) {
        if (count > votes[dungeon_id]) {
          dungeon_id = id;
        }
      }
      for (int room : rooms) {
        auto& candidates = map_candidates[room];
        for (const EntranceInfo& entrance : entrances) {
          if (entrance.dungeon_id != dungeon_id ||
              !rooms.contains(entrance.room)) {
            continue;
          }
          const bool known = std::any_of(
              candidates.begin(), candidates.end(), [&](const auto& candidate) {
                return candidate.entrance_id == entrance.id;
              });
          if (!known) {
            candidates.push_back({entrance.id, entrance.main_blockset});
          }
        }
      }
    }
  }
  for (auto& [room, candidates] : map_candidates) {
    RoomDefaultEntrance& slot = result[static_cast<size_t>(room)];
    if (slot.source != RoomEntranceSource::kNone && placed(slot.entrance_id))
      continue;
    auto eligible = candidates;
    std::erase_if(eligible, [&](const auto& candidate) {
      return !placed(candidate.entrance_id);
    });
    if (eligible.empty() && slot.source != RoomEntranceSource::kNone)
      continue;
    if (eligible.empty())
      eligible = candidates;
    if (eligible.empty()) {
      continue;
    }
    const uint8_t first_blockset = eligible.front().main_blockset;
    const bool same_blockset =
        std::all_of(eligible.begin(), eligible.end(),
                    [first_blockset](const auto& candidate) {
                      return candidate.main_blockset == first_blockset;
                    });
    // The header is read only when it can change the outcome.
    const uint8_t header_blockset =
        same_blockset ? eligible.front().main_blockset
                      : LoadRoomHeaderFromRom(&rom, room).blockset();
    const auto& chosen =
        eligible[SelectRoomEntranceCandidate(eligible, header_blockset)];
    slot.entrance_id = chosen.entrance_id;
    slot.main_blockset = chosen.main_blockset;
    slot.source = RoomEntranceSource::kDungeonMap;
    for (const auto& row : candidates)
      if (std::none_of(slot.candidates.begin(), slot.candidates.end(),
                       [&](const auto& known) {
                         return known.entrance_id == row.entrance_id;
                       }))
        slot.candidates.push_back(row);
  }

  // 3. Neighbours in the 16-wide room grid, until nothing changes.
  bool changed = true;
  while (changed) {
    changed = false;
    for (int room = 0; room < room_count; ++room) {
      if (result[static_cast<size_t>(room)].source !=
          RoomEntranceSource::kNone) {
        continue;
      }
      for (int neighbour : {room - 1, room + 1, room - 16, room + 16}) {
        const bool adjacent = neighbour / 16 == room / 16 ||
                              neighbour == room - 16 || neighbour == room + 16;
        if (neighbour < 0 || neighbour >= room_count || !adjacent) {
          continue;
        }
        const RoomDefaultEntrance& from =
            result[static_cast<size_t>(neighbour)];
        if (from.source == RoomEntranceSource::kNone) {
          continue;
        }
        result[static_cast<size_t>(room)] = {from.entrance_id,
                                             from.main_blockset,
                                             RoomEntranceSource::kNeighbour,
                                             neighbour,
                                             {}};
        changed = true;
        break;
      }
    }
  }
  return result;
}

}  // namespace yaze::zelda3
