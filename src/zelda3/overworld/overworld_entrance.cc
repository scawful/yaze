#include "zelda3/overworld/overworld_entrance.h"

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "rom/expanded_tables_descriptor.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::zelda3 {
namespace {

OverworldEntrance DecodeHoleRecord(uint16_t map_id, uint16_t map_pos,
                                   uint8_t entrance_id, int index) {
  const int p = (map_pos + 0x400) >> 1;
  const int x = p % 64;
  const int y = p >> 6;
  OverworldEntrance hole(
      (x * 16) + (((map_id % 64) - (((map_id % 64) / 8) * 8)) * 512),
      (y * 16) + (((map_id % 64) / 8) * 512), entrance_id, map_id,
      static_cast<uint16_t>(map_pos + 0x400), true);
  hole.deleted = (map_pos == 0xFFFF);
  hole.entity_id_ = index;
  hole.RememberHoleSourceState(index);
  return hole;
}

absl::StatusOr<std::vector<OverworldEntrance>> LoadExpandedEntrances(
    Rom* rom, const rom::SplitOverworldEntrancesLayout& split) {
  std::vector<OverworldEntrance> entrances;
  entrances.reserve(split.capacity);
  for (uint16_t i = 0; i < split.capacity; ++i) {
    uint32_t map_pc = 0;
    uint32_t pos_pc = 0;
    uint32_t id_pc = 0;
    const bool is_ext = i >= split.base_count;
    if (!is_ext) {
      map_pc = split.base_map_pc() + i * 2u;
      pos_pc = split.base_pos_pc() + i * 2u;
      id_pc = split.base_id_pc() + i;
    } else {
      const uint16_t ext_idx = i - split.base_count;
      map_pc = split.ext_map_pc() + ext_idx * 2u;
      pos_pc = split.ext_pos_pc() + ext_idx * 2u;
      id_pc = split.ext_id_pc() + ext_idx;
    }
    ASSIGN_OR_RETURN(const auto map_id,
                     rom->ReadWord(static_cast<int>(map_pc)));
    ASSIGN_OR_RETURN(const auto map_pos,
                     rom->ReadWord(static_cast<int>(pos_pc)));
    ASSIGN_OR_RETURN(const auto entrance_id,
                     rom->ReadByte(static_cast<int>(id_pc)));
    const int p = map_pos >> 1;
    const int x = p % 64;
    const int y = p >> 6;
    const bool deleted =
        is_ext ? (map_pos == 0xFFFF || map_id == 0xFFFF) : (map_pos == 0xFFFF);
    entrances.emplace_back((x * 16) + ((map_id % 8) * 512),
                           (y * 16) + (((map_id % 64) / 8) * 512), entrance_id,
                           map_id, map_pos, false);
    entrances.back().deleted = deleted;
    entrances.back().entity_id_ = i;
  }
  return entrances;
}

absl::Status SaveExpandedEntrances(
    Rom* rom, const rom::SplitOverworldEntrancesLayout& split,
    const std::vector<OverworldEntrance>& entrances) {
  if (entrances.size() > split.capacity) {
    return absl::InvalidArgumentError(
        "Too many records for the expanded entrance table");
  }
  if (split.is_pre_oosx() && entrances.size() > split.base_count) {
    const auto& slot0 = entrances[split.base_count];
    if (slot0.deleted || slot0.map_id_ == 0x0000 || slot0.map_id_ == 0xFFFF) {
      return absl::FailedPreconditionError(
          "Pre-OOSX overflow slot 0 (row 129) must remain populated with a "
          "non-zero map_id; $0000 or $FFFF triggers Overworld/entrances.asm "
          "table reinitialization");
    }
  }
  for (size_t i = 0; i < entrances.size(); ++i) {
    const auto& record = entrances[i];
    if (i < split.base_count) {
      RETURN_IF_ERROR(rom->WriteShort(
          static_cast<int>(split.base_map_pc() + i * 2u), record.map_id_));
      RETURN_IF_ERROR(
          rom->WriteShort(static_cast<int>(split.base_pos_pc() + i * 2u),
                          record.deleted ? 0xFFFF : record.map_pos_));
      RETURN_IF_ERROR(rom->WriteByte(static_cast<int>(split.base_id_pc() + i),
                                     record.entrance_id_));
    } else {
      const size_t ext_idx = i - split.base_count;
      RETURN_IF_ERROR(
          rom->WriteShort(static_cast<int>(split.ext_map_pc() + ext_idx * 2u),
                          record.deleted ? 0xFFFF : record.map_id_));
      RETURN_IF_ERROR(
          rom->WriteShort(static_cast<int>(split.ext_pos_pc() + ext_idx * 2u),
                          record.deleted ? 0xFFFF : record.map_pos_));
      RETURN_IF_ERROR(
          rom->WriteByte(static_cast<int>(split.ext_id_pc() + ext_idx),
                         record.deleted ? 0xFF : record.entrance_id_));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<OverworldEntrance>> LoadExpandedHoles(
    Rom* rom, const rom::ExpandedTablesDescriptor& desc) {
  std::vector<OverworldEntrance> holes;
  holes.reserve(desc.hole_capacity);
  for (uint16_t i = 0; i < desc.hole_capacity; ++i) {
    ASSIGN_OR_RETURN(
        const auto map_id,
        rom->ReadWord(static_cast<int>(desc.holes_area_pc() + i * 2u)));
    ASSIGN_OR_RETURN(
        const auto map_pos,
        rom->ReadWord(static_cast<int>(desc.holes_pos_pc() + i * 2u)));
    ASSIGN_OR_RETURN(
        const auto entrance_id,
        rom->ReadByte(static_cast<int>(desc.holes_entrance_pc() + i)));
    holes.push_back(DecodeHoleRecord(map_id, map_pos, entrance_id, i));
  }
  return holes;
}

absl::Status SaveExpandedHoles(Rom* rom,
                               const rom::ExpandedTablesDescriptor& desc,
                               const std::vector<OverworldEntrance>& holes) {
  if (holes.size() < desc.hole_capacity) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Saving expanded holes requires all %u records", desc.hole_capacity));
  }
  for (uint16_t i = 0; i < desc.hole_capacity; ++i) {
    const auto& hole = holes[i];
    RETURN_IF_ERROR(
        rom->WriteShort(static_cast<int>(desc.holes_area_pc() + i * 2u),
                        hole.deleted ? 0xFFFF : hole.map_id_));
    const uint16_t rom_map_pos =
        hole.deleted ? 0xFFFF
                     : static_cast<uint16_t>(hole.map_pos_ >= 0x400
                                                 ? hole.map_pos_ - 0x400
                                                 : hole.map_pos_);
    RETURN_IF_ERROR(rom->WriteShort(
        static_cast<int>(desc.holes_pos_pc() + i * 2u), rom_map_pos));
    RETURN_IF_ERROR(
        rom->WriteByte(static_cast<int>(desc.holes_entrance_pc() + i),
                       hole.deleted ? 0xFF : hole.entrance_id_));
  }
  return absl::OkStatus();
}

bool HasExpandedEntranceTables(const Rom& rom,
                               const core::RomAddressOverrides& addresses) {
  if (rom.vector().size() <= OverworldCustomASMHasBeenApplied) {
    return false;
  }
  const auto version = OverworldVersionHelper::GetVersion(rom);
  if (version == OverworldVersion::kVanilla) {
    return false;
  }
  const auto flag_addr =
      addresses.GetAddress(core::RomAddressKey::kOverworldEntranceFlagExpanded)
          .value_or(kOverworldEntranceExpandedFlagPos);
  if (flag_addr >= rom.vector().size()) {
    return false;
  }
  return rom.data()[flag_addr] != 0xB8;
}

}  // namespace

void OverworldEntrance::UpdateMapProperties(uint16_t map_id,
                                            const void* context) {
  if (context != nullptr) {
    const auto* overworld = static_cast<const Overworld*>(context);
    if (const auto* map = overworld->overworld_map(map_id)) {
      const int raw_parent = map->parent();
      if (raw_parent >= 0 && raw_parent != 0xFF &&
          overworld->overworld_map(raw_parent) != nullptr) {
        map_id = static_cast<uint16_t>(raw_parent);
      }
    }
  }
  map_id_ = map_id;

  // Use normalized map_id for calculations (don't corrupt stored value)
  const uint8_t normalized_map_id = static_cast<uint8_t>(map_id % 0x40);
  const int mapX = normalized_map_id % 8;
  const int mapY = normalized_map_id / 8;

  // Update game coordinates from world coordinates
  game_x_ = std::clamp((x_ - (mapX * 512)) / 16, 0, 63);
  game_y_ = std::clamp((y_ - (mapY * 512)) / 16, 0, 63);

  // Calculate map position encoding for ROM save
  map_pos_ = static_cast<uint16_t>((((game_y_) << 6) | (game_x_ & 0x3F)) << 1);
}

absl::StatusOr<std::vector<OverworldEntrance>> LoadEntrances(Rom* rom) {
  return LoadEntrances(rom, core::RomSettings::Get().address_overrides());
}

absl::StatusOr<std::vector<OverworldEntrance>> LoadEntrances(
    Rom* rom, const core::RomAddressOverrides& addresses) {
  if (!rom)
    return absl::InvalidArgumentError("Cannot load entrances without a ROM");
  ASSIGN_OR_RETURN(const auto split_entrances,
                   rom::InspectSplitOverworldEntrances(*rom));
  if (split_entrances.has_value()) {
    return LoadExpandedEntrances(rom, *split_entrances);
  }
  std::vector<OverworldEntrance> entrances;
  int ow_entrance_map_ptr = kOverworldEntranceMap;
  int ow_entrance_pos_ptr = kOverworldEntrancePos;
  int ow_entrance_id_ptr = kOverworldEntranceEntranceId;
  int num_entrances = 129;

  // Check if expanded entrance data is actually present in ROM
  // The flag position should contain 0xB8 for vanilla, something else for
  // expanded
  const bool expanded = HasExpandedEntranceTables(*rom, addresses);
  if (expanded) {
    // ROM has expanded entrance data - use expanded addresses
    ow_entrance_map_ptr =
        addresses.GetAddress(core::RomAddressKey::kOverworldEntranceMapExpanded)
            .value_or(kOverworldEntranceMapExpanded);
    ow_entrance_pos_ptr =
        addresses.GetAddress(core::RomAddressKey::kOverworldEntrancePosExpanded)
            .value_or(kOverworldEntrancePosExpanded);
    ow_entrance_id_ptr =
        addresses.GetAddress(core::RomAddressKey::kOverworldEntranceIdExpanded)
            .value_or(kOverworldEntranceEntranceIdExpanded);
    num_entrances = 256;  // Expanded entrance count
  }
  // Otherwise use vanilla addresses (already set above)

  for (int i = 0; i < num_entrances; i++) {
    ASSIGN_OR_RETURN(auto map_id, rom->ReadWord(ow_entrance_map_ptr + (i * 2)));
    ASSIGN_OR_RETURN(auto map_pos,
                     rom->ReadWord(ow_entrance_pos_ptr + (i * 2)));
    ASSIGN_OR_RETURN(auto entrance_id, rom->ReadByte(ow_entrance_id_ptr + i));
    int p = map_pos >> 1;
    int x = (p % 64);
    int y = (p >> 6);
    const bool deleted = map_pos == 0xFFFF;
    const bool hole = expanded && !deleted && (map_id & 0x8000) != 0;
    // Preserve unused rows' raw map word; live expanded rows encode the
    // entrance kind separately from the area number.
    const uint16_t area = expanded && !deleted ? map_id & 0x7FFF : map_id;
    entrances.emplace_back((x * 16) + ((area % 8) * 512),
                           (y * 16) + (((area % 64) / 8) * 512), entrance_id,
                           area, map_pos, hole);
    entrances.back().deleted = deleted;
    entrances.back().entity_id_ = i;
  }

  return entrances;
}

absl::StatusOr<std::vector<OverworldEntrance>> LoadHoles(Rom* rom) {
  if (!rom)
    return absl::InvalidArgumentError("Cannot load holes without a ROM");
  ASSIGN_OR_RETURN(const auto expanded_desc, rom::InspectExpandedTables(*rom));
  if (expanded_desc.has_value() && expanded_desc->has_holes_64()) {
    return LoadExpandedHoles(rom, *expanded_desc);
  }
  constexpr int kNumHoles = 0x13;
  std::vector<OverworldEntrance> holes;
  for (int i = 0; i < kNumHoles; i++) {
    ASSIGN_OR_RETURN(auto map_id, rom->ReadWord(kOverworldHoleArea + (i * 2)));
    ASSIGN_OR_RETURN(auto map_pos, rom->ReadWord(kOverworldHolePos + (i * 2)));
    ASSIGN_OR_RETURN(auto entrance_id,
                     rom->ReadByte(kOverworldHoleEntrance + i));
    holes.push_back(DecodeHoleRecord(map_id, map_pos, entrance_id, i));
  }
  return holes;
}

absl::Status SaveEntrances(Rom* rom,
                           const std::vector<OverworldEntrance>& entrances,
                           bool expanded_entrances) {
  return SaveEntrances(rom, entrances, expanded_entrances,
                       core::RomSettings::Get().address_overrides());
}

absl::Status SaveEntrances(Rom* rom,
                           const std::vector<OverworldEntrance>& entrances,
                           bool expanded_entrances,
                           const core::RomAddressOverrides& addresses) {
  if (!rom)
    return absl::InvalidArgumentError("Cannot save entrances without a ROM");
  auto options = OverworldLayoutOptions::Defaults();
  options.address_overrides = addresses;
  options.entrance_expanded_flag_pc = static_cast<int>(
      addresses.GetAddress(core::RomAddressKey::kOverworldEntranceFlagExpanded)
          .value_or(kOverworldEntranceExpandedFlagPos));
  const auto layout = InspectOverworldLayout(*rom, options);
  RETURN_IF_ERROR(layout.CheckOperation(OverworldLayoutDomain::kEntities,
                                        OverworldLayoutOperation::kSerialize,
                                        -1, 0));
  ASSIGN_OR_RETURN(const auto split_entrances,
                   rom::InspectSplitOverworldEntrances(*rom));
  if (split_entrances.has_value()) {
    return SaveExpandedEntrances(rom, *split_entrances, entrances);
  }
  if (entrances.size() > (expanded_entrances
                              ? 256u
                              : static_cast<size_t>(kNumOverworldEntrances))) {
    return absl::InvalidArgumentError(
        "Too many records for the selected entrance table");
  }
  const size_t count = std::min<size_t>(
      expanded_entrances ? 256 : kNumOverworldEntrances, entrances.size());
  const size_t map_base =
      expanded_entrances
          ? addresses
                .GetAddress(core::RomAddressKey::kOverworldEntranceMapExpanded)
                .value_or(kOverworldEntranceMapExpanded)
          : kOverworldEntranceMap;
  const size_t pos_base =
      expanded_entrances
          ? addresses
                .GetAddress(core::RomAddressKey::kOverworldEntrancePosExpanded)
                .value_or(kOverworldEntrancePosExpanded)
          : kOverworldEntrancePos;
  const size_t id_base =
      expanded_entrances
          ? addresses
                .GetAddress(core::RomAddressKey::kOverworldEntranceIdExpanded)
                .value_or(kOverworldEntranceEntranceIdExpanded)
          : kOverworldEntranceEntranceId;
  const size_t size = rom->vector().size();
  for (const auto& range : {std::pair<size_t, size_t>{map_base, count * 2},
                            {pos_base, count * 2},
                            {id_base, count}}) {
    if (range.first > size || range.second > size - range.first) {
      return absl::OutOfRangeError(
          "ROM does not contain complete entrance tables");
    }
  }
  auto write_entrance = [&](int index, uint32_t map_addr, uint32_t pos_addr,
                            uint32_t id_addr) -> absl::Status {
    // Mirrors ZeldaFullEditor/Save.cs::SaveOWEntrances (see lines ~1081-1085)
    // where MapID and MapPos are written as 16-bit words and EntranceID as a
    // byte.
    const auto& record = entrances[index];
    const uint16_t map_word =
        expanded_entrances && !record.deleted
            ? (record.map_id_ & 0x7FFF) | (record.is_hole_ ? 0x8000 : 0)
            : record.map_id_;
    RETURN_IF_ERROR(rom->WriteShort(map_addr, map_word));
    RETURN_IF_ERROR(
        rom->WriteShort(pos_addr, record.deleted ? 0xFFFF : record.map_pos_));
    RETURN_IF_ERROR(rom->WriteByte(id_addr, entrances[index].entrance_id_));
    return absl::OkStatus();
  };

  // Write only the selected layout; inactive tables are not independent
  // storage and may have been repurposed by an expansion.
  for (size_t i = 0; i < count; ++i) {
    RETURN_IF_ERROR(
        write_entrance(i, map_base + i * 2, pos_base + i * 2, id_base + i));
  }

  return absl::OkStatus();
}

absl::Status SaveHoles(Rom* rom, const std::vector<OverworldEntrance>& holes) {
  if (!rom) {
    return absl::InvalidArgumentError("Cannot save holes without a ROM");
  }
  ASSIGN_OR_RETURN(const auto expanded_desc, rom::InspectExpandedTables(*rom));
  if (expanded_desc.has_value() && expanded_desc->has_holes_64()) {
    return SaveExpandedHoles(rom, *expanded_desc, holes);
  }
  if (holes.size() < kNumOverworldHoles) {
    return absl::InvalidArgumentError(
        "Saving holes requires a ROM and all 19 records");
  }
  const size_t size = rom->vector().size();
  if (size < kOverworldHolePos + kNumOverworldHoles * 2 ||
      size < kOverworldHoleArea + kNumOverworldHoles * 2 ||
      size < kOverworldHoleEntrance + kNumOverworldHoles) {
    return absl::OutOfRangeError("ROM does not contain complete hole tables");
  }
  if (size > OverworldCustomASMHasBeenApplied &&
      HasExpandedEntranceTables(*rom,
                                core::RomSettings::Get().address_overrides())) {
    return absl::FailedPreconditionError(
        "Expanded holes must be saved through their entrance table rows");
  }
  for (int i = 0; i < kNumOverworldHoles; ++i) {
    RETURN_IF_ERROR(
        rom->WriteShort(kOverworldHoleArea + (i * 2), holes[i].map_id_));

    // ZeldaFullEditor/Data/Overworld.cs::LoadHoles() adds 0x400 when loading
    // (see lines ~1006-1014). SaveOWEntrances subtracts it before writing
    // (Save.cs lines ~1088-1092). We replicate that here so vanilla ROMs
    // receive the expected values.
    uint16_t rom_map_pos =
        holes[i].deleted ? 0xFFFF
                         : static_cast<uint16_t>(holes[i].map_pos_ >= 0x400
                                                     ? holes[i].map_pos_ - 0x400
                                                     : holes[i].map_pos_);
    RETURN_IF_ERROR(rom->WriteShort(kOverworldHolePos + (i * 2), rom_map_pos));
    RETURN_IF_ERROR(
        rom->WriteByte(kOverworldHoleEntrance + i, holes[i].entrance_id_));
  }

  return absl::OkStatus();
}

}  // namespace yaze::zelda3
