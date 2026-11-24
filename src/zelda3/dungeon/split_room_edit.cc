#include "zelda3/dungeon/split_room_edit.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <span>
#include "rom/rom.h"
#include "rom/transaction.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {
namespace {
using Layout = Oosr2RoomInspection;
// The staged split-table layout allocates room streams in this subrange
// of bank $A7. The tail from $FFEF onward is reserved.
constexpr uint32_t kObjectBegin = 0x13F100, kObjectEnd = 0x13FFEF;
uint32_t ReadLong(std::span<const uint8_t> bytes, uint32_t pc) {
  return internal::ReadRoomLayoutLe16(bytes, pc) |
         (uint32_t{bytes[pc + 2]} << 16);
}
uint32_t LoRomPc(uint32_t addr) {
  return ((addr >> 16) & 0x7F) * 0x8000 + (addr & 0x7FFF);
}
std::vector<uint8_t> LongBytes(uint32_t value) {
  return {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8),
          static_cast<uint8_t>(value >> 16)};
}
struct ObjectArena {
  uint32_t next = kObjectBegin;
  std::map<uint32_t, DungeonObjectStreamExtent> streams;
};
absl::StatusOr<ObjectArena> InspectObjectArena(std::span<const uint8_t> bytes) {
  if (bytes.size() < kObjectEnd)
    return absl::OutOfRangeError("Truncated bank $A7");
  std::set<uint32_t> objects, doors;
  for (int room = 0; room < Layout::kCount; ++room) {
    for (auto [slot, pointers] : {std::pair{Layout::ObjectSlot(room), &objects},
                                  std::pair{Layout::DoorSlot(room), &doors}}) {
      const uint32_t pointer = ReadLong(bytes, slot);
      if ((pointer & 0x7F8000) == 0x278000) {
        const uint32_t pc = LoRomPc(pointer);
        if (pc < kObjectEnd)
          pointers->insert(pc);
      }
    }
  }
  ObjectArena arena;
  for (auto it = objects.begin(); it != objects.end(); ++it) {
    const uint32_t pc = *it;
    const auto next = std::next(it);
    const uint32_t limit = next == objects.end() ? kObjectEnd : *next;
    ASSIGN_OR_RETURN(auto extent,
                     InspectDungeonObjectBytes(bytes.subspan(pc, limit - pc)));
    arena.streams.emplace(pc, extent);
    arena.next = std::max(arena.next, pc + extent.size);
  }
  // Door resources may have a separate owner. Include their last $FFFF word
  // even when no current object pointer names that resource.
  for (uint32_t pc : doors) {
    while (pc + 2 <= kObjectEnd &&
           internal::ReadRoomLayoutLe16(bytes, pc) != 0xFFFF)
      pc += 2;
    if (pc + 2 > kObjectEnd)
      return absl::DataLossError("Unterminated bank $A7 door list");
    arena.next = std::max(arena.next, pc + 2);
  }
  return arena;
}
bool HasZeroSpace(std::span<const uint8_t> bytes, uint32_t pc, uint32_t limit,
                  size_t length) {
  return pc <= limit && limit <= bytes.size() && length <= limit - pc &&
         std::all_of(bytes.begin() + pc, bytes.begin() + pc + length,
                     [](uint8_t b) { return b == 0; });
}
absl::StatusOr<uint32_t> NextHeader(std::span<const uint8_t> bytes) {
  constexpr uint32_t begin = 0x113680, limit = 0x117E00, length = 14;
  uint32_t next = begin;
  for (int r = 0; r < Layout::kCount; ++r) {
    const auto header =
        internal::ReadRoomLayoutLe16(bytes, Layout::HeaderSlot(r));
    if (header == 0)
      continue;
    if (header < 0x8000)
      return absl::DataLossError("Invalid room header pointer");
    const uint32_t pc = LoRomPc(0x220000 | header);
    if (pc < limit && pc + length > begin)
      next = std::max(next, pc + length);
  }
  if (!HasZeroSpace(bytes, next, limit, length))
    return absl::ResourceExhaustedError(
        "No verified space for an expanded room header");
  return next;
}
absl::Status CheckEmptyCreationSlot(const Rom& rom, int room) {
  if (room != kQualifiedSplitRoomCreationSlot)
    return absl::FailedPreconditionError(
        "This room slot has not been qualified for creation");
  const auto& b = rom.vector();
  constexpr std::array<uint8_t, 10> placeholder{0,    0,    0xFF, 0xFF, 0xFF,
                                                0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
  const int index = room - kLegacyDungeonRoomCount;
  if (internal::ReadRoomLayoutLe16(b, Layout::HeaderSlot(room)) != 0 ||
      ReadLong(b, Layout::ObjectSlot(room)) != 0x1F8780 ||
      ReadLong(b, Layout::DoorSlot(room)) != 0x1F8788 ||
      !std::equal(placeholder.begin(), placeholder.end(),
                  b.begin() + LoRomPc(0x1F8780)) ||
      internal::ReadRoomLayoutLe16(b, 0x04EABC + 2 * index) != 0xEAEC ||
      b[0x04EAEC] != 0 || b[0x04EAED] != 0xFF ||
      internal::ReadRoomLayoutLe16(b, 0x07FEA0 + 2 * index) != 0 ||
      internal::ReadRoomLayoutLe16(b, 0x00DB69 + 2 * room) != 0xFFFE) {
    return absl::FailedPreconditionError(
        "Room already owns a header, objects, doors, sprites, message or pot "
        "items");
  }
  ASSIGN_OR_RETURN(const auto ranges, GetChestTableWriteRanges(&rom));
  const auto [start, end] = ranges.back();
  const auto length = internal::ReadRoomLayoutLe16(b, kChestsLengthPointer);
  // The staged loader uses the source chest table. A changed loader or
  // relocated table needs its own creation qualification.
  if (ReadLong(b, kChestsDataPointer1) != 0x01E96E || !length || length % 3 ||
      length > end - start)
    return absl::FailedPreconditionError("Unknown staged chest table");
  for (uint32_t pos = start; pos < start + length; pos += 3)
    if ((internal::ReadRoomLayoutLe16(b, pos) & 0x7FFF) == room)
      return absl::FailedPreconditionError("Room already owns a chest");
  return absl::OkStatus();
}
void AddWrite(SplitRoomPatch& patch, std::span<const uint8_t> bytes,
              uint32_t pc, std::vector<uint8_t> after) {
  auto original = bytes.subspan(pc, after.size());
  patch.writes.push_back(
      {pc, {original.begin(), original.end()}, std::move(after)});
}
void SealPatch(SplitRoomPatch& patch, const Rom& rom) {
  auto image = rom.vector();
  patch.before_crc = util::CalculateCrc32(image.data(), image.size());
  for (const auto& w : patch.writes)
    std::copy(w.after.begin(), w.after.end(), image.begin() + w.pc);
  patch.after_crc = util::CalculateCrc32(image.data(), image.size());
}
}  // namespace

