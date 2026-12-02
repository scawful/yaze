#include "zelda3/dungeon/room_header_allocator.h"

#include <algorithm>

#include "absl/strings/str_format.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::zelda3 {
namespace {

using Span = std::pair<uint32_t, uint32_t>;  // half-open PC range

bool Overlaps(const Span& a, const Span& b) {
  return a.first < b.second && b.first < a.second;
}

bool IsErased(std::span<const uint8_t> rom, uint32_t pc) {
  const uint8_t first = rom[pc];
  if (first != 0x00 && first != 0xFF) {
    return false;
  }
  return std::all_of(rom.begin() + pc, rom.begin() + pc + kRoomHeaderSize,
                     [first](uint8_t b) { return b == first; });
}

// Every byte range another room's header or pointer slot occupies.
std::vector<Span> CollectOccupiedRanges(std::span<const uint8_t> rom,
                                        int room_count, int room_id,
                                        int* header_count) {
  std::vector<Span> occupied;
  int headers = 0;
  for (int room = 0; room < room_count; ++room) {
    const auto slot = ResolveRoomHeaderSlot(rom, room);
    if (slot.ok()) {
      occupied.emplace_back(slot->slot_pc, slot->slot_pc + 2);
    }
    if (room == room_id) {
      continue;
    }
    const auto header_pc = ResolveRoomHeaderPc(rom, room);
    if (header_pc.ok()) {
      occupied.emplace_back(*header_pc, *header_pc + kRoomHeaderSize);
      ++headers;
    }
  }
  if (header_count != nullptr) {
    *header_count = headers;
  }
  return occupied;
}

}  // namespace

absl::StatusOr<RoomHeaderAllocationPlan> PlanRoomHeaderAllocation(
    std::span<const uint8_t> rom, int room_id, std::optional<int> template_room,
    const std::vector<DungeonStreamPcRange>& allocation_ranges) {
  const auto layout = ResolveDungeonRoomLayout(rom);
  if (!layout.ok()) {
    return layout.status();
  }
  if (!layout->contains_room(room_id)) {
    return absl::OutOfRangeError(
        absl::StrFormat("Room 0x%03X is outside the ROM's %d rooms", room_id,
                        layout->room_count));
  }
  if (allocation_ranges.empty()) {
    return absl::InvalidArgumentError(
        "Room header allocation needs at least one allocation range");
  }

  const auto slot = ResolveRoomHeaderSlot(rom, room_id);
  if (!slot.ok()) {
    return slot.status();
  }
  RoomHeaderAllocationPlan plan;
  plan.room_id = room_id;
  plan.slot_pc = slot->slot_pc;
  plan.bank = slot->bank;
  plan.old_word = internal::ReadRoomLayoutLe16(rom, slot->slot_pc);
  if (plan.old_word >= 0x8000) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room 0x%03X already has a header pointer ($%02X:%04X); only a null "
        "slot can get a new header",
        room_id, plan.bank, plan.old_word));
  }

  if (template_room.has_value()) {
    if (!layout->contains_room(*template_room)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Template room 0x%03X is outside the ROM's rooms", *template_room));
    }
    const auto template_pc = ResolveRoomHeaderPc(rom, *template_room);
    if (!template_pc.ok()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Template room 0x%03X has no header to copy", *template_room));
    }
    std::copy_n(rom.begin() + *template_pc, kRoomHeaderSize,
                plan.header_bytes.begin());
    plan.template_room = template_room;
  }

  const std::vector<Span> occupied = CollectOccupiedRanges(
      rom, layout->room_count, room_id, &plan.existing_header_count);

  // Bank window the 16-bit pointer can address: $bank:8000-$bank:FFFF.
  const uint32_t bank_begin_pc =
      static_cast<uint32_t>(plan.bank & 0x7Fu) * 0x8000u;
  const uint32_t bank_end_pc = bank_begin_pc + 0x8000u;

  for (const auto& range : allocation_ranges) {
    if (range.begin >= range.end) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Allocation range PC 0x%06X-0x%06X is empty",
                          range.begin, range.end));
    }
    const uint32_t begin = std::max(range.begin, bank_begin_pc);
    const uint32_t end = static_cast<uint32_t>(std::min<uint64_t>(
        {range.end, bank_end_pc, static_cast<uint64_t>(rom.size())}));
    for (uint32_t pc = begin; pc + kRoomHeaderSize <= end; ++pc) {
      const Span candidate{pc, pc + kRoomHeaderSize};
      const auto hit = std::find_if(
          occupied.begin(), occupied.end(),
          [&](const Span& used) { return Overlaps(candidate, used); });
      if (hit != occupied.end()) {
        // Skip past the occupied range in one step.
        pc = std::max(pc, hit->second) - 1;
        continue;
      }
      if (!IsErased(rom, pc)) {
        continue;
      }
      plan.header_pc = pc;
      plan.header_snes = PcToSnes(pc);
      plan.new_word = static_cast<uint16_t>(plan.header_snes & 0xFFFF);
      uint32_t check_pc = 0;
      if (!internal::TryResolveRoomLayoutLoRomSpan(
              rom, (static_cast<uint32_t>(plan.bank) << 16) | plan.new_word,
              kRoomHeaderSize, &check_pc) ||
          check_pc != pc) {
        continue;
      }
      return plan;
    }
  }
  return absl::ResourceExhaustedError(absl::StrFormat(
      "No erased 14-byte run free of existing headers inside the allocation "
      "range(s) in header bank $%02X",
      plan.bank));
}

absl::Status ApplyRoomHeaderAllocation(std::vector<uint8_t>& rom,
                                       const RoomHeaderAllocationPlan& plan) {
  if (static_cast<size_t>(plan.slot_pc) + 2 > rom.size() ||
      static_cast<size_t>(plan.header_pc) + kRoomHeaderSize > rom.size()) {
    return absl::OutOfRangeError("Room header plan is outside the ROM");
  }
  const std::span<const uint8_t> view(rom);
  const uint16_t current = internal::ReadRoomLayoutLe16(view, plan.slot_pc);
  if (current != plan.old_word) {
    return absl::AbortedError(absl::StrFormat(
        "Room 0x%03X header slot changed: expected $%04X, found $%04X",
        plan.room_id, plan.old_word, current));
  }
  if (!IsErased(view, plan.header_pc)) {
    return absl::AbortedError(absl::StrFormat(
        "Planned header bytes at PC 0x%06X are no longer erased",
        plan.header_pc));
  }

  std::copy(plan.header_bytes.begin(), plan.header_bytes.end(),
            rom.begin() + plan.header_pc);
  rom[plan.slot_pc] = static_cast<uint8_t>(plan.new_word & 0xFF);
  rom[plan.slot_pc + 1] = static_cast<uint8_t>(plan.new_word >> 8);

  const auto readback =
      ResolveRoomHeaderPc(std::span<const uint8_t>(rom), plan.room_id);
  if (!readback.ok() || *readback != plan.header_pc ||
      !std::equal(plan.header_bytes.begin(), plan.header_bytes.end(),
                  rom.begin() + plan.header_pc)) {
    return absl::InternalError(absl::StrFormat(
        "Room 0x%03X header readback did not resolve to PC 0x%06X",
        plan.room_id, plan.header_pc));
  }
  return absl::OkStatus();
}

}  // namespace yaze::zelda3
