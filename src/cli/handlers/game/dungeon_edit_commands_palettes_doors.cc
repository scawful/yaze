#include "cli/handlers/game/dungeon_edit_commands_internal.h"

#include <fstream>
#include <iterator>

#include "nlohmann/json.hpp"

namespace yaze {
namespace cli {
namespace handlers {

using namespace dungeon_edit_internal;

namespace {

absl::Status PreflightDoorRemoval(
    const Rom& source_rom, int room_id, size_t door_index,
    const zelda3::Room& pending_room,
    const StreamSaveManifestContext* manifest_context) {
  if (manifest_context != nullptr) {
    RETURN_IF_ERROR(ValidateObjectSaveManifestConflicts(
        source_rom, room_id, pending_room, *manifest_context));
  }

  Rom scratch_rom;
  Rom::LoadOptions options;
  options.strip_header = false;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(scratch_rom.LoadFromData(source_rom.vector(), options));

  zelda3::Room scratch_room = zelda3::LoadRoomFromRom(&scratch_rom, room_id);
  if (door_index >= scratch_room.GetDoors().size()) {
    return absl::OutOfRangeError("Door index out of range during preflight");
  }
  scratch_room.RemoveDoor(door_index);
  return scratch_room.SaveObjects(manifest_context != nullptr
                                      ? &manifest_context->allocator_layout
                                      : nullptr);
}

absl::Status PreflightDoorAddition(
    const Rom& source_rom, int room_id, const zelda3::Room::Door& door,
    const zelda3::Room& pending_room,
    const StreamSaveManifestContext* manifest_context) {
  if (manifest_context != nullptr) {
    RETURN_IF_ERROR(ValidateObjectSaveManifestConflicts(
        source_rom, room_id, pending_room, *manifest_context));
  }

  Rom scratch_rom;
  Rom::LoadOptions options;
  options.strip_header = false;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(scratch_rom.LoadFromData(source_rom.vector(), options));

  zelda3::Room scratch_room = zelda3::LoadRoomFromRom(&scratch_rom, room_id);
  scratch_room.AddDoor(door);
  return scratch_room.SaveObjects(manifest_context != nullptr
                                      ? &manifest_context->allocator_layout
                                      : nullptr);
}

absl::Status ValidateDoorType(int type, const char* argument_name) {
  // OOSD expanded doors use the whole 0x80..0xFE byte range (any parity).
  if (type >= zelda3::kMinExpandedDoorType &&
      type <= zelda3::kMaxExpandedDoorType) {
    return absl::OkStatus();
  }
  if (type < 0 || type > 0x66 || (type & 1) != 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--%s must be an even door type in range 0x00-0x66 or an expanded "
        "door type 0x80-0xFE",
        argument_name));
  }
  return absl::OkStatus();
}

constexpr int kDungeonPaletteColorCount = 90;
constexpr int kDungeonPaletteCount = gfx::DungeonsMainPalettesMax;
constexpr uint32_t kDungeonPaletteDataStart = gfx::kDungeonMainPalettes;
constexpr uint32_t kSnesDestinationCodePc = 0x7FD9;
constexpr uint32_t kDungeonPaletteDataEnd =
    kDungeonPaletteDataStart +
    kDungeonPaletteCount * zelda3::kDungeonPaletteBytes;

absl::Status ValidateSupportedDungeonPaletteRom(const Rom& rom) {
  if (!IsValidRomRange(rom, kSnesDestinationCodePc, 1)) {
    return absl::FailedPreconditionError(
        "ROM is too small to prove US/OOS dungeon palette table layout");
  }
  uint8_t destination_code = 0;
  ASSIGN_OR_RETURN(destination_code,
                   rom.ReadByte(static_cast<int>(kSnesDestinationCodePc)));
  if (destination_code != 0x01) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Dungeon palette commands currently support only the US/OOS table "
        "layout (SNES destination code 0x01); got unsupported code 0x%02X",
        destination_code));
  }
  return absl::OkStatus();
}

struct DungeonPaletteRoomMapping {
  int room_id = -1;
  uint8_t palette_set_id = 0;
  uint8_t palette_pointer_offset = 0;
  uint16_t palette_pointer_word = 0;
  int palette_index = -1;
  uint32_t room_header_pc = 0;
  uint32_t palette_set_pc = 0;
  uint32_t palette_pointer_pc = 0;
  uint32_t palette_pc = 0;
};

absl::StatusOr<DungeonPaletteRoomMapping> ResolveDungeonPaletteRoomMapping(
    const Rom& rom, int room_id) {
  DungeonPaletteRoomMapping mapping;
  mapping.room_id = room_id;
  ASSIGN_OR_RETURN(mapping.room_header_pc,
                   ResolveRoomHeaderPcStrict(rom, room_id));
  ASSIGN_OR_RETURN(mapping.palette_set_id,
                   rom.ReadByte(static_cast<int>(mapping.room_header_pc + 1u)));
  if (mapping.palette_set_id >= zelda3::kNumPalettesets) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Dungeon room 0x%03X has out-of-range 8-bit palette-set ID 0x%02X "
        "(expected 0x00-0x%02X)",
        room_id, mapping.palette_set_id, zelda3::kNumPalettesets - 1));
  }

  mapping.palette_set_pc = zelda3::kPalettesetIdsAddress +
                           static_cast<uint32_t>(mapping.palette_set_id) * 4u;
  if (!IsValidRomRange(rom, mapping.palette_set_pc, 4)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Palette-set entry 0x%02X is outside the ROM", mapping.palette_set_id));
  }
  ASSIGN_OR_RETURN(mapping.palette_pointer_offset,
                   rom.ReadByte(static_cast<int>(mapping.palette_set_pc)));
  if ((mapping.palette_pointer_offset & 1u) != 0u ||
      mapping.palette_pointer_offset >= kDungeonPaletteCount * 2) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Palette-set 0x%02X has malformed dungeon palette pointer offset "
        "0x%02X (expected an even byte offset 0x00-0x%02X)",
        mapping.palette_set_id, mapping.palette_pointer_offset,
        kDungeonPaletteCount * 2 - 2));
  }

  mapping.palette_pointer_pc =
      zelda3::kDungeonPalettePointerTable + mapping.palette_pointer_offset;
  if (!IsValidRomRange(rom, mapping.palette_pointer_pc, 2)) {
    return absl::FailedPreconditionError(
        "Resolved dungeon palette pointer is outside the ROM");
  }
  ASSIGN_OR_RETURN(mapping.palette_pointer_word,
                   rom.ReadWord(static_cast<int>(mapping.palette_pointer_pc)));
  if (mapping.palette_pointer_word % zelda3::kDungeonPaletteBytes != 0) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Palette-set 0x%02X resolves to malformed palette word 0x%04X "
        "(not divisible by %d)",
        mapping.palette_set_id, mapping.palette_pointer_word,
        zelda3::kDungeonPaletteBytes));
  }

  mapping.palette_index =
      mapping.palette_pointer_word / zelda3::kDungeonPaletteBytes;
  if (mapping.palette_index < 0 ||
      mapping.palette_index >= kDungeonPaletteCount) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Palette-set 0x%02X resolves to out-of-range dungeon palette %d",
        mapping.palette_set_id, mapping.palette_index));
  }

  mapping.palette_pc = kDungeonPaletteDataStart + mapping.palette_pointer_word;
  if (mapping.palette_pc < kDungeonPaletteDataStart ||
      static_cast<uint64_t>(mapping.palette_pc) + zelda3::kDungeonPaletteBytes >
          kDungeonPaletteDataEnd ||
      !IsValidRomRange(rom, mapping.palette_pc, zelda3::kDungeonPaletteBytes)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Palette-set 0x%02X resolves outside the fixed dungeon palette "
        "region [0x%06X,0x%06X)",
        mapping.palette_set_id, kDungeonPaletteDataStart,
        kDungeonPaletteDataEnd));
  }
  return mapping;
}

struct DungeonPaletteSelection {
  DungeonPaletteRoomMapping selected;
  std::vector<uint32_t> affected_rooms;
};

