#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_LAYOUT_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_LAYOUT_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"

namespace yaze::zelda3 {

inline constexpr int kLegacyDungeonRoomCount = 296;  // 0x128 (0x000-0x127)
// OOSR v1 split tables cover rooms 0x128..0x13F (up to 320 rooms total).
inline constexpr int kMaxOosrV1DungeonRooms = 320;  // 0x140 (0x000-0x13F)
// OOSR v2 adds a second split-table set for rooms 0x140..0x14F.
inline constexpr int kOosrV2RoomBase = 0x140;
inline constexpr int kOosrV2ExtraRoomCount = 16;
inline constexpr int kMaxOosrV2DungeonRooms = 336;  // 0x150 (0x000-0x14F)
// Largest room ID space any supported layout can resolve. Fixed per-room
// arrays sized from this constant hold every OOSR v1 and v2 room.
inline constexpr int kMaxExpandedDungeonRooms = kMaxOosrV2DungeonRooms;
inline constexpr uint32_t kExpandedRoomMetadataPc = 0x07FE80;
inline constexpr size_t kExpandedRoomMetadataSize = 32;
inline constexpr uint16_t kExpandedRoomMetadataVersion = 1;
inline constexpr uint16_t kExpandedRoomMetadataVersionV2 = 2;
inline constexpr uint32_t kLegacyMessagesIdDungeonPc = 0x3F61D;
inline constexpr uint8_t kSpritePointerTableBank = 0x09;

// Canonical OOSR v2 table addresses (Dungeons/expanded_rooms.asm). The v2
// loaders hard-code these, so the descriptor must match them exactly.
inline constexpr uint32_t kOosrV1SpritePointersSnes = 0x09EABC;
inline constexpr uint32_t kOosrV1MessageIdsSnes = 0x0FFEA0;
inline constexpr uint32_t kOosrV2HeaderPointersSnes = 0x22FE00;  // 16 x 16-bit
inline constexpr uint32_t kOosrV2ObjectPointersSnes = 0x22FE20;  // 16 x 24-bit
inline constexpr uint32_t kOosrV2DoorPointersSnes = 0x22FE50;    // 16 x 24-bit
inline constexpr uint32_t kOosrV2SpritePointersSnes = 0x09EC00;  // 16 x 16-bit
inline constexpr uint32_t kOosrV2MessageIdsSnes = 0x0FFEF0;      // 16 x 16-bit

// Four-byte expanded dungeon room descriptor signature at PC 0x07FE80.
inline constexpr std::array<uint8_t, 4> kExpandedRoomMetadataMagic = {
    0x4F, 0x4F, 0x53, 0x52};

enum class DungeonRoomLayoutKind { kLegacy, kExpanded };

// Resolved dungeon room capacity and split-table metadata for the loaded ROM.
// Vanilla / unexpanded ROMs default to kLegacy (296 rooms, 0x000-0x127).
// When the 32-byte metadata block at PC 0x07FE80 is present, malformed headers
// or out-of-range table spans fail closed rather than silently dropping rooms.
//
// OOSR v1 (version 1, 296..320 rooms) stores rooms 0x128.. in one extended
// sprite/message table pair. OOSR v2 (version 2, 296..336 rooms) keeps those
// v1 tables for 0x128..0x13F and adds a separate header/object/door/sprite/
// message table set for 0x140..0x14F; those rooms are never contiguous with
// the vanilla pointer tables.
struct DungeonRoomLayout {
  DungeonRoomLayoutKind kind = DungeonRoomLayoutKind::kLegacy;
  // Descriptor schema version; zero for vanilla / unexpanded ROMs.
  uint16_t version = 0;
  int room_count = kLegacyDungeonRoomCount;
  // Optional active regular dungeon entrance limit encoded at +0x10; zero
  // leaves the layout's default entrance count active.
  int regular_entrance_count = 0;
  // v1 split tables for rooms 0x128..min(room_count, 0x140)-1.
  uint32_t extended_sprite_pointer_snes = 0;
  uint32_t extended_sprite_pointer_pc = 0;
  uint32_t extended_message_table_snes = 0;
  uint32_t extended_message_table_pc = 0;
  // v2 split tables for rooms 0x140..room_count-1 (zero unless version 2 and
  // room_count > 0x140). All v2 tables are indexed by (room - 0x140).
  uint32_t v2_header_pointer_snes = 0;
  uint32_t v2_header_pointer_pc = 0;
  uint32_t v2_object_pointer_snes = 0;
  uint32_t v2_object_pointer_pc = 0;
  uint32_t v2_door_pointer_snes = 0;
  uint32_t v2_door_pointer_pc = 0;
  uint32_t v2_sprite_pointer_snes = 0;
  uint32_t v2_sprite_pointer_pc = 0;
  uint32_t v2_message_table_snes = 0;
  uint32_t v2_message_table_pc = 0;

