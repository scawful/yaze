#include "cli/handlers/tools/overworld_connectivity.h"

#include "absl/strings/str_format.h"
#include "core/rom_settings.h"
#include "rom/lyra_layout_descriptor.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::cli {
namespace {

DiagnosticFinding MakeFinding(const std::string& id,
                              DiagnosticSeverity severity,
                              const std::string& key,
                              const std::string& message,
                              const std::string& kind, int map_or_room, int x,
                              int y) {
  DiagnosticFinding finding;
  finding.id = id;
  finding.severity = severity;
  finding.message = message;
  finding.finding_key = key;
  finding.location = absl::StrFormat("%s %d", kind, map_or_room);
  finding.jump_target = JumpTarget{kind, map_or_room, x, y};
  return finding;
}

int ScreenOriginX(int map_id) {
  return (map_id & 0x07) * 512;
}

int ScreenOriginY(int map_id) {
  return ((map_id & 0x3F) / 8) * 512;
}

int SignedTile(int pixel, int origin) {
  return (pixel - origin) / 16;
}

bool IsEmptyExit(uint16_t room_id, uint8_t map_id, uint16_t player_x,
                 uint16_t player_y) {
  return room_id == 0 && map_id == 0 && player_x == 0 && player_y == 0;
}

bool IsBlockedType(uint8_t type) {
  return type == 0x01 || type == 0x08 || type == 0x0A || type == 0x0C ||
         (type >= 0x40 && type <= 0x42);
}

}  // namespace

bool EndpointOutOfBounds(const EndpointSample& endpoint,
                         const AreaBounds& area) {
  return endpoint.tile_x < 0 || endpoint.tile_y < 0 ||
         endpoint.tile_x >= area.width || endpoint.tile_y >= area.height;
}

bool Tile8QuadrantLeaks(const std::array<uint8_t, 4>& quadrant_types) {
  int special = 0;
  int other = 0;
  for (uint8_t type : quadrant_types) {
    if (type == 0x64 || type == 0x65) {
      ++special;
    } else {
      ++other;
    }
  }
  return special > 0 && other > 0;
}

bool DoorwayApproachBlocked(uint8_t doorway, uint8_t approach) {
  if (doorway < 0x40 || doorway > 0x42) {
    return false;
  }
  return IsBlockedType(approach);
}