absl::StatusOr<DungeonPaletteSelection> ResolveDungeonPaletteSelection(
    const Rom& rom, int room_id) {
  RETURN_IF_ERROR(ValidateSupportedDungeonPaletteRom(rom));
  DungeonPaletteSelection selection;
  ASSIGN_OR_RETURN(selection.selected,
                   ResolveDungeonPaletteRoomMapping(rom, room_id));
  const int room_count = zelda3::ResolveRoomCount(rom);
  std::optional<zelda3::DungeonRoomLayout> oosr_v2_layout;
  if (zelda3::Oosr2RoomInspection::HasDescriptor(rom.vector())) {
    if (auto resolved = zelda3::ResolveDungeonRoomLayout(rom.vector());
        resolved.ok()) {
      oosr_v2_layout = *resolved;
    }
  }
  uint32_t header_table_pc = 0;
  if (!oosr_v2_layout.has_value() && room_count > zelda3::kNumberOfRooms &&
      IsValidRomRange(rom, zelda3::kRoomHeaderPointer, 3)) {
    if (auto table_snes = rom.ReadLong(zelda3::kRoomHeaderPointer);
        table_snes.ok() && IsLoRomDataPointer(*table_snes)) {
      header_table_pc = SnesToPc(*table_snes);
    }
  }
  selection.affected_rooms.reserve(room_count);
  for (int candidate = 0; candidate < room_count; ++candidate) {
    if (candidate >= zelda3::kNumberOfRooms) {
      std::optional<uint64_t> slot_pc;
      if (oosr_v2_layout.has_value()) {
        const auto v2_slot =
            zelda3::ResolveV2RoomHeaderSlotPc(*oosr_v2_layout, candidate);
        slot_pc = v2_slot.has_value()
                      ? static_cast<uint64_t>(*v2_slot)
                      : (0x110000ull + static_cast<uint64_t>(candidate) * 2u);
      } else if (header_table_pc != 0) {
        slot_pc = static_cast<uint64_t>(header_table_pc) +
                  static_cast<uint64_t>(candidate) * 2u;
      }
      if (slot_pc.has_value() && IsValidRomRange(rom, *slot_pc, 2)) {
        if (auto word = rom.ReadWord(static_cast<int>(*slot_pc));
            word.ok() && *word < 0x8000u) {
          continue;
        }
      }
    }
    auto mapping_or = ResolveDungeonPaletteRoomMapping(rom, candidate);
    if (!mapping_or.ok()) {
      return absl::Status(
          mapping_or.status().code(),
          absl::StrFormat(
              "Cannot prove complete shared palette fanout because room "
              "0x%03X mapping is invalid: %s",
              candidate, mapping_or.status().message()));
    }
    if (mapping_or->palette_index == selection.selected.palette_index) {
      selection.affected_rooms.push_back(static_cast<uint32_t>(candidate));
    }
  }
  return selection;
}

absl::Status ValidateDungeonPaletteColorIndex(int color_index) {
  if (color_index < 0 || color_index >= kDungeonPaletteColorCount) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--index must be in range 0-%d", kDungeonPaletteColorCount - 1));
  }
  return absl::OkStatus();
}

absl::Status ValidateSnes15BitColor(int color, const char* argument_name) {
  if (color < 0 || color > 0x7FFF) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--%s must be a 15-bit SNES color in range 0x0000-0x7FFF",
        argument_name));
  }
  return absl::OkStatus();
}

uint32_t DungeonPaletteColorPc(const DungeonPaletteRoomMapping& mapping,
                               int color_index) {
  return mapping.palette_pc + static_cast<uint32_t>(color_index) * 2u;
}

absl::StatusOr<uint16_t> ReadDungeonPaletteColor(
    const Rom& rom, const DungeonPaletteRoomMapping& mapping, int color_index) {
  RETURN_IF_ERROR(ValidateDungeonPaletteColorIndex(color_index));
  const uint32_t color_pc = DungeonPaletteColorPc(mapping, color_index);
  if (!IsValidRomRange(rom, color_pc, 2) ||
      color_pc < kDungeonPaletteDataStart ||
      static_cast<uint64_t>(color_pc) + 2u > kDungeonPaletteDataEnd) {
    return absl::FailedPreconditionError(
        "Resolved dungeon palette color is outside the fixed palette region");
  }
  uint16_t color = 0;
  ASSIGN_OR_RETURN(color, rom.ReadWord(static_cast<int>(color_pc)));
  if (color > 0x7FFF) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Resolved dungeon palette color at PC 0x%06X is not a 15-bit SNES "
        "color: 0x%04X",
        color_pc, color));
  }
  return color;
}

void AddDungeonPaletteScope(resources::OutputFormatter& formatter,
                            const DungeonPaletteSelection& selection) {
  const auto& mapping = selection.selected;
  formatter.AddHexField("room_id", mapping.room_id, 3);
  formatter.AddHexField("palette_set_id", mapping.palette_set_id, 2);
  formatter.AddField("resolved_palette_index", mapping.palette_index);
  formatter.AddHexField("room_header_pc", mapping.room_header_pc, 6);
  formatter.AddHexField("palette_set_pc", mapping.palette_set_pc, 6);
  formatter.AddHexField("palette_pointer_offset",
                        mapping.palette_pointer_offset, 2);
  formatter.AddHexField("palette_pointer_pc", mapping.palette_pointer_pc, 6);
  formatter.AddHexField("palette_pointer_word", mapping.palette_pointer_word,
                        4);
  formatter.AddHexField("palette_pc", mapping.palette_pc, 6);
  formatter.AddHexField("palette_snes", PcToSnes(mapping.palette_pc), 6);
  formatter.AddField("scope", "shared_global_dungeon_palette");
  formatter.AddField("affected_room_count",
                     static_cast<int>(selection.affected_rooms.size()));
  formatter.BeginArray("affected_rooms");
  for (uint32_t affected_room : selection.affected_rooms) {
    formatter.AddArrayItem(absl::StrFormat("0x%03X", affected_room));
  }
  formatter.EndArray();
}

absl::Status ValidateDungeonPaletteManifestRange(
    const core::HackManifest& manifest, uint32_t color_pc) {
  const auto conflicts =
      manifest.AnalyzePcWriteRanges({{color_pc, color_pc + 2u}});
  if (conflicts.empty()) {
    return absl::OkStatus();
  }
  const core::WriteConflict& conflict = conflicts.front();
  return absl::PermissionDeniedError(absl::StrFormat(
      "Dungeon palette color range [0x%06X,0x%06X) conflicts with Hack "
      "Manifest ownership at SNES 0x%06X (%s%s%s)",
      color_pc, color_pc + 2u, conflict.address,
      core::AddressOwnershipToString(conflict.ownership),
      conflict.module.empty() ? "" : ", module=",
      conflict.module.empty() ? "" : conflict.module));
}

absl::StatusOr<std::vector<uint32_t>> ValidateDungeonPaletteWholeRomDiff(
    const std::vector<uint8_t>& before, const Rom& after, uint32_t color_pc) {
  if (after.size() != before.size()) {
    return absl::DataLossError(
        "Dungeon palette write unexpectedly resized the ROM");
  }

  std::vector<uint32_t> changed;
  for (uint32_t pc = 0; pc < before.size(); ++pc) {
    if (before[pc] == after.data()[pc]) {
      continue;
    }
    if (pc < color_pc || pc >= color_pc + 2u) {
      return absl::DataLossError(absl::StrFormat(
          "Dungeon palette write changed unexpected ROM byte 0x%06X", pc));
    }
    changed.push_back(pc);
  }
  if (changed.empty() || changed.size() > 2u) {
    return absl::DataLossError(absl::StrFormat(
        "Dungeon palette write changed %zu bytes; expected one or two bytes "
        "inside the fenced color word",
        changed.size()));
  }
  return changed;
}

absl::Status VerifyDungeonPaletteExternalReadback(
    const Rom& saved_rom, int room_id, int expected_palette_set,
    int expected_palette_index, int color_index, uint16_t expected_color) {
  if (saved_rom.filename().empty()) {
    return absl::FailedPreconditionError(
        "Write mode requires a ROM filename for external readback");
  }

  Rom reopened;
  Rom::LoadOptions options;
  options.strip_header = false;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(reopened.LoadFromFile(saved_rom.filename(), options));
  if (reopened.vector() != saved_rom.vector()) {
    return absl::DataLossError(
        "External reopen bytes do not match the saved in-memory ROM");
  }

  RETURN_IF_ERROR(ValidateSupportedDungeonPaletteRom(reopened));
  DungeonPaletteRoomMapping reopened_mapping;
  ASSIGN_OR_RETURN(reopened_mapping,
                   ResolveDungeonPaletteRoomMapping(reopened, room_id));
  if (reopened_mapping.palette_set_id != expected_palette_set ||
      reopened_mapping.palette_index != expected_palette_index) {
    return absl::DataLossError(
        "External reopen changed the selected dungeon palette mapping");
  }
  uint16_t reopened_color = 0;
  ASSIGN_OR_RETURN(
      reopened_color,
      ReadDungeonPaletteColor(reopened, reopened_mapping, color_index));
  if (reopened_color != expected_color) {
    return absl::DataLossError(absl::StrFormat(
        "External reopen color mismatch: expected 0x%04X, got 0x%04X",
        expected_color, reopened_color));
  }
  return absl::OkStatus();
}

struct DoorTypeTarget {
  int door_index = -1;
  zelda3::Room::Door door;
  uint32_t object_stream_pc = 0;
  uint32_t object_stream_end_pc = 0;
  uint32_t door_pointer_pc = 0;
  uint32_t door_entry_pc = 0;
  uint32_t type_pc = 0;
};