bool HasStagedSplitRoomLoaders(const Rom& rom) {
  // Asar replaces these loads with JSL dispatchers. Only the staged form
  // exposes the authoring tables through their original loader operands.
  const auto& b = rom.vector();
  return b.size() > 0xB6CE && b[0xB5DC] == 0xBF &&
         ReadLong(b, 0xB5DD) == 0x228000 && b[0xB5E7] == 0x22 &&
         b[0x874B] == 0xBF && ReadLong(b, 0x874C) == 0x1F8000 &&
         b[0xB6CB] == 0xBF && ReadLong(b, 0xB6CC) == 0x1F83C0;
}

absl::Status CheckSplitRoomAuthoringRom(const Rom& rom) {
  RETURN_IF_ERROR(Layout::Open(rom.vector()).status());
  if (!HasStagedSplitRoomLoaders(rom))
    return absl::FailedPreconditionError(
        "Editing requires a staged split-table authoring ROM");
  return rom.CheckLayoutSaveable();
}

absl::StatusOr<SplitRoomPatch> PlanSplitRoomObjectPlacement(
    const Rom& rom, int room, SplitRoomObjectPlacement placement) {
  RETURN_IF_ERROR(CheckSplitRoomAuthoringRom(rom));
  if (placement.id < 0 || placement.id > 0xF7 || placement.x < 0 ||
      placement.x > 62 || placement.y < 0 || placement.y > 63 ||
      placement.size < 0 || placement.size > 15)
    return absl::InvalidArgumentError(
        "Object must be $00–$F7, X 0–62, Y 0–63, size 0–15");
  RoomObject object(placement.id, placement.x, placement.y, placement.size);
  RETURN_IF_ERROR(ValidateRoomObjectStreamEntryForSave(object));
  ASSIGN_OR_RETURN(auto view, Layout::Open(rom.vector()));
  ASSIGN_OR_RETURN(auto row, view.Read(room));
  if (!row.staged)
    return absl::FailedPreconditionError("Room has no staged header");
  ASSIGN_OR_RETURN(auto arena, InspectObjectArena(rom.vector()));
  const uint32_t source = LoRomPc(row.objects);
  auto it = arena.streams.find(source);
  if (it == arena.streams.end() ||
      LoRomPc(row.doors) != source + it->second.door_offset)
    return absl::FailedPreconditionError(
        "Room needs a bank $A7 object stream with a matching runtime door "
        "list");
  const auto& bytes = rom.vector();
  const auto extent = it->second;
  const uint32_t size = extent.size + 3;
  if (!HasZeroSpace(bytes, arena.next, kObjectEnd, size))
    return absl::ResourceExhaustedError(
        "No verified space for the expanded room object stream");
  std::vector<uint8_t> stream(bytes.begin() + source,
                              bytes.begin() + source + extent.size);
  // The bounded decoder above already established the primary list's terminator.
  size_t end = 2;
  while (internal::ReadRoomLayoutLe16(stream, end) != 0xFFFF)
    end += 3;
  const auto encoded = object.EncodeObjectToBytes();
  stream.insert(stream.begin() + end, {encoded.b1, encoded.b2, encoded.b3});
  ASSIGN_OR_RETURN(const uint32_t door, DungeonObjectDoorListOffset(stream));
  const uint32_t address = 0xA78000 | (arena.next & 0x7FFF);
  SplitRoomPatch patch;
  AddWrite(patch, bytes, arena.next, std::move(stream));
  AddWrite(patch, bytes, Layout::ObjectSlot(room), LongBytes(address));
  AddWrite(patch, bytes, Layout::DoorSlot(room), LongBytes(address + door));
  SealPatch(patch, rom);
  return patch;
}

