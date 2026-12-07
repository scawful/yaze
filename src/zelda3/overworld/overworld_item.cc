#include "zelda3/overworld/overworld_item.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::zelda3 {

void OverworldItem::UpdateMapProperties(uint16_t room_map_id,
                                        const void* context) {
  if (context != nullptr) {
    const auto* overworld = static_cast<const Overworld*>(context);
    if (const auto* map = overworld->overworld_map(room_map_id)) {
      const int raw_parent = map->parent();
      if (raw_parent >= 0 && raw_parent != 0xFF &&
          overworld->overworld_map(raw_parent) != nullptr) {
        room_map_id = static_cast<uint16_t>(raw_parent);
      }
    }
  }
  room_map_id_ = room_map_id;
  map_id_ = room_map_id;

  const uint8_t normalized_map_id = static_cast<uint8_t>(room_map_id % 0x40);
  const int origin_x = (normalized_map_id % 8) * 512;
  const int origin_y = (normalized_map_id / 8) * 512;

  game_x_ = static_cast<uint8_t>(std::clamp((x_ - origin_x) / 16, 0, 63));
  game_y_ = static_cast<uint8_t>(std::clamp((y_ - origin_y) / 16, 0, 63));
}

absl::StatusOr<std::vector<OverworldItem>> LoadItems(
    Rom* rom, std::vector<OverworldMap>& overworld_maps,
    const rom::LyraLayoutInspection* layout) {
  std::vector<OverworldItem> items;

  // Version 0x03 of the OW ASM added item support for the SW.
  auto version = OverworldVersionHelper::GetVersion(*rom);

  // Determine max number of overworld maps based on actual ASM version
  // Only use expanded maps (0xA0) if v3+ ASM is actually applied
  int max_ow = OverworldVersionHelper::SupportsAreaEnum(version)
                   ? kNumOverworldMaps
                   : 0x80;
  const bool native = layout &&
                      layout->presence == rom::LyraLayoutPresence::kValid &&
                      rom::IsNativeSpecialOverworldLayout(*layout);
  if (native)
    max_ow = layout->capacity;
  if (static_cast<int>(overworld_maps.size()) < max_ow)
    return absl::FailedPreconditionError(
        "Item loading requires initialized maps");

  ASSIGN_OR_RETURN(uint32_t pointer_snes,
                   rom->ReadLong(zelda3::overworldItemsAddress));
  uint32_t item_pointer_address =
      SnesToPc(pointer_snes);  // 0x1BC2F9 -> 0x0DC2F9
  if (native) {
    const auto record =
        rom::LyraLayoutRecord(*layout, rom->data(), rom->size(), 23, 0);
    if (!record)
      return absl::FailedPreconditionError(
          "Native item pointer table unavailable");
    item_pointer_address = static_cast<uint32_t>(record->data() - rom->data());
  }

  for (int i = 0; i < max_ow; i++) {
    // Child pages do not own separate item lists, including their unused raw
    // pointer slots in a native directory.
    if (overworld_maps[i].area_size() != AreaSizeEnum::SmallArea &&
        overworld_maps[i].parent() != i)
      continue;
    ASSIGN_OR_RETURN(uint8_t bank_byte,
                     rom->ReadByte(zelda3::overworldItemsAddressBank));
    int bank = bank_byte & 0x7F;

    ASSIGN_OR_RETURN(uint8_t addr_low,
                     rom->ReadByte(item_pointer_address + (i * 2)));
    ASSIGN_OR_RETURN(uint8_t addr_high,
                     rom->ReadByte(item_pointer_address + (i * 2) + 1));

    uint32_t addr = (bank << 16) +      // 1B
                    (addr_high << 8) +  // F9
                    addr_low;           // 3C
    if (native &&
        (bank_byte == 0x7E || bank_byte == 0x7F || (addr & 0x8000) == 0))
      return absl::FailedPreconditionError(
          "Native item pointer is not ROM data");
    addr = SnesToPc(addr);

    const size_t limit =
        native ? std::min<size_t>(rom->size(), (addr / 0x8000 + 1) * 0x8000)
               : rom->size();
    while (true) {
      if (addr > limit || limit - addr < 2)
        return absl::Status(native ? absl::StatusCode::kFailedPrecondition
                                   : absl::StatusCode::kOutOfRange,
                            "Item list has no bounded terminator");
      ASSIGN_OR_RETURN(uint8_t b1, rom->ReadByte(addr));
      ASSIGN_OR_RETURN(uint8_t b2, rom->ReadByte(addr + 1));
      if (b1 == 0xFF && b2 == 0xFF) {
        break;
      }
      if (limit - addr < 3)
        return absl::Status(native ? absl::StatusCode::kFailedPrecondition
                                   : absl::StatusCode::kOutOfRange,
                            "Item record is truncated");
      ASSIGN_OR_RETURN(uint8_t b3, rom->ReadByte(addr + 2));

      int p = (((b2 & 0x1F) << 8) + b1) >> 1;

      int x = p % 0x40;  // Use 0x40 instead of 64 to match ZS
      int y = p >> 6;

      int fakeID = i % 0x40;  // Use modulo 0x40 to match ZS

      int sy = fakeID / 8;
      int sx = fakeID - (sy * 8);

      items.emplace_back(b3, (uint16_t)i, (x * 16) + (sx * 512),
                         (y * 16) + (sy * 512), false);
      auto size = items.size();

      items[size - 1].game_x_ = (uint8_t)x;
      items[size - 1].game_y_ = (uint8_t)y;
      addr += 3;
    }
  }
  return items;
}