// When `stacked_door_type` is set and several doors share (x, y), only the
// door of that type is selected; an exact (x, y, type) duplicate still fails.
absl::StatusOr<DoorTypeTarget> ResolveDoorTypeTarget(
    Rom* rom, int room_id, int x, int y,
    const StreamSaveManifestContext& manifest_context,
    std::optional<int> stacked_door_type = std::nullopt) {
  // Rooms 0x000..0x13F use the contiguous object and door pointer tables;
  // OOSR v2 rooms 0x140..0x14F resolve through the split v2 tables.
  const int room_count = zelda3::ResolveContiguousRoomCount(rom->vector());
  const auto room_layout = zelda3::ResolveDungeonRoomLayout(rom->vector());
  const bool is_v2_split =
      room_layout.ok() && room_layout->uses_v2_tables(room_id);
  if (manifest_context.allocator_layout.pointer_encoding !=
      zelda3::DungeonPointerEncoding::kLong24) {
    return absl::FailedPreconditionError(
        "Dungeon object manifest pointer encoding must be long24");
  }
  if (!is_v2_split && room_id >= room_count) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room 0x%03X uses the OOSR v2 split door tables; door edits cover "
        "rooms 0x000-0x%03X",
        room_id, room_count - 1));
  }
  // A manifest made from the editable dev ROM declares the legacy 296-room
  // table; the patched ROM's table also serves OOSR rooms 0x128..0x13F. The
  // inventory reads those rooms as reserved, so either size is complete.
  const uint32_t declared = manifest_context.allocator_layout.pointer_count;
  if (declared != static_cast<uint32_t>(room_count) &&
      declared != static_cast<uint32_t>(zelda3::kLegacyDungeonRoomCount)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Dungeon object manifest pointer_count must equal %s rooms (got %u)",
        room_count == zelda3::kLegacyDungeonRoomCount
            ? absl::StrFormat("%d", room_count)
            : absl::StrFormat("%d or %d", zelda3::kLegacyDungeonRoomCount,
                              room_count),
        declared));
  }
  if (!is_v2_split && static_cast<uint32_t>(room_id) >= declared) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room 0x%03X is outside the manifest's %u-room object table", room_id,
        declared));
  }

  uint32_t runtime_pointer_table_snes = 0;
  ASSIGN_OR_RETURN(runtime_pointer_table_snes,
                   rom->ReadLong(zelda3::kRoomObjectPointer));
  if (!IsLoRomDataPointer(runtime_pointer_table_snes)) {
    return absl::FailedPreconditionError(
        "Runtime object pointer table is not a valid LoROM data pointer");
  }
  const uint32_t runtime_pointer_table_pc =
      SnesToPc(runtime_pointer_table_snes);
  if (runtime_pointer_table_pc !=
      manifest_context.allocator_layout.pointer_table_pc) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Manifest object pointer table PC 0x%06X does not match runtime "
        "table PC 0x%06X",
        manifest_context.allocator_layout.pointer_table_pc,
        runtime_pointer_table_pc));
  }

  zelda3::DungeonStreamInventory inventory;
  ASSIGN_OR_RETURN(inventory, zelda3::InventoryDungeonStreams(
                                  *rom, manifest_context.allocator_layout));
  const zelda3::DungeonStreamRecord* selected_stream = nullptr;
  if (!is_v2_split) {
    if (static_cast<size_t>(room_id) >= inventory.streams.size()) {
      return absl::FailedPreconditionError(
          "Selected room is absent from the object stream inventory");
    }
    selected_stream = &inventory.streams[room_id];
  } else {
    for (const auto& candidate : inventory.reserved_streams) {
      if (candidate.room_id == static_cast<uint32_t>(room_id)) {
        selected_stream = &candidate;
        break;
      }
    }
    if (selected_stream == nullptr) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "OOSR v2 room 0x%03X is absent from the object stream inventory",
          room_id));
    }
  }
  for (const auto& issue : inventory.issues) {
    if (issue.room_id == static_cast<uint32_t>(room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected object stream is invalid: %s", issue.message));
    }
  }

  const auto& stream = *selected_stream;
  if (!stream.valid) {
    return absl::FailedPreconditionError("Selected object stream is invalid");
  }
  for (const auto& alias : inventory.aliases) {
    if (ContainsRoomId(alias.room_ids, room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected object stream at PC 0x%06X is shared by %d rooms",
          alias.data_pc, static_cast<int>(alias.room_ids.size())));
    }
  }
  for (const auto& overlap : inventory.overlaps) {
    if (ContainsRoomId(overlap.first_room_ids, room_id) ||
        ContainsRoomId(overlap.second_room_ids, room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected object stream overlaps PC range [0x%06X, 0x%06X)",
          overlap.intersection.begin, overlap.intersection.end));
    }
  }
  std::vector<zelda3::DungeonStreamRecord> other_streams = inventory.streams;
  other_streams.insert(other_streams.end(), inventory.reserved_streams.begin(),
                       inventory.reserved_streams.end());
  for (const auto& other_stream : other_streams) {
    if (other_stream.room_id == static_cast<uint32_t>(room_id)) {
      continue;
    }
    if (other_stream.data_pc >= stream.data_pc &&
        other_stream.data_pc < stream.logical_end_pc) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x%03X object pointer PC 0x%06X starts inside selected "
          "object stream [0x%06X, 0x%06X)",
          other_stream.room_id, other_stream.data_pc, stream.data_pc,
          stream.logical_end_pc));
    }
  }
  const int total_room_count =
      room_layout.ok() ? room_layout->room_count : room_count;
  for (int other_room_id = 0; other_room_id < total_room_count;
       ++other_room_id) {
    if (other_room_id == room_id) {
      continue;
    }
    const bool other_is_v2 =
        room_layout.ok() && room_layout->uses_v2_tables(other_room_id);
    const uint32_t other_door_pointer_slot =
        other_is_v2
            ? *zelda3::ResolveV2RoomDoorSlotPc(*room_layout, other_room_id)
            : zelda3::kDoorPointers + static_cast<uint32_t>(other_room_id) * 3u;
    if (static_cast<uint64_t>(other_door_pointer_slot) + 3u > rom->size()) {
      continue;
    }
    uint32_t other_door_pointer_snes = 0;
    ASSIGN_OR_RETURN(other_door_pointer_snes,
                     rom->ReadLong(static_cast<int>(other_door_pointer_slot)));
    if (!IsLoRomDataPointer(other_door_pointer_snes)) {
      continue;
    }
    const uint32_t other_door_pointer_pc = SnesToPc(other_door_pointer_snes);
    if (other_door_pointer_pc >= stream.data_pc &&
        other_door_pointer_pc < stream.logical_end_pc) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x%03X door pointer PC 0x%06X points inside selected "
          "object stream [0x%06X, 0x%06X)",
          other_room_id, other_door_pointer_pc, stream.data_pc,
          stream.logical_end_pc));
    }
  }

  const uint64_t runtime_pointer_slot =
      is_v2_split ? static_cast<uint64_t>(*zelda3::ResolveV2RoomObjectSlotPc(
                        *room_layout, room_id))
                  : static_cast<uint64_t>(runtime_pointer_table_pc) +
                        static_cast<uint64_t>(room_id) * 3u;
  if (runtime_pointer_slot + 3u > rom->size() ||
      runtime_pointer_slot != stream.pointer_slot_pc) {
    return absl::FailedPreconditionError(
        "Selected runtime object pointer slot does not match the manifest");
  }
  uint32_t runtime_stream_snes = 0;
  ASSIGN_OR_RETURN(runtime_stream_snes,
                   rom->ReadLong(static_cast<int>(runtime_pointer_slot)));
  if (!IsLoRomDataPointer(runtime_stream_snes)) {
    return absl::FailedPreconditionError(
        "Selected runtime object stream is not a valid LoROM data pointer");
  }
  const uint32_t runtime_stream_pc = SnesToPc(runtime_stream_snes);
  if (runtime_stream_pc != stream.data_pc) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Selected runtime object stream PC 0x%06X does not match inventory "
        "PC 0x%06X",
        runtime_stream_pc, stream.data_pc));
  }

  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  const auto& doors = room.GetDoors();
  std::vector<int> coordinate_matches;
  for (int index = 0; index < static_cast<int>(doors.size()); ++index) {
    const auto [door_x, door_y] = doors[index].GetTileCoords();
    if (door_x == x && door_y == y) {
      coordinate_matches.push_back(index);
    }
  }
  if (coordinate_matches.size() > 1 && stacked_door_type.has_value()) {
    std::vector<int> type_matches;
    for (const int index : coordinate_matches) {
      if (static_cast<int>(doors[index].type) == *stacked_door_type) {
        type_matches.push_back(index);
      }
    }
    if (type_matches.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Door type compare-and-swap failed at (%d, %d): no door of type "
          "0x%02X among %d stacked doors",
          x, y, *stacked_door_type, coordinate_matches.size()));
    }
    coordinate_matches = std::move(type_matches);
  }
  if (coordinate_matches.size() > 1) {
    return absl::FailedPreconditionError(
        stacked_door_type.has_value()
            ? absl::StrFormat(
                  "Multiple doors match tile coordinates (%d, %d) and type "
                  "0x%02X",
                  x, y, *stacked_door_type)
            : absl::StrFormat("Multiple doors match tile coordinates (%d, %d)",
                              x, y));
  }
  const int selected_index =
      coordinate_matches.empty() ? -1 : coordinate_matches.front();
  if (selected_index < 0) {
    return absl::NotFoundError(absl::StrFormat(
        "No door matches tile coordinates (%d, %d) in room 0x%03X", x, y,
        room_id));
  }

  const uint64_t door_pointer_slot =
      is_v2_split ? static_cast<uint64_t>(
                        *zelda3::ResolveV2RoomDoorSlotPc(*room_layout, room_id))
                  : static_cast<uint64_t>(zelda3::kDoorPointers) +
                        static_cast<uint64_t>(room_id) * 3u;
  if (door_pointer_slot + 3u > rom->size()) {
    return absl::OutOfRangeError("Selected door pointer slot is outside ROM");
  }
  uint32_t door_pointer_snes = 0;
  ASSIGN_OR_RETURN(door_pointer_snes,
                   rom->ReadLong(static_cast<int>(door_pointer_slot)));
  if (!IsLoRomDataPointer(door_pointer_snes)) {
    return absl::FailedPreconditionError(
        "Selected door pointer is not a valid LoROM data pointer");
  }
  const uint32_t door_pointer_pc = SnesToPc(door_pointer_snes);
  const uint64_t door_entry_pc = static_cast<uint64_t>(door_pointer_pc) +
                                 static_cast<uint64_t>(selected_index) * 2u;
  const uint64_t expected_stream_end =
      static_cast<uint64_t>(door_pointer_pc) +
      static_cast<uint64_t>(doors.size()) * 2u + 2u;
  if (door_pointer_pc < stream.data_pc ||
      door_entry_pc + 2u > stream.logical_end_pc ||
      expected_stream_end != stream.logical_end_pc) {
    return absl::FailedPreconditionError(
        "Door pointer/count does not match the inventoried object stream end");
  }

  uint8_t raw_byte1 = 0;
  uint8_t raw_byte2 = 0;
  for (int index = 0; index < static_cast<int>(doors.size()); ++index) {
    const uint32_t entry_pc =
        door_pointer_pc + static_cast<uint32_t>(index) * 2u;
    uint8_t entry_byte1 = 0;
    uint8_t entry_byte2 = 0;
    ASSIGN_OR_RETURN(entry_byte1, rom->ReadByte(static_cast<int>(entry_pc)));
    ASSIGN_OR_RETURN(entry_byte2,
                     rom->ReadByte(static_cast<int>(entry_pc + 1u)));
    const auto [model_byte1, model_byte2] = doors[index].EncodeBytes();
    if (model_byte1 != entry_byte1 || model_byte2 != entry_byte2 ||
        doors[index].byte1 != entry_byte1 ||
        doors[index].byte2 != entry_byte2) {
      return absl::DataLossError(
          "Door model does not match the raw door-pointer entries");
    }
    if (index == selected_index) {
      raw_byte1 = entry_byte1;
      raw_byte2 = entry_byte2;
    }
  }
  uint16_t door_terminator = 0;
  ASSIGN_OR_RETURN(door_terminator,
                   rom->ReadWord(static_cast<int>(expected_stream_end - 2u)));
  if (door_terminator != 0xFFFFu) {
    return absl::DataLossError(
        "Door list does not end with the expected 0xFFFF terminator");
  }

  const zelda3::Room::Door raw_door =
      zelda3::Room::Door::FromRomBytes(raw_byte1, raw_byte2);
  const zelda3::Room::Door& model_door = doors[selected_index];
  const auto [raw_x, raw_y] = raw_door.GetTileCoords();
  if (model_door.position != raw_door.position ||
      model_door.direction != raw_door.direction ||
      model_door.type != raw_door.type || raw_x != x || raw_y != y) {
    return absl::DataLossError(
        "Door model does not match the raw door-pointer entry");
  }

  const uint32_t type_pc = static_cast<uint32_t>(door_entry_pc + 1u);
  const auto conflicts =
      manifest_context.manifest.AnalyzePcWriteRanges({{type_pc, type_pc + 1u}});
  if (!conflicts.empty()) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Door type byte at PC 0x%06X conflicts with Hack Manifest (%s)",
        type_pc, core::AddressOwnershipToString(conflicts.front().ownership)));
  }

  DoorTypeTarget target;
  target.door_index = selected_index;
  target.door = model_door;
  target.object_stream_pc = stream.data_pc;
  target.object_stream_end_pc = stream.logical_end_pc;
  target.door_pointer_pc = door_pointer_pc;
  target.door_entry_pc = static_cast<uint32_t>(door_entry_pc);
  target.type_pc = type_pc;
  return target;
}

}  // namespace