void AppendConnectivityFindings(
    const std::vector<EndpointSample>& exits,
    const std::vector<EndpointSample>& entrances, const AreaBoundsLookup& areas,
    const TileTypeLookup* tiles,
    const std::vector<std::array<uint8_t, 4>>* tile16_quadrants,
    const std::function<bool(int map_a, int map_b, int edge)>* edge_blocked,
    DiagnosticReport& report) {
  auto consider = [&](const EndpointSample& endpoint) {
    if (endpoint.deleted || endpoint.empty) {
      return;
    }
    const AreaBounds area = areas(endpoint.map_id);
    if (endpoint.map_id != area.parent) {
      report.AddFinding(MakeFinding(
          "parent_mismatch", DiagnosticSeverity::kWarning,
          absl::StrFormat("overworld.parent_mismatch.%s.%d", endpoint.kind,
                          endpoint.index),
          absl::StrFormat("%s %d is on map $%02X but the area parent is $%02X",
                          endpoint.kind, endpoint.index, endpoint.map_id,
                          area.parent),
          "overworld", endpoint.map_id, endpoint.tile_x, endpoint.tile_y));
    }
    if (EndpointOutOfBounds(endpoint, area)) {
      report.AddFinding(MakeFinding(
          "coordinate_out_of_bounds", DiagnosticSeverity::kError,
          absl::StrFormat("overworld.coordinate_out_of_bounds.%s.%d",
                          endpoint.kind, endpoint.index),
          absl::StrFormat("%s %d on map $%02X lands at [%d,%d] outside [%d,%d]",
                          endpoint.kind, endpoint.index, endpoint.map_id,
                          endpoint.tile_x, endpoint.tile_y, area.width,
                          area.height),
          "overworld", endpoint.map_id, endpoint.tile_x, endpoint.tile_y));
    }
  };

  for (const auto& exit : exits) {
    consider(exit);
  }
  for (const auto& entrance : entrances) {
    consider(entrance);
  }

  for (const auto& exit : exits) {
    if (exit.deleted || exit.empty || exit.room_id <= 0) {
      continue;
    }
    const EndpointSample* match = nullptr;
    for (const auto& entrance : entrances) {
      if (!entrance.deleted && !entrance.empty &&
          entrance.room_id == exit.room_id) {
        match = &entrance;
        break;
      }
    }
    if (match == nullptr) {
      continue;
    }
    const int exit_parent = areas(exit.map_id).parent;
    const int entrance_parent = areas(match->map_id).parent;
    if (exit_parent != entrance_parent) {
      report.AddFinding(MakeFinding(
          "exit_entrance_area_mismatch", DiagnosticSeverity::kWarning,
          absl::StrFormat("overworld.exit_entrance_area_mismatch.%d.%d",
                          exit.index, exit.room_id),
          absl::StrFormat(
              "Exit %d from room $%04X returns to parent $%02X but entrance %d "
              "is on parent $%02X",
              exit.index, exit.room_id, exit_parent, match->index,
              entrance_parent),
          "overworld", exit.map_id, exit.tile_x, exit.tile_y));
    }
  }

  if (tiles != nullptr) {
    for (const auto& entrance : entrances) {
      if (entrance.deleted || entrance.empty) {
        continue;
      }
      const TileSample here =
          (*tiles)(entrance.map_id, entrance.tile_x, entrance.tile_y);
      if (!here.present || here.type < 0x40 || here.type > 0x42) {
        continue;
      }
      const TileSample approach =
          (*tiles)(entrance.map_id, entrance.tile_x, entrance.tile_y + 1);
      if (!approach.present ||
          DoorwayApproachBlocked(here.type, approach.type)) {
        report.AddFinding(MakeFinding(
            "doorway_approach_blocked", DiagnosticSeverity::kError,
            absl::StrFormat("overworld.doorway_approach_blocked.%d",
                            entrance.index),
            absl::StrFormat(
                "Entrance %d doorway $%02X at [%d,%d] has no walkable approach",
                entrance.index, here.type, entrance.tile_x, entrance.tile_y),
            "overworld", entrance.map_id, entrance.tile_x, entrance.tile_y));
      }
    }
  }

  if (tile16_quadrants != nullptr) {
    for (size_t i = 0; i < tile16_quadrants->size(); ++i) {
      if (!Tile8QuadrantLeaks((*tile16_quadrants)[i])) {
        continue;
      }
      report.AddFinding(
          MakeFinding("tile8_quadrant_leak", DiagnosticSeverity::kWarning,
                      absl::StrFormat("overworld.tile8_quadrant_leak.%zu", i),
                      absl::StrFormat("Tile16 $%03X mixes Minish tile types "
                                      "$64/$65 with other quadrants",
                                      static_cast<unsigned>(i)),
                      "overworld", 0, -1, -1));
    }
  }

  if (edge_blocked != nullptr) {
    constexpr int kCrossScreenMaps = 192;
    for (int map = 0; map < kCrossScreenMaps; ++map) {
      if ((map & 0x07) < 7) {
        if ((*edge_blocked)(map, map + 1, 0)) {
          report.AddFinding(MakeFinding(
              "cross_screen_blocked", DiagnosticSeverity::kWarning,
              absl::StrFormat("overworld.cross_screen_blocked.%02X.east", map),
              absl::StrFormat(
                  "Map $%02X east edge does not match map $%02X west edge", map,
                  map + 1),
              "overworld", map, 31, 0));
        }
      }
      if (((map & 0x3F) / 8) < 7 && (map + 8) < kCrossScreenMaps &&
          (map & 0xC0) == ((map + 8) & 0xC0)) {
        if ((*edge_blocked)(map, map + 8, 1)) {
          report.AddFinding(MakeFinding(
              "cross_screen_blocked", DiagnosticSeverity::kWarning,
              absl::StrFormat("overworld.cross_screen_blocked.%02X.south", map),
              absl::StrFormat(
                  "Map $%02X south edge does not match map $%02X north edge",
                  map, map + 8),
              "overworld", map, 0, 31));
        }
      }
    }
  }
}

