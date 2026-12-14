#ifndef YAZE_ROM_EXPANDED_TABLES_DESCRIPTOR_H
#define YAZE_ROM_EXPANDED_TABLES_DESCRIPTOR_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "absl/status/statusor.h"

namespace yaze {
class Rom;
}  // namespace yaze

namespace yaze::rom {

inline constexpr uint32_t kExpandedTablesHeaderPc = 0x342000;
inline constexpr uint32_t kExpandedTablesHeaderSnes = 0x0068A000;
inline constexpr size_t kExpandedTablesHeaderBytes = 64;
inline constexpr uint16_t kExpandedTablesSupportedVersion = 1;
inline constexpr std::array<uint8_t, 4> kExpandedTablesMagic = {0x4F, 0x4F,
                                                                0x53, 0x58};

inline constexpr uint16_t kExpandedTablesFlagExits256 = 0x0001u;
inline constexpr uint16_t kExpandedTablesFlagOwEntrances256 = 0x0002u;
inline constexpr uint16_t kExpandedTablesFlagHoles64 = 0x0004u;
inline constexpr uint16_t kExpandedTablesFlagChests512 = 0x0008u;
inline constexpr uint16_t kExpandedTablesFlagDungeonIds16 = 0x0010u;
inline constexpr uint16_t kExpandedTablesSupportedFlagsMask = 0x001Fu;
inline constexpr uint16_t kExpandedTablesStageBReservedFlagsMask = 0x0300u;

inline constexpr uint16_t kExpandedExitCapacity = 256;
inline constexpr uint16_t kExpandedOwEntranceCapacity = 256;
inline constexpr uint8_t kExpandedOwEntranceBaseCount = 129;
inline constexpr uint16_t kExpandedOwEntranceMinExtPlaneBytes = 256;
inline constexpr uint16_t kExpandedHoleCapacity = 64;
inline constexpr uint16_t kExpandedChestCapacity = 512;
inline constexpr uint8_t kExpandedDungeonIdCapacity = 16;

// Pre-OOSX Oracle of Secrets overworld entrance overflow table (Bank $5E,
// scanned by Overworld/entrances.asm FindEntrance .check_expanded).
inline constexpr uint32_t kPreOosxOwEntranceBaseSnes = 0x001BB96Fu;
inline constexpr uint32_t kPreOosxOwEntranceExtSnes = 0x005E8000u;
inline constexpr uint32_t kPreOosxOwEntranceBasePc = 0x0DB96Fu;
inline constexpr uint32_t kPreOosxOwEntranceExtPc = 0x2F0000u;
inline constexpr uint32_t kPreOosxOwEntranceExpandedFlagPc = 0x0DB895u;
inline constexpr uint8_t kPreOosxOwEntranceVanillaFlagByte = 0xB8u;
inline constexpr uint16_t kPreOosxOwEntranceHardwareExtSlots = 128u;
inline constexpr uint16_t kPreOosxOwEntranceMaxAreaId = 0x00C0u;
inline constexpr uint16_t kPreOosxOwEntranceMaxTilePos = 0x2000u;

inline constexpr uint32_t kExpandedTablesReservedHighPcBegin = 0x344000;
inline constexpr uint32_t kExpandedTablesReservedHighPcEnd = 0x348000;
inline constexpr uint32_t kExpandedTablesReservedMetaPcBegin = 0x07FE80;
inline constexpr uint32_t kExpandedTablesReservedMetaPcEnd = 0x07FF00;

struct ExpandedTablesPcSpan {
  uint32_t pc_begin = 0;
  uint32_t pc_end = 0;  // exclusive

  bool empty() const { return pc_begin >= pc_end; }
  uint32_t size() const { return empty() ? 0u : (pc_end - pc_begin); }
  bool Contains(uint32_t pc) const { return pc >= pc_begin && pc < pc_end; }
};

struct ExpandedTablesDescriptor {
  uint16_t version = kExpandedTablesSupportedVersion;
  uint16_t flags = 0;
  uint16_t exit_capacity = 0;
  uint16_t ow_ent_capacity = 0;
  uint16_t hole_capacity = 0;
  uint16_t chest_capacity = 0;
  uint8_t dungeon_id_capacity = 0;
  uint8_t ow_ent_base_count = 0;
  uint16_t ow_ent_ext_plane_bytes = 0;