absl::StatusOr<SplitRoomPatch> PlanSplitRoomCreation(const Rom& rom, int room) {
  RETURN_IF_ERROR(CheckSplitRoomAuthoringRom(rom));
  RETURN_IF_ERROR(CheckEmptyCreationSlot(rom, room));
  const auto& bytes = rom.vector();
  ASSIGN_OR_RETURN(const auto header_pc, NextHeader(bytes));
  ASSIGN_OR_RETURN(const auto arena, InspectObjectArena(bytes));
  std::vector<uint8_t> objects{0, 0x1C, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  if (!HasZeroSpace(bytes, arena.next, kObjectEnd, objects.size()))
    return absl::ResourceExhaustedError(
        "No verified space for the new room stream");
  ASSIGN_OR_RETURN(const uint32_t door_offset,
                   DungeonObjectDoorListOffset(objects));
  const uint32_t address = 0xA78000 | (arena.next & 0x7FFF);
  const uint16_t header = 0x8000 | (header_pc & 0x7FFF);
  SplitRoomPatch patch;
  AddWrite(patch, bytes, header_pc,
           {0, 9, 1, 0x11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
  AddWrite(patch, bytes, arena.next, std::move(objects));
  AddWrite(patch, bytes, Layout::HeaderSlot(room),
           {static_cast<uint8_t>(header), static_cast<uint8_t>(header >> 8)});
  AddWrite(patch, bytes, Layout::ObjectSlot(room), LongBytes(address));
  AddWrite(patch, bytes, Layout::DoorSlot(room),
           LongBytes(address + door_offset));
  SealPatch(patch, rom);
  return patch;
}

absl::Status SplitRoomPatch::Apply(Rom& rom, bool undo) const {
  RETURN_IF_ERROR(CheckSplitRoomAuthoringRom(rom));
  const auto& bytes = rom.vector();
  if (util::CalculateCrc32(bytes.data(), bytes.size()) !=
      (undo ? after_crc : before_crc))
    return absl::FailedPreconditionError(
        "ROM changed since the expanded room edit was prepared");
  for (const auto& w : writes) {
    const auto& expected = undo ? w.after : w.before;
    if (w.pc > bytes.size() || expected.size() > bytes.size() - w.pc ||
        w.before.size() != w.after.size() ||
        !std::equal(expected.begin(), expected.end(), bytes.begin() + w.pc))
      return absl::FailedPreconditionError("Expanded room bytes changed");
  }
  if (rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout())) {
    auto candidate = bytes;
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    for (const auto& w : writes) {
      const auto& data = undo ? w.before : w.after;
      std::copy(data.begin(), data.end(), candidate.begin() + w.pc);
      ranges.emplace_back(w.pc, w.pc + data.size());
    }
    return rom.CommitNativeDungeonImage(bytes, std::move(candidate), ranges);
  }
  ScopedRomTransaction tx(rom);
  for (const auto& w : writes) {
    RETURN_IF_ERROR(rom.WriteVector(w.pc, undo ? w.before : w.after));
  }
  tx.Commit();
  return absl::OkStatus();
}
}  // namespace yaze::zelda3