absl::Status LoadEndpointSamples(Rom* rom, std::vector<EndpointSample>* exits,
                                 std::vector<EndpointSample>* entrances,
                                 AreaBoundsLookup* areas) {
  if (rom == nullptr || exits == nullptr || entrances == nullptr ||
      areas == nullptr) {
    return absl::InvalidArgumentError("Connectivity check is missing a ROM");
  }
  exits->clear();
  entrances->clear();

  ASSIGN_OR_RETURN(auto loaded_exits, zelda3::LoadExits(rom));
  for (size_t i = 0; i < loaded_exits.size(); ++i) {
    const auto& exit = loaded_exits[i];
    EndpointSample sample;
    sample.kind = "exit";
    sample.index = static_cast<int>(i);
    sample.id = static_cast<int>(i);
    sample.map_id = exit.map_id_;
    sample.room_id = exit.room_id_;
    sample.deleted = exit.deleted_;
    sample.tile_x = SignedTile(exit.x_player_, ScreenOriginX(exit.map_id_));
    sample.tile_y = SignedTile(exit.y_player_, ScreenOriginY(exit.map_id_));
    sample.empty = IsEmptyExit(exit.room_id_, exit.map_id_, exit.x_player_,
                               exit.y_player_);
    exits->push_back(sample);
  }

  ASSIGN_OR_RETURN(auto loaded_entrances, zelda3::LoadEntrances(rom));
  const bool expanded_rooms =
      rom->size() > static_cast<size_t>(zelda3::kEntranceRoomEXP + 2);
  for (size_t i = 0; i < loaded_entrances.size(); ++i) {
    const auto& entrance = loaded_entrances[i];
    EndpointSample sample;
    sample.kind = "entrance";
    sample.index = static_cast<int>(i);
    sample.id = entrance.entrance_id_;
    sample.map_id = entrance.map_id_;
    sample.deleted = entrance.deleted;
    const int decoded = entrance.map_pos_ >> 1;
    sample.tile_x = decoded % 64;
    sample.tile_y = decoded >> 6;
    sample.empty = !entrance.deleted && entrance.map_pos_ == 0 &&
                   entrance.entrance_id_ == 0 && entrance.map_id_ == 0;
    if (!sample.deleted && !sample.empty) {
      const int room_addr =
          zelda3::kEntranceRoom + static_cast<int>(entrance.entrance_id_) * 2;
      if (entrance.entrance_id_ < zelda3::kEntranceTotal &&
          rom->size() > static_cast<size_t>(room_addr + 1)) {
        auto room = rom->ReadWord(room_addr);
        if (room.ok()) {
          sample.room_id = *room;
        }
      } else if (expanded_rooms) {
        sample.room_id = -1;
      }
    }
    entrances->push_back(sample);
  }

  const auto version = zelda3::OverworldVersionHelper::GetVersion(*rom);
  const bool area_enum =
      zelda3::OverworldVersionHelper::SupportsAreaEnum(version);
  const auto parent_base =
      core::RomSettings::Get()
          .address_overrides()
          .GetAddress(core::RomAddressKey::kOverworldMapParentExpanded)
          .value_or(zelda3::kOverworldMapParentIdExpanded);
  const auto expanded_layout = rom::InspectLyraLayout(rom->data(), rom->size());
  const bool has_native_special_layout =
      rom::IsNativeSpecialOverworldLayout(expanded_layout);
  *areas = [rom, area_enum, parent_base, expanded_layout,
            has_native_special_layout](int map_id) {
    AreaBounds bounds;
    bounds.parent = map_id;
    auto apply_size = [&bounds](uint8_t size) {
      switch (size) {
        case 1:
          bounds.width = 64;
          bounds.height = 64;
          break;
        case 2:
          bounds.width = 64;
          bounds.height = 32;
          break;
        case 3:
          bounds.width = 32;
          bounds.height = 64;
          break;
        default:
          break;
      }
    };
    if (has_native_special_layout && map_id >= 0 &&
        map_id < expanded_layout.capacity) {
      if (auto parent_rec =
              rom::LyraLayoutRecord(expanded_layout, rom->data(), rom->size(),
                                    7, static_cast<size_t>(map_id));
          parent_rec && !parent_rec->empty()) {
        bounds.parent = (*parent_rec)[0];
      }
      if (auto size_rec =
              rom::LyraLayoutRecord(expanded_layout, rom->data(), rom->size(),
                                    30, static_cast<size_t>(map_id));
          size_rec && !size_rec->empty()) {
        apply_size((*size_rec)[0]);
      }
      return bounds;
    }
    if (map_id < 0 || map_id >= zelda3::kNumOverworldMaps) {
      return bounds;
    }
    if (area_enum && rom->size() > static_cast<size_t>(parent_base + map_id)) {
      bounds.parent = rom->data()[parent_base + map_id];
      uint8_t size = 0;
      if (rom->size() >
          static_cast<size_t>(zelda3::kOverworldScreenSize + map_id)) {
        size = rom->data()[zelda3::kOverworldScreenSize + map_id];
      }
      apply_size(size);
      return bounds;
    }
    if (map_id < zelda3::kDarkWorldMapIdStart &&
        rom->size() >
            static_cast<size_t>(zelda3::kOverworldMapParentId + map_id)) {
      bounds.parent = rom->data()[zelda3::kOverworldMapParentId + map_id];
    } else if (map_id >= zelda3::kDarkWorldMapIdStart &&
               map_id < zelda3::kSpecialWorldMapIdStart) {
      const int light = map_id - zelda3::kDarkWorldMapIdStart;
      if (rom->size() >
          static_cast<size_t>(zelda3::kOverworldMapParentId + light)) {
        bounds.parent = rom->data()[zelda3::kOverworldMapParentId + light] +
                        zelda3::kDarkWorldMapIdStart;
      }
    }
    return bounds;
  };
  return absl::OkStatus();
}

}  // namespace yaze::cli