void WriteDungeonSharedPaletteScope(const Rom& rom, int room_id,
                                    resources::OutputFormatter& formatter) {
  const auto selection = ResolveDungeonPaletteSelection(rom, room_id);
  formatter.BeginObject("shared_palette");
  if (selection.ok()) {
    formatter.AddField("status", "resolved");
    AddDungeonPaletteScope(formatter, *selection);
  } else {
    formatter.AddField("status", "unavailable");
    formatter.AddField("reason", std::string(selection.status().message()));
  }
  formatter.EndObject();
}

absl::Status DungeonGetPaletteCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));

  std::optional<int> requested_index;
  if (parser.GetString("index").has_value()) {
    int color_index = 0;
    ASSIGN_OR_RETURN(color_index, GetRequiredInt(parser, "index"));
    RETURN_IF_ERROR(ValidateDungeonPaletteColorIndex(color_index));
    requested_index = color_index;
  }

  DungeonPaletteSelection selection;
  ASSIGN_OR_RETURN(selection, ResolveDungeonPaletteSelection(*rom, room_id));

  formatter.BeginObject("Dungeon Palette");
  AddDungeonPaletteScope(formatter, selection);
  formatter.AddField("color_count", kDungeonPaletteColorCount);

  if (requested_index.has_value()) {
    const uint32_t color_pc =
        DungeonPaletteColorPc(selection.selected, *requested_index);
    uint16_t color = 0;
    ASSIGN_OR_RETURN(color, ReadDungeonPaletteColor(*rom, selection.selected,
                                                    *requested_index));
    formatter.AddField("color_index", *requested_index);
    formatter.AddHexField("color_pc", color_pc, 6);
    formatter.AddHexField("color_snes_address", PcToSnes(color_pc), 6);
    formatter.AddHexField("color_snes", color, 4);
  } else {
    formatter.BeginArray("colors");
    for (int color_index = 0; color_index < kDungeonPaletteColorCount;
         ++color_index) {
      const uint32_t color_pc =
          DungeonPaletteColorPc(selection.selected, color_index);
      uint16_t color = 0;
      ASSIGN_OR_RETURN(color, ReadDungeonPaletteColor(*rom, selection.selected,
                                                      color_index));
      formatter.BeginObject();
      formatter.AddField("index", color_index);
      formatter.AddHexField("pc", color_pc, 6);
      formatter.AddHexField("snes_address", PcToSnes(color_pc), 6);
      formatter.AddHexField("snes_color", color, 4);
      formatter.EndObject();
    }
    formatter.EndArray();
  }

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-set-palette-color
// ---------------------------------------------------------------------------

absl::Status DungeonSetPaletteColorCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  const bool do_write = parser.HasFlag("write");
#if defined(__EMSCRIPTEN__)
  if (do_write) {
    return absl::FailedPreconditionError(
        "dungeon-set-palette-color --write is unavailable in the browser "
        "terminal because durable filesystem sync cannot be guaranteed; use "
        "native z3ed on a disposable ROM copy");
  }
