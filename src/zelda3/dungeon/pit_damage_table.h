#ifndef YAZE_ZELDA3_DUNGEON_PIT_DAMAGE_TABLE_H_
#define YAZE_ZELDA3_DUNGEON_PIT_DAMAGE_TABLE_H_

#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

namespace yaze {
namespace zelda3 {

enum class PitDamageTableFormat : uint8_t {
  kUnknown = 0,
  kVanillaInline = 1,
  kHookedExtended = 2,
};

struct PitDamageRomInfo {
  PitDamageTableFormat format = PitDamageTableFormat::kUnknown;
  uint16_t max_offset = 0;
  uint32_t table_snes_address = 0;
  uint32_t hook_target_snes = 0;
};

// ROM-backed membership table for RoomsWithPitDamage (bank $07).
// Falling in a listed room deals damage; unlisted rooms use per-room pit
// destination metadata from the room header instead.
class PitDamageTable {
 public:
  static PitDamageRomInfo InspectRomFormat(const Rom& rom);
  static absl::Status LoadFromRom(Rom* rom, PitDamageTable* out);
  absl::Status SaveToRom(Rom* rom) const;

  PitDamageTableFormat source_format() const { return source_format_; }
  bool is_vanilla_inline() const {
    return source_format_ == PitDamageTableFormat::kVanillaInline;
  }
  bool is_hooked_extended() const {
    return source_format_ == PitDamageTableFormat::kHookedExtended;
  }
  uint32_t table_snes_address() const { return table_snes_address_; }
  uint32_t hook_target_snes() const { return hook_target_snes_; }

  const std::vector<uint16_t>& room_ids() const { return room_ids_; }
  bool Contains(uint16_t room_id) const;
  void SetRoomIds(std::vector<uint16_t> room_ids);
  absl::Status ReplaceRoomId(uint16_t old_room_id, uint16_t new_room_id);
  void MarkDirty() { dirty_ = true; }
  void ClearDirty() { dirty_ = false; }
  bool dirty() const { return dirty_; }

  void SetRoomCountLimit(int room_count) { max_room_count_ = room_count; }
  int room_count_limit() const { return max_room_count_; }

 private:
  std::vector<uint16_t> room_ids_;
  int max_room_count_ = kNumberOfRooms;
  PitDamageTableFormat source_format_ = PitDamageTableFormat::kVanillaInline;
  uint32_t table_snes_address_ = 0;
  uint32_t hook_target_snes_ = 0;
  bool dirty_ = false;
};

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_PIT_DAMAGE_TABLE_H_
