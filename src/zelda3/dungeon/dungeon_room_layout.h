#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_LAYOUT_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_LAYOUT_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"

namespace yaze::zelda3 {

inline constexpr int kLegacyDungeonRoomCount = 296;   // 0x128 (0x000-0x127)
inline constexpr int kMaxExpandedDungeonRooms = 320;  // 0x140 (0x000-0x13F)
inline constexpr uint32_t kExpandedRoomMetadataPc = 0x07FE80;
inline constexpr size_t kExpandedRoomMetadataSize = 32;
inline constexpr uint16_t kExpandedRoomMetadataVersion = 1;
inline constexpr uint32_t kLegacyMessagesIdDungeonPc = 0x3F61D;
inline constexpr uint8_t kSpritePointerTableBank = 0x09;

// Four-byte expanded dungeon room descriptor signature at PC 0x07FE80.
inline constexpr std::array<uint8_t, 4> kExpandedRoomMetadataMagic = {
    0x4F, 0x4F, 0x53, 0x52};

enum class DungeonRoomLayoutKind { kLegacy, kExpanded };

// Resolved dungeon room capacity and split-table metadata for the loaded ROM.
// Vanilla / unexpanded ROMs default to kLegacy (296 rooms, 0x000-0x127).
// When the 32-byte metadata block at PC 0x07FE80 is present, malformed headers
// or out-of-range table spans fail closed rather than silently dropping rooms.
struct DungeonRoomLayout {
  DungeonRoomLayoutKind kind = DungeonRoomLayoutKind::kLegacy;
  int room_count = kLegacyDungeonRoomCount;
  // Optional active regular dungeon entrance limit encoded at +0x10; zero
  // leaves the layout's default entrance count active.
  int regular_entrance_count = 0;
  uint32_t extended_sprite_pointer_snes = 0;
  uint32_t extended_sprite_pointer_pc = 0;
  uint32_t extended_message_table_snes = 0;
  uint32_t extended_message_table_pc = 0;

  bool is_expanded() const { return kind == DungeonRoomLayoutKind::kExpanded; }
  bool contains_room(int room_id) const {
    return room_id >= 0 && room_id < room_count;
  }
  int extra_room_count() const {
    return room_count > kLegacyDungeonRoomCount
               ? room_count - kLegacyDungeonRoomCount
               : 0;
  }
};

struct RoomSpritePointerSlot {
  uint32_t slot_pc = 0;
  uint8_t bank = kSpritePointerTableBank;
};

namespace internal {

inline uint16_t ReadRoomLayoutLe16(std::span<const uint8_t> data, size_t at) {
  return static_cast<uint16_t>(data[at]) |
         (static_cast<uint16_t>(data[at + 1]) << 8);
}

inline uint32_t ReadRoomLayoutLe32(std::span<const uint8_t> data, size_t at) {
  return static_cast<uint32_t>(data[at]) |
         (static_cast<uint32_t>(data[at + 1]) << 8) |
         (static_cast<uint32_t>(data[at + 2]) << 16) |
         (static_cast<uint32_t>(data[at + 3]) << 24);
}

inline bool TryResolveRoomLayoutLoRomSpan(std::span<const uint8_t> data,
                                          uint32_t snes, size_t byte_count,
                                          uint32_t* out_pc) {
  if ((snes >> 24) != 0u) {
    return false;
  }
  const uint8_t bank = static_cast<uint8_t>((snes >> 16) & 0xFFu);
  if ((bank & 0x7Fu) == 0x7Eu || (bank & 0x7Fu) == 0x7Fu) {
    return false;
  }
  const uint16_t addr = static_cast<uint16_t>(snes & 0xFFFFu);
  if (addr < 0x8000u) {
    return false;
  }
  const size_t bank_remaining = 0x10000u - static_cast<size_t>(addr);
  if (byte_count > bank_remaining) {
    return false;
  }
  const uint32_t pc =
      static_cast<uint32_t>(bank & 0x7Fu) * 0x8000u + (addr & 0x7FFFu);
  if (pc > data.size() || byte_count > data.size() - pc) {
    return false;
  }
  if (out_pc != nullptr) {
    *out_pc = pc;
  }
  return true;
}

inline bool RoomLayoutRangesOverlap(uint32_t a_begin, uint32_t a_size,
                                    uint32_t b_begin, uint32_t b_size) {
  if (a_size == 0 || b_size == 0) {
    return false;
  }
  const uint64_t a_end = static_cast<uint64_t>(a_begin) + a_size;
  const uint64_t b_end = static_cast<uint64_t>(b_begin) + b_size;
  return static_cast<uint64_t>(a_begin) < b_end &&
         static_cast<uint64_t>(b_begin) < a_end;
}

}  // namespace internal

// Resolves dungeon room layout metadata from raw ROM bytes without consulting
// process-global state.
inline absl::StatusOr<DungeonRoomLayout> ResolveDungeonRoomLayout(
    std::span<const uint8_t> data) {
  DungeonRoomLayout layout;
  if (data.size() <
          kExpandedRoomMetadataPc + kExpandedRoomMetadataMagic.size() ||
      !std::equal(kExpandedRoomMetadataMagic.begin(),
                  kExpandedRoomMetadataMagic.end(),
                  data.begin() + kExpandedRoomMetadataPc)) {
    return layout;
  }

  const auto malformed = [](const char* reason) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Unsupported or malformed expanded dungeon room metadata: %s", reason));
  };