  bool is_expanded() const { return kind == DungeonRoomLayoutKind::kExpanded; }
  bool contains_room(int room_id) const {
    return room_id >= 0 && room_id < room_count;
  }
  // Rooms served by the v1 extended sprite/message tables (0x128..0x13F).
  // Sizes `extended_sprite_pointer_*` / `extended_message_table_*`.
  int extra_room_count() const {
    const int v1_end = std::min(room_count, kMaxOosrV1DungeonRooms);
    return v1_end > kLegacyDungeonRoomCount ? v1_end - kLegacyDungeonRoomCount
                                            : 0;
  }
  // Rooms beyond the vanilla table, regardless of which table set serves them.
  int total_extra_room_count() const {
    return room_count > kLegacyDungeonRoomCount
               ? room_count - kLegacyDungeonRoomCount
               : 0;
  }
  // Rooms served by the v2 split tables (0x140..0x14F).
  int v2_room_count() const {
    return version >= kExpandedRoomMetadataVersionV2 &&
                   room_count > kOosrV2RoomBase
               ? room_count - kOosrV2RoomBase
               : 0;
  }
  bool has_v2_tables() const { return v2_room_count() > 0; }
  // True when `room_id` is addressed through the v2 split tables.
  bool uses_v2_tables(int room_id) const {
    return has_v2_tables() && room_id >= kOosrV2RoomBase &&
           room_id < room_count;
  }
  // Pot-item pointers only exist for the contiguous 0x000..0x13F table.
  int pot_item_room_count() const {
    return std::min(room_count, kMaxOosrV1DungeonRooms);
  }
  // Contiguous vanilla-style object/door pointer tables hold 0x000..0x13F.
  int contiguous_room_count() const { return pot_item_room_count(); }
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
  if (version != kExpandedRoomMetadataVersion &&
      version != kExpandedRoomMetadataVersionV2) {
    return malformed("unsupported descriptor version");
  }
  const bool is_v2 = version == kExpandedRoomMetadataVersionV2;
  const int max_rooms = is_v2 ? kMaxOosrV2DungeonRooms : kMaxOosrV1DungeonRooms;