  uint32_t exits_base_snes = 0;
  uint32_t ow_ent_base_snes = 0;
  uint32_t ow_ent_ext_snes = 0;
  uint32_t holes_base_snes = 0;
  uint32_t chests_snes = 0;

  uint32_t stage_b_room_header_snes = 0;
  uint32_t stage_b_room_tables_snes = 0;
  uint16_t stage_b_room_count = 0;
  uint16_t stage_b_sram_kb = 0;
  uint32_t stage_b_ext_save_sram_snes = 0;

  ExpandedTablesPcSpan header_span;
  ExpandedTablesPcSpan exits_span;
  ExpandedTablesPcSpan ow_ent_base_span;
  ExpandedTablesPcSpan ow_ent_ext_span;
  ExpandedTablesPcSpan holes_span;
  ExpandedTablesPcSpan chests_span;

  bool has_exits_256() const {
    return (flags & kExpandedTablesFlagExits256) != 0;
  }
  bool has_ow_entrances_256() const {
    return (flags & kExpandedTablesFlagOwEntrances256) != 0;
  }
  bool has_holes_64() const {
    return (flags & kExpandedTablesFlagHoles64) != 0;
  }
  bool has_chests_512() const {
    return (flags & kExpandedTablesFlagChests512) != 0;
  }
  bool has_dungeon_ids_16() const {
    return (flags & kExpandedTablesFlagDungeonIds16) != 0;
  }

  // Contiguous SOA offsets for expanded overworld exits (23 bytes per slot).
  uint32_t exits_room_id_pc() const { return exits_span.pc_begin; }
  uint32_t exits_map_id_pc() const {
    return exits_span.pc_begin + 2u * exit_capacity;
  }
  uint32_t exits_vram_pc() const {
    return exits_span.pc_begin + 3u * exit_capacity;
  }
  uint32_t exits_y_scroll_pc() const {
    return exits_span.pc_begin + 5u * exit_capacity;
  }
  uint32_t exits_x_scroll_pc() const {
    return exits_span.pc_begin + 7u * exit_capacity;
  }
  uint32_t exits_y_player_pc() const {
    return exits_span.pc_begin + 9u * exit_capacity;
  }
  uint32_t exits_x_player_pc() const {
    return exits_span.pc_begin + 11u * exit_capacity;
  }
  uint32_t exits_y_camera_pc() const {
    return exits_span.pc_begin + 13u * exit_capacity;
  }
  uint32_t exits_x_camera_pc() const {
    return exits_span.pc_begin + 15u * exit_capacity;
  }
  uint32_t exits_scroll_mod_y_pc() const {
    return exits_span.pc_begin + 17u * exit_capacity;
  }
  uint32_t exits_scroll_mod_x_pc() const {
    return exits_span.pc_begin + 18u * exit_capacity;
  }
  uint32_t exits_door_type_1_pc() const {
    return exits_span.pc_begin + 19u * exit_capacity;
  }
  uint32_t exits_door_type_2_pc() const {
    return exits_span.pc_begin + 21u * exit_capacity;
  }

  // Split overworld entrances: base rows 0..128 + extended rows 129..255.
  uint32_t ow_ent_base_map_pc() const { return ow_ent_base_span.pc_begin; }
  uint32_t ow_ent_base_pos_pc() const {
    return ow_ent_base_span.pc_begin + 2u * ow_ent_base_count;
  }
  uint32_t ow_ent_base_id_pc() const {
    return ow_ent_base_span.pc_begin + 4u * ow_ent_base_count;
  }
  uint32_t ow_ent_ext_map_pc() const { return ow_ent_ext_span.pc_begin; }
  uint32_t ow_ent_ext_pos_pc() const {
    return ow_ent_ext_span.pc_begin + ow_ent_ext_plane_bytes;
  }
  uint32_t ow_ent_ext_id_pc() const {
    return ow_ent_ext_span.pc_begin + 2u * ow_ent_ext_plane_bytes;
  }
  uint16_t ow_ent_ext_capacity() const {
    return ow_ent_capacity > ow_ent_base_count
               ? static_cast<uint16_t>(ow_ent_capacity - ow_ent_base_count)
               : 0;
  }

