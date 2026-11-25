#include "zelda3/overworld/overworld_exit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "rom/expanded_tables_descriptor.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::zelda3 {
namespace {

absl::Status SyncSpecialReturnScreen(Rom* rom, uint16_t room_id, uint8_t map_id,
                                     bool destination_changed) {
  if (!destination_changed) {
    return absl::OkStatus();
  }
  if (room_id == 0x0180) {
    return rom->WriteByte(kSpecialOverworldReturnScreen + 0, map_id & 0xFF);
  }
  if (room_id == 0x0181) {
    return rom->WriteByte(kSpecialOverworldReturnScreen + 2, map_id & 0xFF);
  }
  if (room_id == 0x0182) {
    return rom->WriteByte(kSpecialOverworldReturnScreen + 4, map_id & 0xFF);
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<OverworldExit>> LoadExpandedExits(
    Rom* rom, const rom::ExpandedTablesDescriptor& desc) {
  std::vector<OverworldExit> exits;
  exits.reserve(desc.exit_capacity);
  for (uint16_t i = 0; i < desc.exit_capacity; ++i) {
    uint16_t exit_room_id = 0;
    uint8_t exit_map_id = 0;
    uint16_t exit_vram = 0;
    uint16_t exit_y_scroll = 0;
    uint16_t exit_x_scroll = 0;
    uint16_t exit_y_player = 0;
    uint16_t exit_x_player = 0;
    uint16_t exit_y_camera = 0;
    uint16_t exit_x_camera = 0;
    uint8_t exit_scroll_mod_y = 0;
    uint8_t exit_scroll_mod_x = 0;
    uint16_t exit_door_type_1 = 0;
    uint16_t exit_door_type_2 = 0;
    RETURN_IF_ERROR(rom->ReadTransaction(
        exit_room_id, static_cast<int>(desc.exits_room_id_pc() + i * 2u),
        exit_map_id, static_cast<int>(desc.exits_map_id_pc() + i), exit_vram,
        static_cast<int>(desc.exits_vram_pc() + i * 2u), exit_y_scroll,
        static_cast<int>(desc.exits_y_scroll_pc() + i * 2u), exit_x_scroll,
        static_cast<int>(desc.exits_x_scroll_pc() + i * 2u), exit_y_player,
        static_cast<int>(desc.exits_y_player_pc() + i * 2u), exit_x_player,
        static_cast<int>(desc.exits_x_player_pc() + i * 2u), exit_y_camera,
        static_cast<int>(desc.exits_y_camera_pc() + i * 2u), exit_x_camera,
        static_cast<int>(desc.exits_x_camera_pc() + i * 2u), exit_scroll_mod_y,
        static_cast<int>(desc.exits_scroll_mod_y_pc() + i), exit_scroll_mod_x,
        static_cast<int>(desc.exits_scroll_mod_x_pc() + i), exit_door_type_1,
        static_cast<int>(desc.exits_door_type_1_pc() + i * 2u),
        exit_door_type_2,
        static_cast<int>(desc.exits_door_type_2_pc() + i * 2u)));

    const bool deleted = exit_room_id == 0xFFFF ||
                         (exit_x_player == 0xFFFF && exit_y_player == 0xFFFF);
    exits.emplace_back(exit_room_id, exit_map_id, exit_vram, exit_y_scroll,
                       exit_x_scroll, exit_y_player, exit_x_player,
                       exit_y_camera, exit_x_camera, exit_scroll_mod_y,
                       exit_scroll_mod_x, exit_door_type_1, exit_door_type_2,
                       deleted);
  }
  return exits;
}

absl::Status SaveExpandedExits(Rom* rom,
                               const rom::ExpandedTablesDescriptor& desc,
                               const std::vector<OverworldExit>& exits) {
  if (exits.size() < desc.exit_capacity) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Saving expanded exits requires all %u records", desc.exit_capacity));
  }
  if (kSpecialOverworldReturnScreen + 5 > rom->vector().size()) {
    return absl::OutOfRangeError(
        "ROM does not contain special overworld return screen bytes");
  }
  for (uint16_t i = 0; i < desc.exit_capacity; ++i) {
    ASSIGN_OR_RETURN(
        const uint16_t orig_room_id,
        rom->ReadWord(static_cast<int>(desc.exits_room_id_pc() + i * 2u)));
    ASSIGN_OR_RETURN(
        const uint8_t orig_map_id,
        rom->ReadByte(static_cast<int>(desc.exits_map_id_pc() + i)));
    ASSIGN_OR_RETURN(
        const uint16_t orig_y_player,
        rom->ReadWord(static_cast<int>(desc.exits_y_player_pc() + i * 2u)));
    ASSIGN_OR_RETURN(
        const uint16_t orig_x_player,
        rom->ReadWord(static_cast<int>(desc.exits_x_player_pc() + i * 2u)));

    const bool orig_deleted =
        orig_room_id == 0xFFFF ||
        (orig_y_player == 0xFFFF && orig_x_player == 0xFFFF);
    const bool destination_changed =
        exits[i].deleted_ != orig_deleted ||
        (!exits[i].deleted_ && (exits[i].room_id_ != orig_room_id ||
                                exits[i].map_id_ != orig_map_id));

    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.exits_room_id_pc() + i * 2u),
                        exits[i].deleted_ ? 0xFFFF : exits[i].room_id_));
    RETURN_IF_ERROR(
        rom->WriteByte(static_cast<int>(desc.exits_map_id_pc() + i),
                       static_cast<uint8_t>(exits[i].map_id_ & 0xFF)));
    RETURN_IF_ERROR(rom->WriteShort(
        static_cast<int>(desc.exits_vram_pc() + i * 2u), exits[i].map_pos_));
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.exits_y_scroll_pc() + i * 2u),
                        exits[i].y_scroll_));
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.exits_x_scroll_pc() + i * 2u),
                        exits[i].x_scroll_));
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.exits_y_player_pc() + i * 2u),
                        exits[i].deleted_ ? 0xFFFF : exits[i].y_player_));
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.exits_x_player_pc() + i * 2u),
                        exits[i].deleted_ ? 0xFFFF : exits[i].x_player_));
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.exits_y_camera_pc() + i * 2u),
                        exits[i].y_camera_));
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.exits_x_camera_pc() + i * 2u),
                        exits[i].x_camera_));
    RETURN_IF_ERROR(
        rom->WriteByte(static_cast<int>(desc.exits_scroll_mod_y_pc() + i),
                       exits[i].scroll_mod_y_));
    RETURN_IF_ERROR(
        rom->WriteByte(static_cast<int>(desc.exits_scroll_mod_x_pc() + i),
                       exits[i].scroll_mod_x_));
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.exits_door_type_1_pc() + i * 2u),
                        exits[i].door_type_1_));
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.exits_door_type_2_pc() + i * 2u),
                        exits[i].door_type_2_));

    if (!exits[i].deleted_) {
      RETURN_IF_ERROR(SyncSpecialReturnScreen(
          rom, exits[i].room_id_, static_cast<uint8_t>(exits[i].map_id_ & 0xFF),
          destination_changed));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<OverworldExit>> LoadExits(Rom* rom) {
  if (rom == nullptr) {
    return absl::InvalidArgumentError("Cannot load exits without a ROM");
  }
  ASSIGN_OR_RETURN(const auto expanded, rom::InspectExpandedTables(*rom));
  if (expanded.has_value() && expanded->has_exits_256()) {
    return LoadExpandedExits(rom, *expanded);
  }
  const int NumberOfOverworldExits = 0x4F;
  std::vector<OverworldExit> exits;
  for (int i = 0; i < NumberOfOverworldExits; i++) {
    uint16_t exit_room_id;
    uint8_t exit_map_id;
    uint16_t exit_vram;
    uint16_t exit_y_scroll;
    uint16_t exit_x_scroll;
    uint16_t exit_y_player;
    uint16_t exit_x_player;
    uint16_t exit_y_camera;
    uint16_t exit_x_camera;
    uint8_t exit_scroll_mod_y;
    uint8_t exit_scroll_mod_x;
    uint16_t exit_door_type_1;
    uint16_t exit_door_type_2;
    RETURN_IF_ERROR(rom->ReadTransaction(
        exit_room_id, (OWExitRoomId + (i * 2)), exit_map_id, OWExitMapId + i,
        exit_vram, OWExitVram + (i * 2), exit_y_scroll, OWExitYScroll + (i * 2),
        exit_x_scroll, OWExitXScroll + (i * 2), exit_y_player,
        OWExitYPlayer + (i * 2), exit_x_player, OWExitXPlayer + (i * 2),
        exit_y_camera, OWExitYCamera + (i * 2), exit_x_camera,
        OWExitXCamera + (i * 2), exit_scroll_mod_y, OWExitUnk1 + i,
        exit_scroll_mod_x, OWExitUnk2 + i, exit_door_type_1,
        OWExitDoorType1 + (i * 2), exit_door_type_2,
        OWExitDoorType2 + (i * 2)));

    exits.emplace_back(exit_room_id, exit_map_id, exit_vram, exit_y_scroll,
                       exit_x_scroll, exit_y_player, exit_x_player,
                       exit_y_camera, exit_x_camera, exit_scroll_mod_y,
                       exit_scroll_mod_x, exit_door_type_1, exit_door_type_2,
                       exit_x_player == 0xFFFF && exit_y_player == 0xFFFF);
  }
  return exits;
}

void OverworldExit::UpdateMapProperties(uint16_t map_id, const void* context) {
  // Sync player position from drag system
  // ZScream: ExitMode.cs:229-244 updates PlayerX/PlayerY, then calls
  // UpdateMapStuff
  x_player_ = static_cast<uint16_t>(x_);
  y_player_ = static_cast<uint16_t>(y_);

  // FIX Bug 3: Query actual area size from overworld
  // ZScream: ExitOW.cs:210-212
  int area_size_x = 256;
  int area_size_y = 256;

  // Resolve child quadrants of Large/Wide/Tall areas to their parent map,
  // matching OverworldItem/OverworldEntrance ownership rules.
  if (context != nullptr) {
    const auto* overworld = static_cast<const Overworld*>(context);
    if (const auto* map = overworld->overworld_map(map_id)) {
      const int raw_parent = map->parent();
      if (raw_parent >= 0 && raw_parent != 0xFF &&
          overworld->overworld_map(raw_parent) != nullptr) {
        map_id = static_cast<uint16_t>(raw_parent);
        map = overworld->overworld_map(map_id);
      }
      if (map != nullptr) {
        const auto area_size = map->area_size();
        if (area_size == AreaSizeEnum::LargeArea) {
          area_size_x = area_size_y = 768;
        } else if (area_size == AreaSizeEnum::WideArea) {
          area_size_x = 768;
        } else if (area_size == AreaSizeEnum::TallArea) {
          area_size_y = 768;
        }
      }
    }
  }
  map_id_ = map_id;

  // FIX Bug 5: Normalize map_id FIRST before using for calculations
  // ZScream: ExitOW.cs:214
  uint8_t normalized_map_id = map_id % 0x40;

  // Calculate map grid position
  // ZScream: ExitOW.cs:216-217
  int mapX = normalized_map_id % 8;
  int mapY = normalized_map_id / 8;

  // Calculate game coordinates (map-local tile position)
  // ZScream: ExitOW.cs:219-220
  game_x_ = static_cast<int>((std::abs(x_ - (mapX * 512)) / 16));
  game_y_ = static_cast<int>((std::abs(y_ - (mapY * 512)) / 16));

  // Clamp to valid range based on area size
  // ZScream: ExitOW.cs:222-234
  int max_game_x = (area_size_x == 256) ? 31 : 63;
  int max_game_y = (area_size_y == 256) ? 31 : 63;
  game_x_ = std::clamp(game_x_, 0, max_game_x);
  game_y_ = std::clamp(game_y_, 0, max_game_y);

  // Map base coordinates in world space
  // ZScream: ExitOW.cs:237-238 (mapx, mapy)
  int mapx = (normalized_map_id & 7) << 9;   // * 512
  int mapy = (normalized_map_id & 56) << 6;  // (map_id / 8) * 512

  if (is_automatic_) {
    // Auto-calculate scroll and camera from player position
    // ZScream: ExitOW.cs:256-309

    // Clamp signed values before storing them. Narrowing a negative scroll
    // first wraps it to $FFxx and incorrectly selects the far map edge.
    x_scroll_ = static_cast<uint16_t>(std::clamp(
        static_cast<int>(x_player_) - 120, mapx, mapx + area_size_x));
    y_scroll_ = static_cast<uint16_t>(std::clamp(
        static_cast<int>(y_player_) - 80, mapy, mapy + area_size_y + 32));
    x_camera_ = static_cast<uint16_t>(std::clamp(
        static_cast<int>(x_player_) + 7, mapx + 127, mapx + 127 + area_size_x));
    y_camera_ =
        static_cast<uint16_t>(std::clamp(static_cast<int>(y_player_) + 31,
                                         mapy + 111, mapy + 143 + area_size_y));
  }

  // Calculate VRAM location from scroll values
  // ZScream: ExitOW.cs:312-315
  int16_t vram_x_scroll = static_cast<int16_t>(x_scroll_ - mapx);
  int16_t vram_y_scroll = static_cast<int16_t>(y_scroll_ - mapy);

  map_pos_ = static_cast<uint16_t>(((vram_y_scroll & 0xFFF0) << 3) |
                                   ((vram_x_scroll & 0xFFF0) >> 3));
}

absl::Status SaveExits(Rom* rom, const std::vector<OverworldExit>& exits) {
  if (rom == nullptr) {
    return absl::InvalidArgumentError("Cannot save exits without a ROM");
  }
  ASSIGN_OR_RETURN(const auto expanded, rom::InspectExpandedTables(*rom));
  if (expanded.has_value() && expanded->has_exits_256()) {
    return SaveExpandedExits(rom, *expanded, exits);
  }
  if (exits.size() < kNumOverworldExits) {
    return absl::InvalidArgumentError("Saving exits requires all 79 records");
  }
  // Validate every destination before the first mutation, including the
  // auxiliary map bytes used only when a special room destination changes.
  struct TableRange {
    size_t address;
    size_t bytes;
  };
  constexpr TableRange kTables[] = {
      {OWExitRoomId, kNumOverworldExits * 2},
      {OWExitMapId, kNumOverworldExits},
      {OWExitVram, kNumOverworldExits * 2},
      {OWExitYScroll, kNumOverworldExits * 2},
      {OWExitXScroll, kNumOverworldExits * 2},
      {OWExitYPlayer, kNumOverworldExits * 2},
      {OWExitXPlayer, kNumOverworldExits * 2},
      {OWExitYCamera, kNumOverworldExits * 2},
      {OWExitXCamera, kNumOverworldExits * 2},
      {OWExitUnk1, kNumOverworldExits},
      {OWExitUnk2, kNumOverworldExits},
      {OWExitDoorType1, kNumOverworldExits * 2},
      {OWExitDoorType2, kNumOverworldExits * 2},
      {kSpecialOverworldReturnScreen, 5},
  };
  const size_t rom_size = rom->vector().size();
  for (const auto& table : kTables) {
    if (table.address > rom_size || table.bytes > rom_size - table.address) {
      return absl::OutOfRangeError("ROM does not contain complete exit tables");
    }
  }

  for (int i = 0; i < kNumOverworldExits; i++) {
    ASSIGN_OR_RETURN(auto stored_room, rom->ReadWord(OWExitRoomId + (i * 2)));
    ASSIGN_OR_RETURN(auto stored_map, rom->ReadByte(OWExitMapId + i));
    const bool destination_changed =
        stored_room != exits[i].room_id_ || stored_map != exits[i].map_id_;
    RETURN_IF_ERROR(rom->WriteShort(OWExitRoomId + (i * 2), exits[i].room_id_));
    RETURN_IF_ERROR(rom->WriteByte(OWExitMapId + i, exits[i].map_id_));
    RETURN_IF_ERROR(rom->WriteShort(OWExitVram + (i * 2), exits[i].map_pos_));
    RETURN_IF_ERROR(
        rom->WriteShort(OWExitYScroll + (i * 2), exits[i].y_scroll_));
    RETURN_IF_ERROR(
        rom->WriteShort(OWExitXScroll + (i * 2), exits[i].x_scroll_));
    // $FFFF/$FFFF is the existing on-disk unused-record sentinel. Preserve
    // the remaining record fields so deletion can be undone without invention.
    RETURN_IF_ERROR(
        rom->WriteShort(OWExitYPlayer + (i * 2),
                        exits[i].deleted_ ? 0xFFFF : exits[i].y_player_));
    RETURN_IF_ERROR(
        rom->WriteShort(OWExitXPlayer + (i * 2),
                        exits[i].deleted_ ? 0xFFFF : exits[i].x_player_));
    RETURN_IF_ERROR(
        rom->WriteShort(OWExitYCamera + (i * 2), exits[i].y_camera_));
    RETURN_IF_ERROR(
        rom->WriteShort(OWExitXCamera + (i * 2), exits[i].x_camera_));
    RETURN_IF_ERROR(rom->WriteByte(OWExitUnk1 + i, exits[i].scroll_mod_y_));
    RETURN_IF_ERROR(rom->WriteByte(OWExitUnk2 + i, exits[i].scroll_mod_x_));
    RETURN_IF_ERROR(
        rom->WriteShort(OWExitDoorType1 + (i * 2), exits[i].door_type_1_));
    RETURN_IF_ERROR(
        rom->WriteShort(OWExitDoorType2 + (i * 2), exits[i].door_type_2_));

    // These auxiliary bytes may intentionally differ from the exit table in a
    // hack. Only an authored destination change may update them.
    if (!destination_changed) {
      continue;
    }
    if (exits[i].room_id_ == 0x0180) {
      RETURN_IF_ERROR(rom->WriteByte(kSpecialOverworldReturnScreen + 0,
                                     exits[i].map_id_ & 0xFF));
    } else if (exits[i].room_id_ == 0x0181) {
      RETURN_IF_ERROR(rom->WriteByte(kSpecialOverworldReturnScreen + 2,
                                     exits[i].map_id_ & 0xFF));
    } else if (exits[i].room_id_ == 0x0182) {
      RETURN_IF_ERROR(rom->WriteByte(kSpecialOverworldReturnScreen + 4,
                                     exits[i].map_id_ & 0xFF));
    }
  }

  return absl::OkStatus();
}

const char* ExitDoorOverlayStyleLabel(ExitDoorOverlayStyle style) {
  switch (style) {
    case ExitDoorOverlayStyle::kNone:
      return "None";
    case ExitDoorOverlayStyle::kWooden:
      return "Wooden Door";
    case ExitDoorOverlayStyle::kBombable:
      return "Bombable Door";
    case ExitDoorOverlayStyle::kSanctuary:
      return "Sanctuary Door";
    case ExitDoorOverlayStyle::kPalace:
      return "Castle / Palace Door";
  }
  return "None";
}

int ResolveExitParentMapId(const OverworldExit& exit,
                           const Overworld* overworld) {
  int parent_map_id = static_cast<int>(exit.map_id_);
  if (overworld != nullptr && parent_map_id >= 0 &&
      parent_map_id < overworld->materialized_map_count()) {
    if (const auto* map = overworld->overworld_map(parent_map_id)) {
      const int map_parent = map->parent();
      if (map_parent >= 0 && map_parent != 0xFF) {
        parent_map_id = map_parent;
      }
    }
  }
  return parent_map_id;
}

void GetExitAreaTileBounds(int parent_map_id, const Overworld* overworld,
                           int* max_tile_x, int* max_tile_y) {
  int max_x = 63;
  int max_y = 63;
  if (overworld != nullptr && parent_map_id >= 0 &&
      parent_map_id < overworld->materialized_map_count()) {
    if (const auto* map = overworld->overworld_map(parent_map_id)) {
      switch (map->area_size()) {
        case AreaSizeEnum::SmallArea:
          max_x = 31;
          max_y = 31;
          break;
        case AreaSizeEnum::WideArea:
          max_x = 63;
          max_y = 31;
          break;
        case AreaSizeEnum::TallArea:
          max_x = 31;
          max_y = 63;
          break;
        case AreaSizeEnum::LargeArea:
          max_x = 63;
          max_y = 63;
          break;
      }
    }
  }
  if (max_tile_x != nullptr) {
    *max_tile_x = max_x;
  }
  if (max_tile_y != nullptr) {
    *max_tile_y = max_y;
  }
}

bool DecodeExitDoorWord(uint16_t raw_word, int* out_local_tile_x,
                        int* out_local_tile_y, bool* out_high_flag) {
  if (raw_word == 0x0000 || raw_word == 0xFFFF) {
    return false;
  }
  const uint16_t vram_word_offset = raw_word & 0x1FFF;
  const uint16_t tile_index = vram_word_offset >> 1;
  if (out_local_tile_x != nullptr) {
    *out_local_tile_x = static_cast<int>(tile_index & 0x3F);
  }
  if (out_local_tile_y != nullptr) {
    *out_local_tile_y = static_cast<int>((tile_index >> 6) & 0x3F);
  }
  if (out_high_flag != nullptr) {
    *out_high_flag = (raw_word & 0x8000) != 0;
  }
  return true;
}

uint16_t EncodeExitDoorWord(int local_tile_x, int local_tile_y,
                            bool high_flag) {
  const int clamped_x = std::clamp(local_tile_x, 0, 63);
  const int clamped_y = std::clamp(local_tile_y, 0, 63);
  const uint16_t tile_index =
      static_cast<uint16_t>(((clamped_y & 0x3F) << 6) | (clamped_x & 0x3F));
  return static_cast<uint16_t>((tile_index << 1) | (high_flag ? 0x8000 : 0));
}

ExitDoorOverlayGeometry DecodeExitDoorOverlay(const OverworldExit& exit,
                                              const Overworld* overworld) {
  ExitDoorOverlayGeometry geom;
  geom.parent_map_id = ResolveExitParentMapId(exit, overworld);
  const int local_map = (geom.parent_map_id >= 0x80)
                            ? (geom.parent_map_id - 0x80)
                            : (geom.parent_map_id % 64);
  const int origin_x = (local_map % 8) * 512;
  const int origin_y = (local_map / 8) * 512;

  bool high_flag = false;
  if (DecodeExitDoorWord(exit.door_type_2_, &geom.local_tile_x,
                         &geom.local_tile_y, &high_flag)) {
    geom.style = high_flag ? ExitDoorOverlayStyle::kPalace
                           : ExitDoorOverlayStyle::kSanctuary;
    geom.width_px = 32;
    geom.height_px = 32;
  } else if (DecodeExitDoorWord(exit.door_type_1_, &geom.local_tile_x,
                                &geom.local_tile_y, &high_flag)) {
    geom.style = high_flag ? ExitDoorOverlayStyle::kBombable
                           : ExitDoorOverlayStyle::kWooden;
    geom.width_px = 32;
    geom.height_px = 16;
  } else {
    geom.style = ExitDoorOverlayStyle::kNone;
    geom.local_tile_x = 0;
    geom.local_tile_y = 0;
  }

  if (geom.has_door()) {
    geom.world_x = origin_x + (geom.local_tile_x * 16);
    geom.world_y = origin_y + (geom.local_tile_y * 16);
  }
  return geom;
}

void EncodeExitDoorOverlay(ExitDoorOverlayStyle style, int local_tile_x,
                           int local_tile_y, uint16_t* out_door_type_1,
                           uint16_t* out_door_type_2) {
  uint16_t door1 = 0;
  uint16_t door2 = 0;
  int clamped_x = std::clamp(local_tile_x, 0, 63);
  int clamped_y = std::clamp(local_tile_y, 0, 63);

  switch (style) {
    case ExitDoorOverlayStyle::kNone:
      break;
    case ExitDoorOverlayStyle::kWooden:
      if (clamped_x == 0 && clamped_y == 0) {
        // 0x0000 means disabled in ALTTP; avoid an invisible/no-op encode.
        clamped_x = 1;
      }
      door1 = EncodeExitDoorWord(clamped_x, clamped_y, /*high_flag=*/false);
      break;
    case ExitDoorOverlayStyle::kBombable:
      door1 = EncodeExitDoorWord(clamped_x, clamped_y, /*high_flag=*/true);
      break;
    case ExitDoorOverlayStyle::kSanctuary:
      if (clamped_x == 0 && clamped_y == 0) {
        clamped_x = 1;
      }
      door2 = EncodeExitDoorWord(clamped_x, clamped_y, /*high_flag=*/false);
      break;
    case ExitDoorOverlayStyle::kPalace:
      door2 = EncodeExitDoorWord(clamped_x, clamped_y, /*high_flag=*/true);
      break;
  }

  if (out_door_type_1 != nullptr) {
    *out_door_type_1 = door1;
  }
  if (out_door_type_2 != nullptr) {
    *out_door_type_2 = door2;
  }
}

void SetExitDoorOverlayFromWorldPos(OverworldExit* exit,
                                    ExitDoorOverlayStyle style, int world_x,
                                    int world_y, const Overworld* overworld) {
  if (exit == nullptr) {
    return;
  }
  if (style == ExitDoorOverlayStyle::kNone) {
    exit->door_type_1_ = 0;
    exit->door_type_2_ = 0;
    return;
  }
  const int parent_map_id = ResolveExitParentMapId(*exit, overworld);
  const int local_map =
      (parent_map_id >= 0x80) ? (parent_map_id - 0x80) : (parent_map_id % 64);
  const int origin_x = (local_map % 8) * 512;
  const int origin_y = (local_map / 8) * 512;

  int max_tile_x = 63;
  int max_tile_y = 63;
  GetExitAreaTileBounds(parent_map_id, overworld, &max_tile_x, &max_tile_y);

  const int snapped_x = ((world_x + 8) / 16) * 16;
  const int snapped_y = ((world_y + 8) / 16) * 16;
  const int local_tile_x =
      std::clamp((snapped_x - origin_x) / 16, 0, max_tile_x);
  const int local_tile_y =
      std::clamp((snapped_y - origin_y) / 16, 0, max_tile_y);

  EncodeExitDoorOverlay(style, local_tile_x, local_tile_y, &exit->door_type_1_,
                        &exit->door_type_2_);
}

void SnapExitDoorOverlayToExit(OverworldExit* exit,
                               ExitDoorOverlayStyle style_if_none,
                               const Overworld* overworld) {
  if (exit == nullptr) {
    return;
  }
  const auto current = DecodeExitDoorOverlay(*exit, overworld);
  const ExitDoorOverlayStyle style =
      current.has_door() ? current.style
                         : (style_if_none == ExitDoorOverlayStyle::kNone
                                ? ExitDoorOverlayStyle::kWooden
                                : style_if_none);
  SetExitDoorOverlayFromWorldPos(exit, style, static_cast<int>(exit->x_),
                                 static_cast<int>(exit->y_), overworld);
}

}  // namespace yaze::zelda3
