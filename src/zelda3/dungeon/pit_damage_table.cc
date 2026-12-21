#include "zelda3/dungeon/pit_damage_table.h"

#include <algorithm>
#include <vector>

#include "absl/strings/str_format.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

namespace yaze {
namespace zelda3 {
namespace {

constexpr uint8_t kOpLdxImmediate = 0xA2;
constexpr uint8_t kOpLdaDirectPage = 0xA5;
constexpr uint8_t kDpRoomId = 0xA0;
constexpr uint8_t kOpJml = 0x5C;
constexpr uint8_t kOpNop = 0xEA;
constexpr uint8_t kOpCmpLongX = 0xDF;

uint32_t ReadLongOperand(const std::vector<uint8_t>& rom_data, int pc_addr) {
  return static_cast<uint32_t>(rom_data[pc_addr]) |
         (static_cast<uint32_t>(rom_data[pc_addr + 1]) << 8) |
         (static_cast<uint32_t>(rom_data[pc_addr + 2]) << 16);
}

int PitTableEntryCount(uint8_t max_offset_byte) {
  return static_cast<int>(max_offset_byte) / 2 + 1;
}

int PitTableByteLength(uint8_t max_offset_byte) {
  return max_offset_byte + 2;
}

}  // namespace

PitDamageRomInfo PitDamageTable::InspectRomFormat(const Rom& rom) {
  PitDamageRomInfo info;
  if (!rom.is_loaded()) {
    return info;
  }
  const auto& rom_data = rom.vector();
  constexpr int kHookStartPc = kPitCount - 1;  // 0x394A5
  if (kHookStartPc < 0 ||
      kPitPointer + 2 >= static_cast<int>(rom_data.size())) {
    return info;
  }
  if (rom_data[kPitPointer - 1] != kOpCmpLongX) {
    return info;
  }
  info.table_snes_address = ReadLongOperand(rom_data, kPitPointer);

  if (rom_data[kHookStartPc] == kOpLdxImmediate &&
      rom_data[kHookStartPc + 3] == kOpLdaDirectPage &&
      rom_data[kHookStartPc + 4] == kDpRoomId) {
    const uint16_t max_offset =
        static_cast<uint16_t>(rom_data[kPitCount]) |
        (static_cast<uint16_t>(rom_data[kPitCount + 1]) << 8);
    if ((max_offset & 1u) != 0 || max_offset > 0x00FEu) {
      return info;
    }
    info.format = PitDamageTableFormat::kVanillaInline;
    info.max_offset = max_offset;
    return info;
  }

  if (rom_data[kHookStartPc] == kOpJml &&
      rom_data[kHookStartPc + 4] == kOpNop) {
    info.format = PitDamageTableFormat::kHookedExtended;
    info.hook_target_snes = ReadLongOperand(rom_data, kHookStartPc + 1);
    return info;
  }

  return info;
}

absl::Status PitDamageTable::LoadFromRom(Rom* rom, PitDamageTable* out) {
  if (!rom || !rom->is_loaded() || out == nullptr) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  const auto& rom_data = rom->vector();
  if (kPitCount - 1 < 0 ||
      kPitPointer + 2 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Pit count/pointer out of range");
  }

  const PitDamageRomInfo info = InspectRomFormat(*rom);
  if (info.format == PitDamageTableFormat::kHookedExtended) {
    // Oracle replaces LDX #$0070 / LDA $A0 at PC 0x394A5 with JML/NOP and
    // retargets CMP.l to an extended table (e.g. $33:F860). Do not interpret
    // the JML low byte at kPitCount (0x394A6) as a table offset or invent a
    // fixed word count without matching compiler evidence.
    out->room_ids_.clear();
    out->max_room_count_ = ResolveRoomCount(rom_data);
    out->source_format_ = PitDamageTableFormat::kHookedExtended;
    out->table_snes_address_ = info.table_snes_address;
    out->hook_target_snes_ = info.hook_target_snes;
    out->dirty_ = false;
    return absl::OkStatus();
  }
  if (info.format != PitDamageTableFormat::kVanillaInline) {
    out->room_ids_.clear();
    out->source_format_ = PitDamageTableFormat::kUnknown;
    out->table_snes_address_ = info.table_snes_address;
    out->hook_target_snes_ = 0;
    out->dirty_ = false;
    return absl::FailedPreconditionError(
        "Pit damage lookup at PC 0x394A5 does not match vanilla "
        "LDX/LDA/CMP.l or a recognized JML hook");
  }

  const uint8_t max_offset = static_cast<uint8_t>(info.max_offset & 0xFF);
  const int entry_count = PitTableEntryCount(max_offset);
  const int data_len = PitTableByteLength(max_offset);

  const int pit_ptr_snes = static_cast<int>(info.table_snes_address);
  const int pit_data_pc = SnesToPc(pit_ptr_snes);
  if (pit_data_pc < 0 ||
      pit_data_pc + data_len > static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Pit data region out of range");
  }

  std::vector<uint16_t> room_ids;
  room_ids.reserve(entry_count);
  for (int offset = 0; offset < data_len; offset += 2) {
    const int addr = pit_data_pc + offset;
    const uint16_t room_id = static_cast<uint16_t>(rom_data[addr]) |
                             (static_cast<uint16_t>(rom_data[addr + 1]) << 8);
    room_ids.push_back(room_id);
  }

  out->room_ids_ = std::move(room_ids);
  out->max_room_count_ = ResolveRoomCount(rom_data);
  out->source_format_ = PitDamageTableFormat::kVanillaInline;
  out->table_snes_address_ = info.table_snes_address;
  out->hook_target_snes_ = 0;
  out->dirty_ = false;
  return absl::OkStatus();
}

absl::Status PitDamageTable::SaveToRom(Rom* rom) const {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  const auto& rom_data = rom->vector();
  if (kPitCount - 1 < 0 ||
      kPitPointer + 2 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Pit count/pointer out of range");
  }
  const PitDamageRomInfo info = InspectRomFormat(*rom);
  if (source_format_ != PitDamageTableFormat::kVanillaInline ||
      info.format != PitDamageTableFormat::kVanillaInline) {
    return absl::FailedPreconditionError(
        "Refusing to write RoomsWithPitDamage because PC 0x394A5 is hooked "
        "or does not match vanilla LDX/LDA/CMP.l");
  }

  const uint8_t max_offset = static_cast<uint8_t>(info.max_offset & 0xFF);
  const int expected_entries = PitTableEntryCount(max_offset);
  const int data_len = PitTableByteLength(max_offset);
  if (static_cast<int>(room_ids_.size()) != expected_entries) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "PitDamageTable entry count %zu does not match ROM table capacity %d",
        room_ids_.size(), expected_entries));
  }
  const int max_rooms =
      rom->is_loaded() ? ResolveRoomCount(rom_data) : max_room_count_;
  std::vector<bool> seen(max_rooms, false);
  for (size_t index = 0; index < room_ids_.size(); ++index) {
    const uint16_t room_id = room_ids_[index];
    if (room_id >= max_rooms) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "PitDamageTable room 0x%03X at index %zu is outside the dungeon "
          "room range",
          room_id, index));
    }
    if (seen[room_id]) {
      return absl::AlreadyExistsError(absl::StrFormat(
          "PitDamageTable room 0x%03X appears more than once", room_id));
    }
    seen[room_id] = true;
  }

  const int pit_ptr_snes = static_cast<int>(info.table_snes_address);
  const int pit_data_pc = SnesToPc(pit_ptr_snes);
  if (pit_data_pc < 0 ||
      pit_data_pc + data_len > static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Pit data region out of range");
  }

  std::vector<uint8_t> encoded;
  encoded.reserve(data_len);
  for (uint16_t room_id : room_ids_) {
    encoded.push_back(static_cast<uint8_t>(room_id & 0xFF));
    encoded.push_back(static_cast<uint8_t>((room_id >> 8) & 0xFF));
  }
  return rom->WriteVector(pit_data_pc, encoded);
}