#endif
  if (do_write && rom->filename().empty()) {
    return absl::FailedPreconditionError(
        "dungeon-set-palette-color --write requires a ROM loaded from a "
        "filesystem path");
  }

  int room_id = 0;
  int color_index = 0;
  int expected_palette_set = 0;
  int expected_palette_index = 0;
  int expected_color = 0;
  int replacement_color = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  ASSIGN_OR_RETURN(color_index, GetRequiredInt(parser, "index"));
  ASSIGN_OR_RETURN(expected_palette_set,
                   GetRequiredHex(parser, "expect-palette-set"));
  ASSIGN_OR_RETURN(expected_palette_index,
                   GetRequiredInt(parser, "expect-palette-index"));
  ASSIGN_OR_RETURN(expected_color, GetRequiredHex(parser, "expect-color"));
  ASSIGN_OR_RETURN(replacement_color, GetRequiredHex(parser, "color"));

  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  RETURN_IF_ERROR(ValidateDungeonPaletteColorIndex(color_index));
  if (expected_palette_set < 0 || expected_palette_set > 0xFF) {
    return absl::InvalidArgumentError(
        "--expect-palette-set must be an 8-bit value in range 0x00-0xFF");
  }
  if (expected_palette_index < 0 ||
      expected_palette_index >= kDungeonPaletteCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--expect-palette-index must be in range 0-%d",
                        kDungeonPaletteCount - 1));
  }
  RETURN_IF_ERROR(ValidateSnes15BitColor(expected_color, "expect-color"));
  RETURN_IF_ERROR(ValidateSnes15BitColor(replacement_color, "color"));

  const std::string manifest_path = parser.GetString("manifest").value();
  core::HackManifest manifest;
  RETURN_IF_ERROR(manifest.LoadFromFile(manifest_path));

  DungeonPaletteSelection selection;
  ASSIGN_OR_RETURN(selection, ResolveDungeonPaletteSelection(*rom, room_id));
  if (selection.selected.palette_set_id != expected_palette_set) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Palette-set CAS failed for room 0x%03X: expected full 8-bit ID "
        "0x%02X, got 0x%02X",
        room_id, expected_palette_set, selection.selected.palette_set_id));
  }
  if (selection.selected.palette_index != expected_palette_index) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Resolved palette CAS failed for room 0x%03X: expected %d, got %d",
        room_id, expected_palette_index, selection.selected.palette_index));
  }

  uint16_t actual_color = 0;
  ASSIGN_OR_RETURN(actual_color, ReadDungeonPaletteColor(
                                     *rom, selection.selected, color_index));
  if (actual_color != expected_color) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Color CAS failed at palette %d index %d: expected 0x%04X, got "
        "0x%04X",
        selection.selected.palette_index, color_index, expected_color,
        actual_color));
  }
  if (replacement_color == actual_color) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Refusing no-op dungeon palette write: color is already 0x%04X",
        actual_color));
  }

  const uint32_t color_pc =
      DungeonPaletteColorPc(selection.selected, color_index);
  RETURN_IF_ERROR(ValidateDungeonPaletteManifestRange(manifest, color_pc));
  if (do_write) {
    RETURN_IF_ERROR(ValidateDungeonWriteBaseline(*rom));
  }

  formatter.BeginObject("Set Dungeon Palette Color");
  AddDungeonPaletteScope(formatter, selection);
  formatter.AddField("manifest", manifest_path);
  formatter.AddField("manifest_write_policy", "block");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("color_index", color_index);
  formatter.AddHexField("color_pc", color_pc, 6);
  formatter.AddHexField("color_snes_address", PcToSnes(color_pc), 6);
  formatter.AddHexField("old_color", actual_color, 4);
  formatter.AddHexField("new_color", replacement_color, 4);
  formatter.AddField("preflight_status", "success");

  if (!do_write) {
    formatter.AddField("status", "dry-run");
    formatter.EndObject();
    return absl::OkStatus();
  }

  rom::WriteFence write_fence;
  RETURN_IF_ERROR(
      write_fence.Allow(color_pc, color_pc + 2u, "DungeonPaletteColor"));
  const std::vector<uint8_t> before = rom->vector();
  ScopedRomTransaction transaction(*rom);
  {
    rom::ScopedWriteFence scoped_fence(rom, &write_fence);
    RETURN_IF_ERROR(
        rom->WriteShort(color_pc, static_cast<uint16_t>(replacement_color)));
  }

  std::vector<uint32_t> changed_bytes;
  ASSIGN_OR_RETURN(changed_bytes,
                   ValidateDungeonPaletteWholeRomDiff(before, *rom, color_pc));
  uint16_t memory_color = 0;
  ASSIGN_OR_RETURN(memory_color, ReadDungeonPaletteColor(
                                     *rom, selection.selected, color_index));
  if (memory_color != replacement_color) {
    return absl::DataLossError(
        "In-memory dungeon palette readback did not match the replacement");
  }
  formatter.AddField("write_status", "success");
  formatter.AddField("whole_rom_diff_status", "verified");
  formatter.AddField("changed_byte_count",
                     static_cast<int>(changed_bytes.size()));
  formatter.BeginArray("changed_byte_pcs");
  for (uint32_t changed_pc : changed_bytes) {
    formatter.AddArrayItem(absl::StrFormat("0x%06X", changed_pc));
  }
  formatter.EndArray();
  formatter.AddField("memory_readback_status", "verified");

  const absl::Status save_status = SaveRomWithBackup(rom, formatter);
  if (!save_status.ok()) {
    formatter.AddField("status", "error");
    formatter.EndObject();
    return save_status;
  }

  // The atomic disk replacement has succeeded. Commit the caller's in-memory
  // transaction before external verification so a later reopen/readback
  // failure cannot roll memory back while leaving the persisted file changed.
  transaction.Commit();
  const absl::Status reopen_status = VerifyDungeonPaletteExternalReadback(
      *rom, room_id, expected_palette_set, expected_palette_index, color_index,
      static_cast<uint16_t>(replacement_color));
  if (!reopen_status.ok()) {
    formatter.AddField("readback_status", "external_reopen_failed");
    formatter.AddField("readback_error", std::string(reopen_status.message()));
    formatter.AddField("status", "error");
    formatter.EndObject();
    return reopen_status;
  }

  formatter.AddField("readback_status", "external_reopen_verified");
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-set-door-type
// ---------------------------------------------------------------------------

absl::Status DungeonSetDoorTypeCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));

  int x = 0;
  int y = 0;
  ASSIGN_OR_RETURN(x, GetRequiredInt(parser, "x"));
  ASSIGN_OR_RETURN(y, GetRequiredInt(parser, "y"));
  if (x < 0 || x > 63 || y < 0 || y > 63) {
    return absl::InvalidArgumentError(
        "Door tile coordinates must be in range 0-63");
  }

  int new_type = 0;
  int expected_type = 0;
  ASSIGN_OR_RETURN(new_type, GetRequiredHex(parser, "type"));
  ASSIGN_OR_RETURN(expected_type, GetRequiredHex(parser, "expect-type"));
  RETURN_IF_ERROR(ValidateDoorType(new_type, "type"));
  RETURN_IF_ERROR(ValidateDoorType(expected_type, "expect-type"));

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kObjects));
  if (!manifest_context.has_value()) {
    return absl::FailedPreconditionError(
        "--manifest is required for dungeon-set-door-type");
  }

  DoorTypeTarget target;
  ASSIGN_OR_RETURN(
      target, ResolveDoorTypeTarget(rom, room_id, x, y, *manifest_context));
  const int old_type = static_cast<int>(target.door.type);
  if (old_type != expected_type) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Door type compare-and-swap failed at (%d, %d): expected 0x%02X, "
        "found 0x%02X",
        x, y, expected_type, old_type));
  }
  if (new_type == old_type) {
    return absl::InvalidArgumentError(
        "--type must differ from the current door type");
  }

  const bool do_write = parser.HasFlag("write");
  if (do_write && rom->filename().empty()) {
    return absl::FailedPreconditionError("Write mode requires a ROM filename");
  }

  formatter.BeginObject("Set Door Type");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("door_index", target.door_index);
  formatter.AddField("x", x);
  formatter.AddField("y", y);
  formatter.AddField("position", target.door.position);
  formatter.AddField("direction", std::string(target.door.GetDirectionName()));
  formatter.AddHexField("old_type", old_type, 2);
  formatter.AddField("old_type_name", std::string(target.door.GetTypeName()));
  formatter.AddHexField("new_type", new_type, 2);
  formatter.AddField(
      "new_type_name",
      std::string(zelda3::GetDoorTypeName(
          zelda3::DoorTypeFromRaw(static_cast<uint8_t>(new_type)))));
  formatter.AddHexField("object_stream_pc", target.object_stream_pc, 6);
  formatter.AddHexField("object_stream_end_pc", target.object_stream_end_pc, 6);
  formatter.AddHexField("door_pointer_pc", target.door_pointer_pc, 6);
  formatter.AddHexField("door_entry_pc", target.door_entry_pc, 6);
  formatter.AddHexField("type_pc", target.type_pc, 6);
  formatter.AddHexField("type_snes", PcToSnes(target.type_pc), 6);
  formatter.AddField("manifest", *parser.GetString("manifest"));
  formatter.AddField("manifest_write_policy", "block");
  formatter.AddField("stream_alias_status", "unique");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("preflight_status", "success");

  const auto finish_error = [&formatter](const absl::Status& status,
                                         const char* field) -> absl::Status {
    formatter.AddField("status", "error");
    formatter.AddField(field, std::string(status.message()));
    formatter.EndObject();
    return status;
  };
  const auto verify_readback =
      [&target, new_type](const DoorTypeTarget& readback) -> absl::Status {
    if (readback.door_index != target.door_index ||
        readback.type_pc != target.type_pc ||
        readback.door.position != target.door.position ||
        readback.door.direction != target.door.direction ||
        static_cast<int>(readback.door.type) != new_type) {
      return absl::DataLossError(
          "Door type readback does not match the requested change");
    }
    return absl::OkStatus();
  };

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  if (IsNativeDungeonLayout(*rom)) {
    formatter.AddField("layout", "native");
    const auto baseline = rom->vector();
    auto candidate = baseline;
    candidate[target.type_pc] = static_cast<uint8_t>(new_type);
    const auto status = CommitNativeDungeonCandidate(
        rom, baseline, std::move(candidate),
        {{target.type_pc, target.type_pc + 1u}}, &manifest_context->manifest,
        do_write, formatter,
        [&](const std::vector<uint8_t>& image) -> absl::Status {
          ASSIGN_OR_RETURN(auto reopened, LoadScratchRom(image));
          ASSIGN_OR_RETURN(const auto readback,
                           ResolveDoorTypeTarget(reopened.get(), room_id, x, y,
                                                 *manifest_context));
          return verify_readback(readback);
        });
    formatter.AddField("status", status.ok() ? "success" : "error");
    formatter.EndObject();
    return status;
  }

  if (!do_write) {
    formatter.AddField("write_status", "not_requested");
    formatter.AddField("save_status", "not_requested");
    formatter.AddField("readback_status", "not_requested");
    formatter.AddField("status", "success");
    formatter.EndObject();
    return absl::OkStatus();
  }

  rom::WriteFence write_fence;
  const absl::Status allow_status = write_fence.Allow(
      target.type_pc, target.type_pc + 1u, "dungeon door type");
  if (!allow_status.ok()) {
    return finish_error(allow_status, "write_error");
  }

  const std::vector<uint8_t> before = rom->vector();
  ScopedRomTransaction transaction(*rom);
  {
    rom::ScopedWriteFence write_scope(rom, &write_fence);
    const absl::Status write_status = rom->WriteByte(
        static_cast<int>(target.type_pc), static_cast<uint8_t>(new_type));
    if (!write_status.ok()) {
      return finish_error(write_status, "write_error");
    }
  }

  if (rom->size() != before.size()) {
    return finish_error(
        absl::DataLossError("Door type edit unexpectedly resized the ROM"),
        "write_error");
  }
  int changed_bytes = 0;
  uint32_t changed_pc = 0;
  for (uint32_t pc = 0; pc < before.size(); ++pc) {
    if (before[pc] != rom->data()[pc]) {
      ++changed_bytes;
      changed_pc = pc;
    }
  }
  if (changed_bytes != 1 || changed_pc != target.type_pc) {
    return finish_error(
        absl::DataLossError(absl::StrFormat(
            "Door type edit changed %d bytes; expected only PC 0x%06X",
            changed_bytes, target.type_pc)),
        "write_error");
  }

  auto memory_readback =
      ResolveDoorTypeTarget(rom, room_id, x, y, *manifest_context);
  if (!memory_readback.ok()) {
    return finish_error(memory_readback.status(), "readback_error");
  }
  const absl::Status memory_verify = verify_readback(*memory_readback);
  if (!memory_verify.ok()) {
    return finish_error(memory_verify, "readback_error");
  }
  formatter.AddField("readback_status", "pre_save_verified");
  formatter.AddField("write_status", "success");

  const absl::Status save_status = SaveRomWithBackup(rom, formatter);
  if (!save_status.ok()) {
    formatter.AddField("status", "error");
    formatter.EndObject();
    return save_status;
  }

  transaction.Commit();
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-remove-door
// ---------------------------------------------------------------------------

