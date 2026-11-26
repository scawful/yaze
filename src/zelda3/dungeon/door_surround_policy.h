#ifndef YAZE_ZELDA3_DUNGEON_DOOR_SURROUND_POLICY_H_
#define YAZE_ZELDA3_DUNGEON_DOOR_SURROUND_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "rom/snes.h"
#include "zelda3/dungeon/door_types.h"

namespace yaze::zelda3 {

// Read-only ABI for Oracle's default-off upper-door surround prototype.
// An unpatched ROM, unknown version, or malformed descriptor has no policy.
// The native helper and editor consume the same room/physical-face overrides.
class DoorSurroundPolicy {
 public:
  static std::optional<DoorSurroundPolicy> Decode(
      const std::vector<uint8_t>& data) {
    constexpr size_t kHook = 0x890D;
    constexpr size_t kBridge = 0xB558;
    if (data.size() < kBridge + 8 || data[kHook] != 0x22 ||
        data[kHook + 4] != 0xEA || data[kHook + 5] != 0xEA ||
        data[kHook + 6] != 0xEA || data[kBridge] != 0x20 ||
        data[kBridge + 1] != 0x16 || data[kBridge + 2] != 0x89 ||
        data[kBridge + 3] != 0x6B) {
      return std::nullopt;
    }
    const uint8_t version = data[kBridge + 7];
    uint32_t expected_bank = 0;
    const char* expected_magic = nullptr;
    size_t expected_room_count = 0;
    if (version == 1) {
      expected_bank = 0x2C0000;
      expected_magic = "DSR1";
      expected_room_count = 296;
    } else if (version == 2) {
      expected_bank = 0x5E0000;
      expected_magic = "DSR2";
      expected_room_count = 0x0110;
    } else {
      return std::nullopt;
    }

    const uint32_t address = data[kBridge + 4] | (data[kBridge + 5] << 8) |
                             (data[kBridge + 6] << 16);
    if ((address & 0xFF0000) != expected_bank || (address & 0x8000) == 0) {
      return std::nullopt;
    }
    const size_t table = SnesToPc(address);
    const size_t records_offset = 4 + 2 + expected_room_count + 2;
    if (table > data.size() || data.size() - table < records_offset + 4 ||
        data[table] != static_cast<uint8_t>(expected_magic[0]) ||
        data[table + 1] != static_cast<uint8_t>(expected_magic[1]) ||
        data[table + 2] != static_cast<uint8_t>(expected_magic[2]) ||
        data[table + 3] != static_cast<uint8_t>(expected_magic[3]) ||
        (data[table + 4] | (data[table + 5] << 8)) != expected_room_count) {
      return std::nullopt;
    }
    const size_t count_offset = table + records_offset - 2;
    const size_t count = data[count_offset] | (data[count_offset + 1] << 8);
    // Maximum 12 positions on four walls in each room.
    if (count > expected_room_count * 48 ||
        count > (data.size() - table - records_offset - 4) / 4 ||
        (address & 0xFFFF) + records_offset + count * 4 + 4 > 0x10000) {
      return std::nullopt;
    }
    const size_t end = table + records_offset + count * 4;
    if (data[end] != 0xFF || data[end + 1] != 0xFF || data[end + 2] != 0xFF ||
        data[end + 3] != 0xFF) {
      return std::nullopt;
    }
    DoorSurroundPolicy policy;
    policy.version_ = version;
    policy.enabled_rooms_.reserve(expected_room_count);
    for (size_t i = 0; i < expected_room_count; ++i) {
      if (data[table + 6 + i] > 1) {
        return std::nullopt;
      }
      policy.enabled_rooms_.push_back(data[table + 6 + i] != 0);
    }
    policy.exceptions_.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      const size_t entry = table + records_offset + i * 4;
      const uint16_t room = data[entry] | (data[entry + 1] << 8);
      const uint16_t face = data[entry + 2] | (data[entry + 3] << 8);
      if (room >= expected_room_count || (face & 0xFF0C) != 0 ||
          (face >> 4) >= 12) {
        return std::nullopt;
      }
      policy.exceptions_.emplace_back(room, face);
    }
    return policy;
  }

  uint8_t version() const { return version_; }
  size_t enabled_room_count() const { return enabled_rooms_.size(); }
  const std::vector<std::pair<uint16_t, uint16_t>>& exceptions() const {
    return exceptions_;
  }

  bool Applies(int room, DoorType type, DoorDirection direction,
               uint8_t position) const {
    if (room < 0 || room >= static_cast<int>(enabled_rooms_.size()) ||
        !enabled_rooms_[room] || position >= 12) {
      return false;
    }
    const bool ordinary_v1 =
        type == DoorType::NormalDoor || type == DoorType::DoubleSidedShutter ||
        type == DoorType::SmallKeyDoor || type == DoorType::BigKeyDoor;
    const bool ordinary_v2 =
        version_ >= 2 && (type == DoorType::BottomSidedShutter ||
                          type == DoorType::TopSidedShutter);
    if (!ordinary_v1 && !ordinary_v2) {
      return false;
    }
    const uint16_t face = (position << 4) | static_cast<uint8_t>(direction);
    for (const auto& [excluded_room, excluded_face] : exceptions_) {
      if (excluded_room == room && excluded_face == face) {
        return false;
      }
    }
    return true;
  }

 private:
  uint8_t version_ = 1;
  std::vector<bool> enabled_rooms_;
  std::vector<std::pair<uint16_t, uint16_t>> exceptions_;
};

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_DOOR_SURROUND_POLICY_H_