bool PitDamageTable::Contains(uint16_t room_id) const {
  return std::find(room_ids_.begin(), room_ids_.end(), room_id) !=
         room_ids_.end();
}

void PitDamageTable::SetRoomIds(std::vector<uint16_t> room_ids) {
  room_ids_ = std::move(room_ids);
  dirty_ = true;
}

absl::Status PitDamageTable::ReplaceRoomId(uint16_t old_room_id,
                                           uint16_t new_room_id) {
  if (new_room_id >= max_room_count_) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Replacement room 0x%03X is outside the dungeon room range",
        new_room_id));
  }

  auto old_it = std::find(room_ids_.begin(), room_ids_.end(), old_room_id);
  if (old_it == room_ids_.end()) {
    return absl::NotFoundError(absl::StrFormat(
        "Room 0x%03X is not in RoomsWithPitDamage", old_room_id));
  }

  if (old_room_id == new_room_id) {
    return absl::OkStatus();
  }

  if (Contains(new_room_id)) {
    return absl::AlreadyExistsError(absl::StrFormat(
        "Room 0x%03X is already in RoomsWithPitDamage", new_room_id));
  }

  *old_it = new_room_id;
  dirty_ = true;
  return absl::OkStatus();
}

}  // namespace zelda3
}  // namespace yaze