  if (data.size() < kExpandedRoomMetadataPc + kExpandedRoomMetadataSize) {
    return malformed("descriptor truncated");
  }

  const uint16_t version =
      internal::ReadRoomLayoutLe16(data, kExpandedRoomMetadataPc + 0x04);
  if (version != kExpandedRoomMetadataVersion) {
    return malformed("unsupported descriptor version");
  }

  const uint16_t room_count =
      internal::ReadRoomLayoutLe16(data, kExpandedRoomMetadataPc + 0x06);
  if (room_count < kLegacyDungeonRoomCount ||
      room_count > kMaxExpandedDungeonRooms) {
    return malformed("room count outside supported range 296..320");
  }

  const uint32_t ext_spr_ptr_snes =
      internal::ReadRoomLayoutLe32(data, kExpandedRoomMetadataPc + 0x08);
  const uint32_t ext_msg_tbl_snes =
      internal::ReadRoomLayoutLe32(data, kExpandedRoomMetadataPc + 0x0C);
  const uint16_t ext_ent_count =
      internal::ReadRoomLayoutLe16(data, kExpandedRoomMetadataPc + 0x10);
  if (ext_ent_count != 0 && (ext_ent_count < 0x85 || ext_ent_count > 0x100)) {
    return malformed("entrance count outside supported range 133..256");
  }

  layout.kind = DungeonRoomLayoutKind::kExpanded;
  layout.room_count = static_cast<int>(room_count);
  layout.regular_entrance_count = static_cast<int>(ext_ent_count);

  const int extra_rooms = layout.extra_room_count();
  if (extra_rooms > 0) {
    const size_t table_bytes = static_cast<size_t>(extra_rooms) * 2u;
    uint32_t spr_pc = 0;
    if (((ext_spr_ptr_snes >> 16) & 0x7Fu) != kSpritePointerTableBank ||
        !internal::TryResolveRoomLayoutLoRomSpan(data, ext_spr_ptr_snes,
                                                 table_bytes, &spr_pc)) {
      return malformed("extended sprite pointer table invalid");
    }
    uint32_t msg_pc = 0;
    if (!internal::TryResolveRoomLayoutLoRomSpan(data, ext_msg_tbl_snes,
                                                 table_bytes, &msg_pc)) {
      return malformed("extended message ID table invalid");
    }
    if (internal::RoomLayoutRangesOverlap(
            spr_pc, static_cast<uint32_t>(table_bytes), kExpandedRoomMetadataPc,
            static_cast<uint32_t>(kExpandedRoomMetadataSize)) ||
        internal::RoomLayoutRangesOverlap(
            msg_pc, static_cast<uint32_t>(table_bytes), kExpandedRoomMetadataPc,
            static_cast<uint32_t>(kExpandedRoomMetadataSize)) ||
        internal::RoomLayoutRangesOverlap(
            spr_pc, static_cast<uint32_t>(table_bytes), msg_pc,
            static_cast<uint32_t>(table_bytes))) {
      return malformed("extended table spans overlap descriptor metadata");
    }
    layout.extended_sprite_pointer_snes = ext_spr_ptr_snes;
    layout.extended_sprite_pointer_pc = spr_pc;
    layout.extended_message_table_snes = ext_msg_tbl_snes;
    layout.extended_message_table_pc = msg_pc;
  }