absl::Status SaveItems(Rom* rom, const std::vector<OverworldItem>& items) {
  const auto version = OverworldVersionHelper::GetVersion(*rom);
  const int pointer_count = OverworldVersionHelper::SupportsAreaEnum(version)
                                ? zelda3::kNumOverworldMaps
                                : zelda3::kNumOverworldMapItemPointers;

  std::vector<std::vector<OverworldItem>> room_items(pointer_count);

  // Reset bomb door lookup table used by special item (0x86)
  for (int i = 0; i < pointer_count; ++i) {
    RETURN_IF_ERROR(rom->WriteShort(
        zelda3::kOverworldBombDoorItemLocationsNew + (i * 2), 0x0000));
  }

  for (const OverworldItem& item : items) {
    if (item.deleted)
      continue;

    const int map_index = static_cast<int>(item.room_map_id_);
    if (map_index < 0 || map_index >= pointer_count) {
      LOG_WARN(
          "Overworld::SaveItems",
          "Skipping item with map index %d outside pointer table (size=%d)",
          map_index, pointer_count);
      continue;
    }

    room_items[map_index].push_back(item);

    if (item.id_ == 0x86) {
      const int lookup_index = std::min(map_index, pointer_count - 1);
      RETURN_IF_ERROR(rom->WriteShort(
          zelda3::kOverworldBombDoorItemLocationsNew + (lookup_index * 2),
          static_cast<uint16_t>((item.game_x_ + (item.game_y_ * 64)) * 2)));
    }
  }

  // Prepare pointer reuse cache
  std::vector<int> item_pointers(pointer_count, -1);
  std::vector<int> item_pointers_reuse(pointer_count, -1);

  for (int i = 0; i < pointer_count; ++i) {
    item_pointers_reuse[i] = -1;
    for (int ci = 0; ci < i; ++ci) {
      if (room_items[i].empty()) {
        item_pointers_reuse[i] = -2;  // reuse empty terminator
        break;
      }

      if (CompareItemsArrays(room_items[i], room_items[ci])) {
        item_pointers_reuse[i] = ci;
        break;
      }
    }
  }

  // Item data always lives in the vanilla data block
  int data_pos = zelda3::kOverworldItemsStartDataNew;
  int empty_pointer = -1;

  for (int i = 0; i < pointer_count; ++i) {
    if (item_pointers_reuse[i] == -1) {
      item_pointers[i] = data_pos;
      for (const OverworldItem& item : room_items[i]) {
        const uint16_t map_pos =
            static_cast<uint16_t>(((item.game_y_ << 6) + item.game_x_) << 1);
        const uint32_t data =
            static_cast<uint32_t>(map_pos & 0xFF) |
            (static_cast<uint32_t>((map_pos >> 8) & 0xFF) << 8) |
            (static_cast<uint32_t>(item.id_) << 16);

        RETURN_IF_ERROR(rom->WriteLong(data_pos, data));
        data_pos += 3;
      }

      empty_pointer = data_pos;
      RETURN_IF_ERROR(rom->WriteShort(data_pos, 0xFFFF));
      data_pos += 2;
    } else if (item_pointers_reuse[i] == -2) {
      if (empty_pointer < 0) {
        item_pointers[i] = data_pos;
        empty_pointer = data_pos;
        RETURN_IF_ERROR(rom->WriteShort(data_pos, 0xFFFF));
        data_pos += 2;
      } else {
        item_pointers[i] = empty_pointer;
      }
    } else {
      item_pointers[i] = item_pointers[item_pointers_reuse[i]];
    }
  }

  if (data_pos > kOverworldItemsEndData) {
    return absl::AbortedError("Too many items");
  }

  // Update pointer table metadata to the expanded location used by ZScream
  ASSIGN_OR_RETURN(auto stored_pointer,
                   rom->ReadLong(zelda3::overworldItemsAddress));
  if (SnesToPc(stored_pointer) != zelda3::kOverworldItemsPointersNew) {
    RETURN_IF_ERROR(
        rom->WriteLong(zelda3::overworldItemsAddress,
                       PcToSnes(zelda3::kOverworldItemsPointersNew)));
  }
  ASSIGN_OR_RETURN(auto stored_bank,
                   rom->ReadByte(zelda3::overworldItemsAddressBank));
  const uint8_t data_bank =
      (PcToSnes(zelda3::kOverworldItemsStartDataNew) >> 16) & 0xFF;
  if ((stored_bank & 0x7F) != (data_bank & 0x7F)) {
    RETURN_IF_ERROR(
        rom->WriteByte(zelda3::overworldItemsAddressBank, data_bank));
  }

  // Clear pointer table (write zero) to avoid stale values when pointer count
  // shrinks
  for (int i = 0; i < pointer_count; ++i) {
    RETURN_IF_ERROR(
        rom->WriteShort(zelda3::kOverworldItemsPointersNew + (i * 2), 0x0000));
  }

  for (int i = 0; i < pointer_count; ++i) {
    const uint32_t snes_addr = PcToSnes(item_pointers[i]);
    RETURN_IF_ERROR(
        rom->WriteShort(zelda3::kOverworldItemsPointersNew + (i * 2),
                        static_cast<uint16_t>(snes_addr & 0xFFFF)));
  }

  util::logf("End of Items : %d", data_pos);

  return absl::OkStatus();
}

}  // namespace yaze::zelda3