absl::Status DungeonRemoveDoorCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));

  int x = 0;
  int y = 0;
  ASSIGN_OR_RETURN(x, GetRequiredInt(parser, "x"));
  ASSIGN_OR_RETURN(y, GetRequiredInt(parser, "y"));
  if (x < 0 || x > 63 || y < 0 || y > 63) {
    return absl::InvalidArgumentError(
        "Door tile coordinates must be in range 0-63");
  }

  int expected_type = 0;
  ASSIGN_OR_RETURN(expected_type, GetRequiredHex(parser, "expect-type"));
  RETURN_IF_ERROR(ValidateDoorType(expected_type, "expect-type"));

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kObjects));
  if (!manifest_context.has_value()) {
    return absl::FailedPreconditionError(
        "--manifest is required for dungeon-remove-door");
  }

  // Doors may be stacked on one tile (e.g. a small key door and a big key
  // door); --expect-type picks which one to remove.
  DoorTypeTarget target;
  ASSIGN_OR_RETURN(target,
                   ResolveDoorTypeTarget(rom, room_id, x, y, *manifest_context,
                                         expected_type));
  const int old_type = static_cast<int>(target.door.type);
  if (old_type != expected_type) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Door type compare-and-swap failed at (%d, %d): expected 0x%02X, "
        "found 0x%02X",
        x, y, expected_type, old_type));
  }

  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  const int doors_before = static_cast<int>(room.GetDoors().size());
  if (target.door_index < 0 ||
      target.door_index >= static_cast<int>(room.GetDoors().size())) {
    return absl::OutOfRangeError("Resolved door index is out of range");
  }

  // Snapshot remaining doors for the response before mutating.
  std::vector<std::pair<int, int>> preserved_coords;
  preserved_coords.reserve(room.GetDoors().size());
  for (int i = 0; i < static_cast<int>(room.GetDoors().size()); ++i) {
    if (i == target.door_index) {
      continue;
    }
    preserved_coords.push_back(room.GetDoors()[i].GetTileCoords());
  }

  room.RemoveDoor(static_cast<size_t>(target.door_index));
  const int doors_after = static_cast<int>(room.GetDoors().size());
  if (doors_after != doors_before - 1) {
    return absl::DataLossError("Door removal did not shrink the door list");
  }

  const bool do_write = parser.HasFlag("write");
  formatter.BeginObject("Remove Door");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("door_index", target.door_index);
  formatter.AddField("x", x);
  formatter.AddField("y", y);
  formatter.AddField("position", target.door.position);
  formatter.AddField("direction", std::string(target.door.GetDirectionName()));
  formatter.AddHexField("removed_type", old_type, 2);
  formatter.AddField("removed_type_name",
                     std::string(target.door.GetTypeName()));
  formatter.AddField("doors_before", doors_before);
  formatter.AddField("doors_after", doors_after);
  formatter.AddField("preserved_door_count",
                     static_cast<int>(preserved_coords.size()));
  formatter.AddHexField("object_stream_pc", target.object_stream_pc, 6);
  formatter.AddHexField("object_stream_end_pc", target.object_stream_end_pc, 6);
  formatter.AddHexField("door_pointer_pc", target.door_pointer_pc, 6);
  formatter.AddHexField("door_entry_pc", target.door_entry_pc, 6);
  formatter.AddField("manifest", *parser.GetString("manifest"));
  formatter.AddField("manifest_write_policy", "block");
  formatter.AddField("stream_alias_status", "unique");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("allocator_capability", "copy_on_write");

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  if (IsNativeDungeonLayout(*rom)) {
    const auto status = SaveNativeRoomObjects(
        rom, room_id, room, &*manifest_context, do_write, formatter);
    formatter.AddField("status", status.ok() ? "success" : "error");
    formatter.EndObject();
    return status;
  }

  const absl::Status preflight_status = PreflightDoorRemoval(
      *rom, room_id, static_cast<size_t>(target.door_index), room,
      &*manifest_context);
  if (!preflight_status.ok()) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error",
                       std::string(preflight_status.message()));
    formatter.AddField("status", "error");
    formatter.EndObject();
    return preflight_status;
  }
  formatter.AddField("preflight_status", "success");

  if (do_write) {
    const zelda3::DungeonStreamLayout* layout =
        &manifest_context->allocator_layout;
    const absl::Status save_status = MutateAndSaveRomWithBackup(
        rom, formatter, [&room, layout]() { return room.SaveObjects(layout); });
    if (!save_status.ok()) {
      formatter.AddField("status", "error");
      formatter.EndObject();
      return save_status;
    }
    const absl::Status verify =
        CheckReopenedRoomObjects(rom->vector(), room_id, room);
    if (!verify.ok()) {
      formatter.AddField("readback_error", std::string(verify.message()));
      formatter.AddField("status", "error");
      formatter.EndObject();
      return verify;
    }
    formatter.AddField("readback_status", "verified");
  } else {
    formatter.AddField("write_status", "not_requested");
    formatter.AddField("save_status", "not_requested");
    formatter.AddField("readback_status", "not_requested");
  }

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-place-door
// ---------------------------------------------------------------------------

namespace {

absl::StatusOr<zelda3::DoorDirection> ParseDoorDirectionArg(
    const std::string& text) {
  const std::string lower = absl::AsciiStrToLower(text);
  if (lower == "north" || lower == "n" || lower == "0") {
    return zelda3::DoorDirection::North;
  }
  if (lower == "south" || lower == "s" || lower == "1") {
    return zelda3::DoorDirection::South;
  }
  if (lower == "west" || lower == "w" || lower == "2") {
    return zelda3::DoorDirection::West;
  }
  if (lower == "east" || lower == "e" || lower == "3") {
    return zelda3::DoorDirection::East;
  }
  return absl::InvalidArgumentError("--dir must be north, south, west or east");
}

}  // namespace