  return layout;
}

inline int ResolveRoomCount(std::span<const uint8_t> data) {
  const auto layout = ResolveDungeonRoomLayout(data);
  return layout.ok() ? layout->room_count : kLegacyDungeonRoomCount;
}

inline bool IsValidDungeonRoomId(std::span<const uint8_t> data, int room_id) {
  return room_id >= 0 && room_id < ResolveRoomCount(data);
}

inline absl::StatusOr<uint32_t> ResolveRoomMessageIdPc(
    std::span<const uint8_t> rom_data, int room_id) {
  if (room_id < 0) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  if (room_id < kLegacyDungeonRoomCount) {
    const uint64_t msg_pc = static_cast<uint64_t>(kLegacyMessagesIdDungeonPc) +
                            static_cast<uint64_t>(room_id) * 2u;
    if (msg_pc + 2u > rom_data.size()) {
      return absl::OutOfRangeError("Message ID address out of range");
    }
    return static_cast<uint32_t>(msg_pc);
  }

  const auto layout = ResolveDungeonRoomLayout(rom_data);
  if (!layout.ok()) {
    return layout.status();
  }
  if (!layout->is_expanded() || room_id >= layout->room_count ||
      layout->extended_message_table_pc == 0) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  const uint64_t msg_pc =
      static_cast<uint64_t>(layout->extended_message_table_pc) +
      static_cast<uint64_t>(room_id - kLegacyDungeonRoomCount) * 2u;
  if (msg_pc + 2u > rom_data.size()) {
    return absl::OutOfRangeError("Extended message ID address out of range");
  }
  return static_cast<uint32_t>(msg_pc);
}

inline absl::StatusOr<RoomSpritePointerSlot> ResolveRoomSpritePointerSlot(
    std::span<const uint8_t> rom_data, int primary_table_pc, int room_id) {
  if (room_id < 0) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  if (room_id < kLegacyDungeonRoomCount) {
    if (primary_table_pc < 0) {
      return absl::OutOfRangeError("Sprite pointer table out of range");
    }
    const uint64_t slot_pc = static_cast<uint64_t>(primary_table_pc) +
                             static_cast<uint64_t>(room_id) * 2u;
    if (slot_pc + 2u > rom_data.size()) {
      return absl::OutOfRangeError("Sprite pointer slot out of range");
    }
    return RoomSpritePointerSlot{static_cast<uint32_t>(slot_pc),
                                 kSpritePointerTableBank};
  }

  const auto layout = ResolveDungeonRoomLayout(rom_data);
  if (!layout.ok()) {
    return layout.status();
  }
  if (!layout->is_expanded() || room_id >= layout->room_count ||
      layout->extended_sprite_pointer_pc == 0) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  const uint64_t slot_pc =
      static_cast<uint64_t>(layout->extended_sprite_pointer_pc) +
      static_cast<uint64_t>(room_id - kLegacyDungeonRoomCount) * 2u;
  if (slot_pc + 2u > rom_data.size()) {
    return absl::OutOfRangeError("Extended sprite pointer slot out of range");
  }
  const uint8_t bank = static_cast<uint8_t>(
      (layout->extended_sprite_pointer_snes >> 16) & 0x7Fu);
  return RoomSpritePointerSlot{static_cast<uint32_t>(slot_pc), bank};
}

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_LAYOUT_H_