  const uint16_t room_count =
      internal::ReadRoomLayoutLe16(data, kExpandedRoomMetadataPc + 0x06);
  if (room_count < kLegacyDungeonRoomCount || room_count > max_rooms) {
    return malformed(is_v2 ? "room count outside supported range 296..336"
                           : "room count outside supported range 296..320");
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
  layout.version = version;
  layout.room_count = static_cast<int>(room_count);
  layout.regular_entrance_count = static_cast<int>(ext_ent_count);

  struct Span {
    uint32_t pc = 0;
    uint32_t size = 0;
  };
  std::array<Span, 8> spans{};
  size_t span_count = 0;
  spans[span_count++] = {static_cast<uint32_t>(kExpandedRoomMetadataPc),
                         static_cast<uint32_t>(kExpandedRoomMetadataSize)};

  const int v1_rooms = layout.extra_room_count();
  if (v1_rooms > 0) {
    const size_t table_bytes = static_cast<size_t>(v1_rooms) * 2u;
    if (is_v2 && (ext_spr_ptr_snes != kOosrV1SpritePointersSnes ||
                  ext_msg_tbl_snes != kOosrV1MessageIdsSnes)) {
      return malformed("v1 split-table pointers do not match OOSR v2 layout");
    }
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
    layout.extended_sprite_pointer_snes = ext_spr_ptr_snes;
    layout.extended_sprite_pointer_pc = spr_pc;
    layout.extended_message_table_snes = ext_msg_tbl_snes;
    layout.extended_message_table_pc = msg_pc;
    spans[span_count++] = {spr_pc, static_cast<uint32_t>(table_bytes)};
    spans[span_count++] = {msg_pc, static_cast<uint32_t>(table_bytes)};
  }

  if (layout.has_v2_tables()) {
    const uint16_t ext2_base =
        internal::ReadRoomLayoutLe16(data, kExpandedRoomMetadataPc + 0x12);
    if (ext2_base != kOosrV2RoomBase) {
      return malformed("v2 room base is not 0x0140");
    }
    const uint32_t hdr_snes =
        internal::ReadRoomLayoutLe32(data, kExpandedRoomMetadataPc + 0x14);
    const uint32_t spr_snes =
        internal::ReadRoomLayoutLe32(data, kExpandedRoomMetadataPc + 0x18);
    const uint32_t msg_snes =
        internal::ReadRoomLayoutLe32(data, kExpandedRoomMetadataPc + 0x1C);
    if (hdr_snes != kOosrV2HeaderPointersSnes ||
        spr_snes != kOosrV2SpritePointersSnes ||
        msg_snes != kOosrV2MessageIdsSnes) {
      return malformed("v2 split-table pointers do not match OOSR v2 layout");
    }
    // The v2 loaders index all five tables for the full 16-room window even
    // when the descriptor's room count only enables a prefix of it.
    constexpr uint32_t kHeaderBytes = kOosrV2ExtraRoomCount * 2u;
    constexpr uint32_t kLongBytes = kOosrV2ExtraRoomCount * 3u;
    constexpr uint32_t kWordBytes = kOosrV2ExtraRoomCount * 2u;
    uint32_t hdr_pc = 0, obj_pc = 0, door_pc = 0, spr_pc = 0, msg_pc = 0;
    if (!internal::TryResolveRoomLayoutLoRomSpan(
            data, kOosrV2HeaderPointersSnes, kHeaderBytes, &hdr_pc) ||
        !internal::TryResolveRoomLayoutLoRomSpan(
            data, kOosrV2ObjectPointersSnes, kLongBytes, &obj_pc) ||
        !internal::TryResolveRoomLayoutLoRomSpan(data, kOosrV2DoorPointersSnes,
                                                 kLongBytes, &door_pc)) {
      return malformed("v2 header/object/door pointer tables invalid");
    }
    if (((spr_snes >> 16) & 0x7Fu) != kSpritePointerTableBank ||
        !internal::TryResolveRoomLayoutLoRomSpan(data, spr_snes, kWordBytes,
                                                 &spr_pc)) {
      return malformed("v2 sprite pointer table invalid");
    }
    if (!internal::TryResolveRoomLayoutLoRomSpan(data, msg_snes, kWordBytes,
                                                 &msg_pc)) {
      return malformed("v2 message ID table invalid");
    }
    layout.v2_header_pointer_snes = hdr_snes;
    layout.v2_header_pointer_pc = hdr_pc;
    layout.v2_object_pointer_snes = kOosrV2ObjectPointersSnes;
    layout.v2_object_pointer_pc = obj_pc;
    layout.v2_door_pointer_snes = kOosrV2DoorPointersSnes;
    layout.v2_door_pointer_pc = door_pc;
    layout.v2_sprite_pointer_snes = spr_snes;
    layout.v2_sprite_pointer_pc = spr_pc;
    layout.v2_message_table_snes = msg_snes;
    layout.v2_message_table_pc = msg_pc;
    spans[span_count++] = {hdr_pc, kHeaderBytes};
    spans[span_count++] = {obj_pc, kLongBytes};
    spans[span_count++] = {door_pc, kLongBytes};
    spans[span_count++] = {spr_pc, kWordBytes};
    spans[span_count++] = {msg_pc, kWordBytes};
  }

  for (size_t i = 0; i < span_count; ++i) {
    for (size_t j = i + 1; j < span_count; ++j) {
      if (internal::RoomLayoutRangesOverlap(spans[i].pc, spans[i].size,
                                            spans[j].pc, spans[j].size)) {
        return malformed("extended table spans overlap descriptor metadata");
      }
    }
  }

  return layout;
}

inline int ResolveRoomCount(std::span<const uint8_t> data) {
  const auto layout = ResolveDungeonRoomLayout(data);
  return layout.ok() ? layout->room_count : kLegacyDungeonRoomCount;
}

inline int ResolveContiguousRoomCount(std::span<const uint8_t> data) {
  return std::min(ResolveRoomCount(data), kMaxOosrV1DungeonRooms);
}

inline bool IsValidDungeonRoomId(std::span<const uint8_t> data, int room_id) {
  return room_id >= 0 && room_id < ResolveRoomCount(data);
}

// PC address of the 16-bit Bank-$22 header pointer, 24-bit object pointer or
// 24-bit door pointer slot for a room served by the OOSR v2 split tables.
// Returns nullopt for rooms below 0x140 or for layouts without v2 tables; those
// rooms use the vanilla-style contiguous tables.
inline std::optional<uint32_t> ResolveV2RoomHeaderSlotPc(
    const DungeonRoomLayout& layout, int room_id) {
  if (!layout.uses_v2_tables(room_id)) {
    return std::nullopt;
  }
  return layout.v2_header_pointer_pc +
         static_cast<uint32_t>(room_id - kOosrV2RoomBase) * 2u;
}

inline std::optional<uint32_t> ResolveV2RoomObjectSlotPc(
    const DungeonRoomLayout& layout, int room_id) {
  if (!layout.uses_v2_tables(room_id)) {
    return std::nullopt;
  }
  return layout.v2_object_pointer_pc +
         static_cast<uint32_t>(room_id - kOosrV2RoomBase) * 3u;
}

inline std::optional<uint32_t> ResolveV2RoomDoorSlotPc(
    const DungeonRoomLayout& layout, int room_id) {
  if (!layout.uses_v2_tables(room_id)) {
    return std::nullopt;
  }
  return layout.v2_door_pointer_pc +
         static_cast<uint32_t>(room_id - kOosrV2RoomBase) * 3u;
}

// True when the dungeon loaders at $01:B5DC (header), $01:874B (objects) and
// $01:B6CB (doors) still carry their vanilla `LDA long,X` operands pointing at
// the contiguous authoring tables. Asar's OOSR v2 build replaces them with JSL
// dispatchers, so a v2 ROM without these operands is compiled output.
inline bool HasStagedSplitRoomLoaderOperands(std::span<const uint8_t> b) {
  const auto long_at = [&](size_t at) {
    return static_cast<uint32_t>(b[at]) |
           (static_cast<uint32_t>(b[at + 1]) << 8) |
           (static_cast<uint32_t>(b[at + 2]) << 16);
  };
  return b.size() > 0xB6CE && b[0xB5DC] == 0xBF &&
         long_at(0xB5DD) == 0x228000 && b[0xB5E7] == 0x22 &&
         b[0x874B] == 0xBF && long_at(0x874C) == 0x1F8000 &&
         b[0xB6CB] == 0xBF && long_at(0xB6CC) == 0x1F83C0;
}

// A ROM with an OOSR v2 descriptor whose loaders were rewritten by the build.
// Its room tables are read-only: edits belong in the staged authoring ROM.
inline bool IsCompiledSplitTableRom(std::span<const uint8_t> b) {
  const auto layout = ResolveDungeonRoomLayout(b);
  return layout.ok() && layout->version >= kExpandedRoomMetadataVersionV2 &&
         !HasStagedSplitRoomLoaderOperands(b);
}

// PC of the 16-bit room header pointer slot and the bank its value lives in.
// Rooms 0x140.. use the OOSR v2 split table. Every other room indexes the
// contiguous table named by the long operand at $01:B5DD (bank at $01:B5E7);
// compiled v2 ROMs hard-code that table at $22:8000.
struct RoomHeaderSlot {
  uint32_t slot_pc = 0;
  uint8_t bank = 0;
};

inline absl::StatusOr<RoomHeaderSlot> ResolveRoomHeaderSlot(
    std::span<const uint8_t> b, int room_id) {
  constexpr size_t kTablePointerPc = 0xB5DD;
  constexpr size_t kBankPc = 0xB5E7;
  const auto resolved = ResolveDungeonRoomLayout(b);
  if (!resolved.ok()) {
    return resolved.status();
  }
  const DungeonRoomLayout& layout = *resolved;
  if (!layout.contains_room(room_id)) {
    return absl::OutOfRangeError(
        absl::StrFormat("Room ID out of range: 0x%03X", room_id));
  }
  RoomHeaderSlot slot;
  const bool v2 = layout.version >= kExpandedRoomMetadataVersionV2;
  if (const auto v2_slot = ResolveV2RoomHeaderSlotPc(layout, room_id)) {
    slot.slot_pc = *v2_slot;
    slot.bank = static_cast<uint8_t>((kOosrV2HeaderPointersSnes >> 16) & 0x7F);
  } else if (v2 && !HasStagedSplitRoomLoaderOperands(b)) {
    slot.slot_pc = 0x110000u + static_cast<uint32_t>(room_id) * 2u;
    slot.bank = static_cast<uint8_t>((kOosrV2HeaderPointersSnes >> 16) & 0x7F);
  } else {
    if (b.size() < kTablePointerPc + 3 || b.size() <= kBankPc) {
      return absl::OutOfRangeError("Room header pointer out of range");
    }
    const uint32_t table_snes = static_cast<uint32_t>(b[kTablePointerPc]) |
                                (b[kTablePointerPc + 1] << 8) |
                                (b[kTablePointerPc + 2] << 16);
    uint32_t table_pc = 0;
    if (!internal::TryResolveRoomLayoutLoRomSpan(
            b, table_snes, static_cast<size_t>(room_id + 1) * 2u, &table_pc)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Invalid room header pointer table: 0x%06X", table_snes));
    }
    slot.slot_pc = table_pc + static_cast<uint32_t>(room_id) * 2u;
    slot.bank = b[kBankPc];
  }
  if (static_cast<size_t>(slot.slot_pc) + 2u > b.size()) {
    return absl::OutOfRangeError("Room header pointer slot out of range");
  }
  return slot;
}

// PC of a room's 14-byte header. Fails for null or out-of-ROM pointers.
inline absl::StatusOr<uint32_t> ResolveRoomHeaderPc(std::span<const uint8_t> b,
                                                    int room_id) {
  const auto resolved = ResolveRoomHeaderSlot(b, room_id);
  if (!resolved.ok()) {
    return resolved.status();
  }
  const RoomHeaderSlot& slot = *resolved;
  const uint16_t word = internal::ReadRoomLayoutLe16(b, slot.slot_pc);
  uint32_t pc = 0;
  if (word < 0x8000 ||
      !internal::TryResolveRoomLayoutLoRomSpan(
          b, (static_cast<uint32_t>(slot.bank) << 16) | word, 14, &pc)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Room 0x%03X header pointer is invalid", room_id));
  }
  return pc;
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
  if (!layout->is_expanded() || room_id >= layout->room_count) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  uint64_t table_pc = 0;
  uint64_t index = 0;
  if (layout->uses_v2_tables(room_id)) {
    table_pc = layout->v2_message_table_pc;
    index = static_cast<uint64_t>(room_id - kOosrV2RoomBase);
  } else {
    table_pc = layout->extended_message_table_pc;
    index = static_cast<uint64_t>(room_id - kLegacyDungeonRoomCount);
  }
  if (table_pc == 0) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  const uint64_t msg_pc = table_pc + index * 2u;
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
  if (!layout->is_expanded() || room_id >= layout->room_count) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  uint64_t table_pc = 0;
  uint64_t index = 0;
  uint32_t table_snes = 0;
  if (layout->uses_v2_tables(room_id)) {
    table_pc = layout->v2_sprite_pointer_pc;
    table_snes = layout->v2_sprite_pointer_snes;
    index = static_cast<uint64_t>(room_id - kOosrV2RoomBase);
  } else {
    table_pc = layout->extended_sprite_pointer_pc;
    table_snes = layout->extended_sprite_pointer_snes;
    index = static_cast<uint64_t>(room_id - kLegacyDungeonRoomCount);
  }
  if (table_pc == 0) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  const uint64_t slot_pc = table_pc + index * 2u;
  if (slot_pc + 2u > rom_data.size()) {
    return absl::OutOfRangeError("Extended sprite pointer slot out of range");
  }
  const uint8_t bank = static_cast<uint8_t>((table_snes >> 16) & 0x7Fu);
  return RoomSpritePointerSlot{static_cast<uint32_t>(slot_pc), bank};
}

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_ROOM_LAYOUT_H_