absl::Status DungeonPlaceDoorCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));

  std::string dir_text;
  ASSIGN_OR_RETURN(dir_text, GetRequiredString(parser, "dir"));
  zelda3::DoorDirection direction = zelda3::DoorDirection::North;
  ASSIGN_OR_RETURN(direction, ParseDoorDirectionArg(dir_text));

  int position = 0;
  const bool list_positions = parser.HasFlag("list-positions");
  if (!list_positions) {
    ASSIGN_OR_RETURN(position, GetRequiredInt(parser, "pos"));
    if (position < 0 || position > 11)
      return absl::InvalidArgumentError("--pos must be in range 0-11");
  }

  std::string type_text;
  ASSIGN_OR_RETURN(type_text, GetRequiredString(parser, "type"));

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kObjects));
  if (!list_positions && !manifest_context.has_value()) {
    return absl::FailedPreconditionError(
        "--manifest is required for dungeon-place-door");
  }

  // A hex type below 0x80 is a vanilla door; everything else must resolve to a
  // compiled OOSD entry (slug or 0x80..0xFE). Only load the compiled OOSO/OOSD
  // catalog when placing an expanded door so vanilla doors work on unbuilt edit
  // ROMs that lack compiled OOSO/OOSD tables.
  int type = 0;
  const bool type_is_hex = ParseHexString(type_text, &type);
  const bool expanded = !type_is_hex || (type >= zelda3::kMinExpandedDoorType &&
                                         type <= zelda3::kMaxExpandedDoorType);
  std::optional<ExpandedCliCatalog> expanded_catalog;
  const zelda3::ExpandedDoorDef* expanded_def = nullptr;
  if (expanded) {
    if (manifest_context) {
      ASSIGN_OR_RETURN(
          expanded_catalog,
          LoadExpandedCliCatalog(*rom, parser, &manifest_context->manifest,
                                 *parser.GetString("manifest")));
    } else {
      ASSIGN_OR_RETURN(expanded_catalog, LoadExpandedCliCatalog(*rom, parser));
    }
    uint8_t resolved = 0;
    ASSIGN_OR_RETURN(resolved, ResolveExpandedDoorType(
                                   expanded_catalog->catalog, type_text));
    type = resolved;
    expanded_def = expanded_catalog->catalog.FindDoor(resolved);
    RETURN_IF_ERROR(
        expanded_catalog->catalog.ValidateDoorFace(resolved, direction));
  } else {
    RETURN_IF_ERROR(ValidateDoorType(type, "type"));
  }

  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  const int doors_before = static_cast<int>(room.GetDoors().size());
  RETURN_IF_ERROR(room.object_load_status());
  const auto door_type = zelda3::DoorTypeFromRaw(static_cast<uint8_t>(type));
  if (list_positions) {
    std::optional<int> entrance, door;
    if (parser.HasFlag("access-entrance") ||
        parser.HasExplicitValue("access-entrance")) {
      ASSIGN_OR_RETURN(entrance, GetRequiredHex(parser, "access-entrance"));
    }
    if (parser.HasFlag("access-door") ||
        parser.HasExplicitValue("access-door")) {
      ASSIGN_OR_RETURN(door, GetRequiredInt(parser, "access-door"));
    }
    std::optional<zelda3::FurnishingAccess> access;
    int origin_plane = 0;
    std::array<bool, 4096> reachable{};
    if (entrance || door) {
      ASSIGN_OR_RETURN(access,
                       zelda3::ReadFurnishingAccess(
                           *rom, room, room_id, entrance, door,
                           parser.HasFlag("oracle-collision"), &origin_plane));
      reachable = zelda3::ReachableFurnishingAnchors(*access, {});
    }
    formatter.BeginObject("Door Placement Candidates");
    formatter.AddHexField("room_id", room_id, 3);
    formatter.AddField("direction",
                       zelda3::GetDoorDirectionName(direction).data());
    formatter.AddField(
        "scope",
        "slot occupancy, fixed ceilings and optional pre-placement 2x2 walk");
    formatter.AddField("receiving_landing", "unverified");
    if (access) {
      formatter.AddField("approach_origin", access->origin);
      formatter.AddField("origin_tile8_x", access->start.x);
      formatter.AddField("origin_tile8_y", access->start.y);
      formatter.AddField("origin_collision_plane", origin_plane);
      formatter.AddField("oracle_collision",
                         parser.HasFlag("oracle-collision"));
    }
    formatter.BeginArray("candidates");
    for (int slot = 0; slot < 12; ++slot) {
      const auto occupancy =
          zelda3::CheckDoorSlotOccupancy(room, direction, slot, door_type);
      zelda3::DoorLayoutEvidence layout;
      const auto layout_result = zelda3::CheckDoorLayout(
          *rom, room_id, room.layout_id(), direction, slot, door_type, &layout);
      const auto [x, y] =
          zelda3::DoorPositionManager::PositionToRenderTileCoords(slot,
                                                                  direction);
      formatter.BeginObject();
      formatter.AddField("position", slot);
      formatter.AddField("render_tile8_x", x);
      formatter.AddField("render_tile8_y", y);
      formatter.AddField("slot_available", occupancy.ok());
      if (!occupancy.ok())
        formatter.AddField("occupancy_reason",
                           std::string(occupancy.message()));
      formatter.AddField("local_fixed_ceiling", layout.local);
      formatter.AddField("receiving_fixed_ceiling", layout.receiving);
      if (layout.receiving_room >= 0)
        formatter.AddHexField("receiving_room", layout.receiving_room, 3);
      if (!layout_result.ok())
        formatter.AddField("layout_reason",
                           std::string(layout_result.message()));
      std::string approach = "unverified";
      if (door_type == zelda3::DoorType::NormalDoor ||
          door_type == zelda3::DoorType::NormalDoorLower) {
        const auto anchor =
            zelda3::DoorApproachAnchor(slot, direction, door_type);
        const int plane = door_type == zelda3::DoorType::NormalDoorLower;
        formatter.AddField("approach_tile8_x", anchor.x);
        formatter.AddField("approach_tile8_y", anchor.y);
        formatter.AddField("approach_collision_plane", plane);
        if (access && origin_plane != plane) {
          approach = "different_origin_plane";
        } else if (access) {
          const bool reached = anchor.x >= 0 && anchor.y >= 0 &&
                               anchor.x < 63 && anchor.y < 63 &&
                               reachable[anchor.y * 64 + anchor.x];
          approach = reached ? "reachable_in_static_model"
                             : "unreached_in_static_model";
        }
      }
      formatter.AddField("pre_edit_foot_route", approach);
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(
      zelda3::CheckDoorSlotOccupancy(room, direction, position, door_type));

  const auto [byte1, byte2] = zelda3::DoorPositionManager::EncodeDoorBytes(
      static_cast<uint8_t>(position),
      zelda3::DoorTypeFromRaw(static_cast<uint8_t>(type)), direction);
  const zelda3::Room::Door door =
      zelda3::Room::Door::FromRomBytes(byte1, byte2);
  ASSIGN_OR_RETURN(auto layout_intent, LayoutIntent(parser));
  if (!layout_intent)
    RETURN_IF_ERROR(zelda3::CheckDoorLayout(*rom, room_id, room.layout_id(),
                                            direction, position, door.type));
  room.AddDoor(door);
  const int doors_after = static_cast<int>(room.GetDoors().size());

  const bool do_write = parser.HasFlag("write");
  formatter.BeginObject("Place Door");
  if (layout_intent)
    formatter.AddField("layout_intent", *layout_intent);
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("direction", std::string(door.GetDirectionName()));
  formatter.AddField("position", position);
  const auto [tile_x, tile_y] = door.GetTileCoords();
  formatter.AddField("tile_x", tile_x);
  formatter.AddField("tile_y", tile_y);
  formatter.AddHexField("type", type, 2);
  formatter.AddField("is_expanded_door", expanded);
  if (expanded_def != nullptr) {
    formatter.AddField("expanded_door_slug", expanded_def->slug);
    formatter.AddHexField("base_behavior",
                          static_cast<uint8_t>(expanded_def->base_behavior), 2);
    formatter.AddField(
        "minecart_portal",
        (expanded_def->flags & zelda3::kExpandedDoorFlagMinecartPortal) != 0);
  } else {
    formatter.AddField("type_name", std::string(door.GetTypeName()));
  }
  formatter.AddHexField("door_byte1", byte1, 2);
  formatter.AddHexField("door_byte2", byte2, 2);
  formatter.AddField("doors_before", doors_before);
  formatter.AddField("doors_after", doors_after);
  formatter.AddField("manifest", *parser.GetString("manifest"));
  formatter.AddField("manifest_write_policy", "block");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("allocator_capability", "copy_on_write");

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  if (IsNativeDungeonLayout(*rom)) {
    const auto status = SaveNativeRoomObjects(
        rom, room_id, room, &*manifest_context, do_write, formatter);
    formatter.AddField("status", status.ok() ? "success" : "error");
    formatter.EndObject();
    return status;
  }

  const absl::Status preflight_status =
      PreflightDoorAddition(*rom, room_id, door, room, &*manifest_context);
  if (!preflight_status.ok()) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error",
                       std::string(preflight_status.message()));
    formatter.AddField("status", "error");
    formatter.EndObject();
    return preflight_status;
  }
  formatter.AddField("preflight_status", "success");

  if (do_write) {
    const zelda3::DungeonStreamLayout* layout =
        &manifest_context->allocator_layout;
    const absl::Status save_status = MutateAndSaveRomWithBackup(
        rom, formatter, [&room, layout]() { return room.SaveObjects(layout); });
    if (!save_status.ok()) {
      formatter.AddField("status", "error");
      formatter.EndObject();
      return save_status;
    }
    const absl::Status verify =
        CheckReopenedRoomObjects(rom->vector(), room_id, room);
    if (!verify.ok()) {
      formatter.AddField("readback_error", std::string(verify.message()));
      formatter.AddField("status", "error");
      formatter.EndObject();
      return verify;
    }
    formatter.AddField("readback_status", "verified");
  } else {
    formatter.AddField("write_status", "not_requested");
    formatter.AddField("save_status", "not_requested");
    formatter.AddField("readback_status", "not_requested");
  }

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-write-compiled-room-doors
// ---------------------------------------------------------------------------

