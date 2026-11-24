#ifndef YAZE_ZELDA3_DUNGEON_OOSR2_ROOM_INSPECTION_H_
#define YAZE_ZELDA3_DUNGEON_OOSR2_ROOM_INSPECTION_H_

#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::zelda3 {

// The assembled OOSR v2 loaders use these exact split tables. Keep inspection
// independent of the editable room count until the stream allocators support
// both halves. An initialized shell can already have other resource owners.
class Oosr2RoomInspection {
 public:
  static constexpr int kSplit = 0x140;
  static constexpr int kCount = 0x150;

  static bool HasDescriptor(std::span<const uint8_t> rom) {
    return rom.size() >= kExpandedRoomMetadataPc + 6 &&
           std::equal(kExpandedRoomMetadataMagic.begin(),
                      kExpandedRoomMetadataMagic.end(),
                      rom.begin() + kExpandedRoomMetadataPc) &&
           internal::ReadRoomLayoutLe16(rom, kExpandedRoomMetadataPc + 4) == 2;
  }

  static absl::StatusOr<Oosr2RoomInspection> Open(
      std::span<const uint8_t> rom) {
    constexpr auto meta = kExpandedRoomMetadataPc;
    if (!HasDescriptor(rom) || rom.size() < meta + kExpandedRoomMetadataSize)
      return absl::FailedPreconditionError("Incomplete OOSR v2 descriptor");
    const auto word = [&](size_t offset) {
      return internal::ReadRoomLayoutLe16(rom, meta + offset);
    };
    const auto ptr = [&](size_t offset) {
      return internal::ReadRoomLayoutLe32(rom, meta + offset);
    };
    if (word(6) != kCount || word(0x12) != kSplit || ptr(8) != 0x09EABC ||
        ptr(0x0C) != 0x0FFEA0 || ptr(0x14) != 0x22FE00 ||
        ptr(0x18) != 0x09EC00 || ptr(0x1C) != 0x0FFEF0 ||
        (word(0x10) != 0 && (word(0x10) < 0x85 || word(0x10) > 0x100)))
      return absl::FailedPreconditionError("Unrecognized OOSR v2 table layout");
    // The end of the highest table ($22:FE50, 16 long door pointers)
    // bounds all table reads below, including rooms with no header yet.
    if (rom.size() < 0x117E80)
      return absl::OutOfRangeError("Truncated OOSR v2 room tables");
    return Oosr2RoomInspection(rom);
  }

  static uint32_t HeaderSlot(int room) {
    return room < kSplit ? 0x110000 + 2 * room : 0x117E00 + 2 * (room - kSplit);
  }
  static uint32_t ObjectSlot(int room) {
    return room < kSplit ? 0x0F8000 + 3 * room : 0x117E20 + 3 * (room - kSplit);
  }
  static uint32_t DoorSlot(int room) {
    return room < kSplit ? 0x0F83C0 + 3 * room : 0x117E50 + 3 * (room - kSplit);
  }

  struct RoomInfo {
    bool staged = false;
    bool empty_objects = false;
    uint8_t palette = 0;
    uint8_t blockset = 0;
    uint8_t spriteset = 0;
    uint16_t message = 0;
    uint32_t objects = 0;
    uint32_t doors = 0;
    uint32_t sprites = 0;
  };

  absl::StatusOr<RoomInfo> Read(int room) const {
    if (room < kLegacyDungeonRoomCount || room >= kCount)
      return absl::OutOfRangeError("Room outside the expanded matrix");
    const bool high = room >= kSplit;
    const int extended = room - (high ? kSplit : kLegacyDungeonRoomCount);
    const uint16_t header =
        internal::ReadRoomLayoutLe16(rom_, HeaderSlot(room));
    RoomInfo info;
    if (header == 0)
      return info;
    const uint32_t hdr = 0x220000u | header;
    const auto read_long = [&](size_t offset) -> uint32_t {
      return internal::ReadRoomLayoutLe16(rom_, offset) |
             (static_cast<uint32_t>(rom_[offset + 2]) << 16);
    };
    info.objects = read_long(ObjectSlot(room));
    info.doors = read_long(DoorSlot(room));
    info.sprites =
        0x090000u | internal::ReadRoomLayoutLe16(
                        rom_, (high ? 0x04EC00 : 0x04EABC) + 2 * extended);
    info.message = internal::ReadRoomLayoutLe16(
        rom_, (high ? 0x07FEF0 : 0x07FEA0) + 2 * extended);
    uint32_t header_pc, object_pc;
    if (!internal::TryResolveRoomLayoutLoRomSpan(rom_, hdr, 14, &header_pc) ||
        !internal::TryResolveRoomLayoutLoRomSpan(rom_, info.objects, 8,
                                                 &object_pc) ||
        !internal::TryResolveRoomLayoutLoRomSpan(rom_, info.doors, 2,
                                                 nullptr) ||
        !internal::TryResolveRoomLayoutLoRomSpan(rom_, info.sprites, 2,
                                                 nullptr))
      return absl::DataLossError("Invalid room resource pointer");
    info.staged = true;
    info.palette = rom_[header_pc + 1];
    info.blockset = rom_[header_pc + 2];
    info.spriteset = rom_[header_pc + 3];
    info.empty_objects =
        std::all_of(rom_.begin() + object_pc + 2, rom_.begin() + object_pc + 8,
                    [](uint8_t b) { return b == 0xFF; });
    return info;
  }

 private:
  explicit Oosr2RoomInspection(std::span<const uint8_t> rom) : rom_(rom) {}
  std::span<const uint8_t> rom_;
};
}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_OOSR2_ROOM_INSPECTION_H_