  // Contiguous SOA offsets for expanded overworld holes (5 bytes per slot).
  uint32_t holes_pos_pc() const { return holes_span.pc_begin; }
  uint32_t holes_area_pc() const {
    return holes_span.pc_begin + 2u * hole_capacity;
  }
  uint32_t holes_entrance_pc() const {
    return holes_span.pc_begin + 4u * hole_capacity;
  }

  uint32_t chests_pc() const { return chests_span.pc_begin; }
};

bool HasExpandedTablesMagic(std::span<const uint8_t> rom_data);

bool ExpandedTablesSpansOverlap(const ExpandedTablesPcSpan& a,
                                const ExpandedTablesPcSpan& b);

absl::StatusOr<uint32_t> TryResolveExpandedTablesLoRomSpan(uint32_t snes_addr,
                                                           uint32_t byte_len,
                                                           size_t rom_size);

// Returns std::nullopt when no expanded-tables descriptor magic is present
// (leaving legacy/vanilla behavior completely unchanged). When the magic is
// present, validates the full 64-byte header, flags, capacities, LoROM spans,
// non-overlap invariants, and fails closed on any mismatch or corruption.
absl::StatusOr<std::optional<ExpandedTablesDescriptor>> InspectExpandedTables(
    std::span<const uint8_t> rom_data);

absl::StatusOr<std::optional<ExpandedTablesDescriptor>> InspectExpandedTables(
    const Rom& rom);

enum class SplitOverworldEntrancesSource {
  kOosxHeader,
  kPreOosxOverflowTable,
};

struct SplitOverworldEntrancesLayout {
  SplitOverworldEntrancesSource source =
      SplitOverworldEntrancesSource::kOosxHeader;
  uint16_t capacity = kExpandedOwEntranceCapacity;
  uint8_t base_count = kExpandedOwEntranceBaseCount;
  uint16_t ext_plane_bytes = kExpandedOwEntranceMinExtPlaneBytes;
  uint32_t base_snes = kPreOosxOwEntranceBaseSnes;
  uint32_t ext_snes = kPreOosxOwEntranceExtSnes;
  ExpandedTablesPcSpan base_span;
  ExpandedTablesPcSpan ext_span;

  bool is_oosx() const {
    return source == SplitOverworldEntrancesSource::kOosxHeader;
  }
  bool is_pre_oosx() const {
    return source == SplitOverworldEntrancesSource::kPreOosxOverflowTable;
  }

  uint32_t base_map_pc() const { return base_span.pc_begin; }
  uint32_t base_pos_pc() const { return base_span.pc_begin + 2u * base_count; }
  uint32_t base_id_pc() const { return base_span.pc_begin + 4u * base_count; }
  uint32_t ext_map_pc() const { return ext_span.pc_begin; }
  uint32_t ext_pos_pc() const { return ext_span.pc_begin + ext_plane_bytes; }
  uint32_t ext_id_pc() const {
    return ext_span.pc_begin + 2u * ext_plane_bytes;
  }
  uint16_t ext_capacity() const {
    return capacity > base_count ? static_cast<uint16_t>(capacity - base_count)
                                 : 0;
  }
};

// Resolves split 256-row overworld entrance storage (base rows 0..128 plus
// extended rows 129..255) from either an OOSX header (ow_entrances_256 flag)
// or a populated pre-OOSX Oracle overflow table at $5E:8000 (PC 0x2F0000..
// 0x2F02FF) matching Overworld/entrances.asm FindEntrance .check_expanded.
// Fails closed when an OOSX header is present but corrupt.
absl::StatusOr<std::optional<SplitOverworldEntrancesLayout>>
InspectSplitOverworldEntrances(std::span<const uint8_t> rom_data);

absl::StatusOr<std::optional<SplitOverworldEntrancesLayout>>
InspectSplitOverworldEntrances(const Rom& rom);

}  // namespace yaze::rom

#endif  // YAZE_ROM_EXPANDED_TABLES_DESCRIPTOR_H