namespace {

absl::StatusOr<nlohmann::json> LoadRoomDoorsJson(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot read --room-doors-json: %s", path));
  }
  const std::string text((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
  nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
  if (doc.is_discarded()) {
    return absl::InvalidArgumentError("--room-doors-json is not valid JSON");
  }
  if (doc.is_object() && doc.contains("doors")) {
    doc = doc["doors"];
  }
  if (!doc.is_array()) {
    return absl::InvalidArgumentError(
        "--room-doors-json must be an array or {\"doors\":[...]}");
  }
  return doc;
}

}  // namespace

absl::Status DungeonWriteCompiledRoomDoorsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));

  std::string doors_path;
  ASSIGN_OR_RETURN(doors_path, GetRequiredString(parser, "room-doors-json"));

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kObjects));
  if (!manifest_context.has_value()) {
    return absl::FailedPreconditionError(
        "--manifest is required for dungeon-write-compiled-room-doors");
  }

  ASSIGN_OR_RETURN(const nlohmann::json doors_doc,
                   LoadRoomDoorsJson(doors_path));

  // Load expanded catalog once if any entry needs it.
  std::optional<ExpandedCliCatalog> expanded_catalog;
  const auto ensure_expanded = [&]() -> absl::Status {
    if (expanded_catalog.has_value()) {
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(
        expanded_catalog,
        LoadExpandedCliCatalog(*rom, parser, &manifest_context->manifest,
                               *parser.GetString("manifest")));
    return absl::OkStatus();
  };

  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  const int doors_before = static_cast<int>(room.GetDoors().size());
  while (!room.GetDoors().empty()) {
    room.RemoveDoor(0);
  }

  formatter.BeginObject("Write Compiled Room Doors");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("room_doors_json", doors_path);
  formatter.AddField("doors_before", doors_before);
  formatter.BeginArray("doors");

  ASSIGN_OR_RETURN(auto layout_intent, LayoutIntent(parser));
  for (size_t i = 0; i < doors_doc.size(); ++i) {
    const auto& entry = doors_doc[i];
    if (!entry.is_object()) {
      formatter.EndArray();
      formatter.AddField("status", "error");
      formatter.EndObject();
      return absl::InvalidArgumentError(
          absl::StrFormat("doors[%zu] must be an object", i));
    }
    if (!entry.contains("dir") || !entry.contains("pos") ||
        !entry.contains("type")) {
      formatter.EndArray();
      formatter.AddField("status", "error");
      formatter.EndObject();
      return absl::InvalidArgumentError(
          absl::StrFormat("doors[%zu] requires dir, pos, type", i));
    }
    const std::string dir_text = entry.at("dir").get<std::string>();
    zelda3::DoorDirection direction = zelda3::DoorDirection::North;
    ASSIGN_OR_RETURN(direction, ParseDoorDirectionArg(dir_text));
    int position = 0;
    if (entry.at("pos").is_number_integer()) {
      position = entry.at("pos").get<int>();
    } else {
      position = std::stoi(entry.at("pos").get<std::string>());
    }
    if (position < 0 || position > 11) {
      formatter.EndArray();
      formatter.AddField("status", "error");
      formatter.EndObject();
      return absl::InvalidArgumentError("--pos must be in range 0-11");
    }
    std::string type_text;
    if (entry.at("type").is_string()) {
      type_text = entry.at("type").get<std::string>();
    } else if (entry.at("type").is_number_integer()) {
      type_text = absl::StrFormat("0x%02X", entry.at("type").get<int>());
    } else {
      formatter.EndArray();
      formatter.AddField("status", "error");
      formatter.EndObject();
      return absl::InvalidArgumentError(
          absl::StrFormat("doors[%zu].type must be hex string or int", i));
    }

    int type = 0;
    const bool type_is_hex = ParseHexString(type_text, &type);
    const bool expanded =
        !type_is_hex || (type >= zelda3::kMinExpandedDoorType &&
                         type <= zelda3::kMaxExpandedDoorType);
    const zelda3::ExpandedDoorDef* expanded_def = nullptr;
    if (expanded) {
      RETURN_IF_ERROR(ensure_expanded());
      uint8_t resolved = 0;
      ASSIGN_OR_RETURN(resolved, ResolveExpandedDoorType(
                                     expanded_catalog->catalog, type_text));
      type = resolved;
      expanded_def = expanded_catalog->catalog.FindDoor(resolved);
      RETURN_IF_ERROR(
          expanded_catalog->catalog.ValidateDoorFace(resolved, direction));
    } else {
      RETURN_IF_ERROR(ValidateDoorType(type, "type"));
    }

    const auto [byte1, byte2] = zelda3::DoorPositionManager::EncodeDoorBytes(
        static_cast<uint8_t>(position),
        zelda3::DoorTypeFromRaw(static_cast<uint8_t>(type)), direction);
    const zelda3::Room::Door door =
        zelda3::Room::Door::FromRomBytes(byte1, byte2);
    if (!layout_intent) {
      RETURN_IF_ERROR(zelda3::CheckDoorLayout(*rom, room_id, room.layout_id(),
                                              direction, position, door.type));
    }
    room.AddDoor(door);

    formatter.BeginObject("door");
    formatter.AddField("index", static_cast<int>(i));
    formatter.AddField("direction", std::string(door.GetDirectionName()));
    formatter.AddField("position", position);
    formatter.AddHexField("type", type, 2);
    formatter.AddField("is_expanded_door", expanded);
    if (expanded_def != nullptr) {
      formatter.AddField("expanded_door_slug", expanded_def->slug);
    }
    formatter.AddHexField("door_byte1", byte1, 2);
    formatter.AddHexField("door_byte2", byte2, 2);
    formatter.EndObject();
  }
  formatter.EndArray();

  const int doors_after = static_cast<int>(room.GetDoors().size());
  const bool do_write = parser.HasFlag("write");
  if (layout_intent)
    formatter.AddField("layout_intent", *layout_intent);
  formatter.AddField("doors_after", doors_after);
  formatter.AddField("manifest", *parser.GetString("manifest"));
  formatter.AddField("mode", do_write ? "write" : "dry-run");

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  if (IsNativeDungeonLayout(*rom)) {
    const auto status = SaveNativeRoomObjects(
        rom, room_id, room, &*manifest_context, do_write, formatter);
    formatter.AddField("status", status.ok() ? "success" : "error");
    formatter.EndObject();
    return status;
  }

  if (do_write) {
    const zelda3::DungeonStreamLayout* layout =
        &manifest_context->allocator_layout;
    const absl::Status save_status = MutateAndSaveRomWithBackup(
        rom, formatter, [&room, layout]() { return room.SaveObjects(layout); });
    if (!save_status.ok()) {
      formatter.AddField("status", "error");
      formatter.EndObject();
      return save_status;
    }
    const absl::Status verify =
        CheckReopenedRoomObjects(rom->vector(), room_id, room);
    if (!verify.ok()) {
      formatter.AddField("readback_error", std::string(verify.message()));
      formatter.AddField("status", "error");
      formatter.EndObject();
      return verify;
    }
    formatter.AddField("readback_status", "verified");
  } else {
    formatter.AddField("write_status", "not_requested");
    formatter.AddField("readback_status", "not_requested");
  }

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-list-pot-items
// ---------------------------------------------------------------------------

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
