#include "cli/handlers/game/dungeon_edit_commands_internal.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <system_error>

#include "absl/strings/match.h"
#include "cli/handlers/game/dungeon_room_states_commands.h"
#include "zelda3/dungeon/dungeon_torch_codec.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_state_manifest.h"

namespace yaze {
namespace cli {
namespace handlers {
namespace dungeon_edit_internal {

absl::StatusOr<std::string> GetRequiredString(
    const resources::ArgumentParser& parser, const char* name) {
  auto value = parser.GetString(name);
  if (!value.has_value()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Missing required argument '--%s'", name));
  }
  return *value;
}

absl::StatusOr<int> GetRequiredInt(const resources::ArgumentParser& parser,
                                   const char* name) {
  auto parsed = parser.GetInt(name);
  if (!parsed.ok()) {
    return parsed.status();
  }
  return parsed.value();
}

absl::StatusOr<int> GetOptionalInt(const resources::ArgumentParser& parser,
                                   const char* name, int default_value) {
  if (!parser.GetString(name).has_value()) {
    return default_value;
  }

  auto parsed = parser.GetInt(name);
  if (!parsed.ok()) {
    return parsed.status();
  }
  return parsed.value();
}

absl::Status ValidateRoomId(int room_id, const Rom* rom) {
  const int room_count = (rom != nullptr && rom->is_loaded())
                             ? zelda3::ResolveRoomCount(rom->vector())
                             : zelda3::kNumberOfRooms;
  if (room_id < 0 || room_id >= room_count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Room ID out of range: 0x%X (expected 0x00-0x%02X)",
                        room_id, room_count - 1));
  }
  return absl::OkStatus();
}

absl::Status SaveRomWithBackup(Rom* rom,
                               resources::OutputFormatter& formatter) {
  Rom::SaveSettings save_settings;
  save_settings.require_backup = true;
  auto disk_status = rom->SaveToFile(save_settings);
  if (!disk_status.ok()) {
    formatter.AddField("save_error", std::string(disk_status.message()));
    return disk_status;
  }

  formatter.AddField("save_status", "saved");
  return absl::OkStatus();
}

absl::StatusOr<std::optional<std::string>> LayoutIntent(
    const resources::ArgumentParser& parser) {
  auto intent = parser.GetString("layout-intent");
  if ((parser.HasFlag("layout-intent") ||
       parser.HasExplicitValue("layout-intent")) &&
      (!intent || intent->starts_with("--") ||
       intent->find_first_not_of(" \t\n\r") == std::string::npos)) {
    return absl::InvalidArgumentError("--layout-intent needs a written reason");
  }
  return intent;
}

absl::StatusOr<std::optional<StreamSaveManifestContext>>
LoadStreamSaveManifestContext(const resources::ArgumentParser& parser,
                              core::DungeonStreamType stream_type) {
  const auto manifest_path = parser.GetString("manifest");
  const auto alloc_range = parser.GetString("alloc-range");
  if (!manifest_path.has_value()) {
    if (alloc_range.has_value()) {
      return absl::InvalidArgumentError("--alloc-range requires --manifest");
    }
    return std::nullopt;
  }

  StreamSaveManifestContext context;
  RETURN_IF_ERROR(context.manifest.LoadFromFile(*manifest_path));
  const core::DungeonStreamLayout* manifest_layout =
      context.manifest.GetDungeonStreamLayout(stream_type);
  const char* stream_name =
      stream_type == core::DungeonStreamType::kSprites ? "sprites" : "objects";
  if (manifest_layout == nullptr) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Manifest does not define dungeon_stream_regions.%s", stream_name));
  }
  if (manifest_layout->strategy != core::DungeonWriteStrategy::kCopyOnWrite) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "dungeon_stream_regions.%s must use copy_on_write", stream_name));
  }

  ASSIGN_OR_RETURN(
      context.allocator_layout,
      core::ToDungeonStreamAllocatorLayout(stream_type, *manifest_layout));
  if (alloc_range.has_value()) {
    // Confines new streams to one reservation inside the manifest's
    // allocation space, so separate landings cannot interleave.
    const std::vector<std::string> parts = absl::StrSplit(*alloc_range, '-');
    int begin_snes = 0;
    int end_snes = 0;
    if (parts.size() != 2 || !ParseHexString(parts[0], &begin_snes) ||
        !ParseHexString(parts[1], &end_snes)) {
      return absl::InvalidArgumentError(
          "--alloc-range must be <snes_begin>-<snes_end>, e.g. "
          "0x29E800-0x2A8000");
    }
    const zelda3::DungeonStreamPcRange narrowed{SnesToPc(begin_snes),
                                                SnesToPc(end_snes)};
    const auto& ranges = context.allocator_layout.allocation_ranges;
    if (narrowed.begin >= narrowed.end ||
        std::none_of(ranges.begin(), ranges.end(), [&](const auto& range) {
          return range.begin <= narrowed.begin && narrowed.end <= range.end;
        })) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--alloc-range PC 0x%06X-0x%06X is not inside one manifest "
          "allocation range",
          narrowed.begin, narrowed.end));
    }
    context.allocator_layout.allocation_ranges = {narrowed};
  }
  return std::optional<StreamSaveManifestContext>(std::move(context));
}

// admission_source carries the caller's explicit Lyra page-Tile16 admission
// onto the scratch copy; the scratch ROM never saves to disk.
absl::StatusOr<std::unique_ptr<Rom>> LoadScratchRom(
    const std::vector<uint8_t>& image, const Rom* admission_source) {
  auto scratch_rom = std::make_unique<Rom>();
  Rom::LoadOptions options;
  options.strip_header = false;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(scratch_rom->LoadFromData(image, options));
  if (admission_source != nullptr &&
      admission_source->experimental_page_tile16()) {
    scratch_rom->EnableExperimentalPageTile16();
  }
  return scratch_rom;
}

int TotalWriteRangeBytes(
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges) {
  int total = 0;
  for (const auto& [begin, end] : ranges) {
    if (end > begin) {
      total += static_cast<int>(end - begin);
    }
  }
  return total;
}

void EmitWriteRanges(resources::OutputFormatter& formatter,
                     const std::vector<std::pair<uint32_t, uint32_t>>& ranges) {
  formatter.BeginArray("write_ranges");
  for (const auto& [begin, end] : ranges) {
    formatter.BeginObject();
    formatter.AddHexField("begin", begin, 6);
    formatter.AddHexField("end", end, 6);
    formatter.EndObject();
  }
  formatter.EndArray();
}

// In place when the stream fits; with a manifest, the allocator may move it
// into declared allocation space and update the object and door pointers.
// Every staged range is still checked against native storage at commit.
absl::Status SaveNativeRoomObjects(
    Rom* rom, int room_id, const zelda3::Room& room,
    const StreamSaveManifestContext* manifest_context, bool do_write,
    resources::OutputFormatter& formatter) {
  formatter.AddField("layout", "native");
  const auto fail = [&formatter](const absl::Status& status) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error", std::string(status.message()));
    return status;
  };
  const auto source = zelda3::ReadDungeonObjectStream(*rom, room_id);
  const bool unstaged_v2 = !source.ok() && manifest_context != nullptr &&
                           room_id >= zelda3::kMaxOosrV1DungeonRooms &&
                           room_id < zelda3::ResolveRoomCount(rom);
  if (!source.ok() && !unstaged_v2)
    return fail(source.status());
  const auto baseline = rom->vector();
  auto candidate = baseline;
  const auto staged = room.StageObjectSave(
      manifest_context != nullptr ? &manifest_context->allocator_layout
                                  : nullptr,
      candidate);
  if (!staged.ok())
    return fail(staged.status());
  std::vector<std::pair<uint32_t, uint32_t>> ranges = *staged;
  auto scratch_rom = LoadScratchRom(candidate, rom);
  if (!scratch_rom.ok())
    return fail(scratch_rom.status());
  if (room.chests_dirty()) {
    // Same chest planner as the legacy SavePlacedObject path, applied to the
    // staged candidate so the native commit checks one image.
    const auto lookup = [&](int id) -> const zelda3::Room* {
      return id == room_id ? &room : nullptr;
    };
    const auto plan = zelda3::BuildChestSavePlan(
        scratch_rom->get(), zelda3::ResolveRoomCount(scratch_rom->get()),
        lookup);
    if (!plan.ok())
      return fail(plan.status());
    std::vector<std::pair<uint32_t, uint32_t>> chest_ranges =
        plan->write_ranges();
    chest_ranges.emplace_back(
        plan->data_pc,
        static_cast<uint32_t>(plan->data_pc +
                              plan->original_capacity_bytes.size()));
    for (const auto& object_range : ranges) {
      for (const auto& chest_range : chest_ranges) {
        if (object_range.first < chest_range.second &&
            chest_range.first < object_range.second) {
          return fail(absl::FailedPreconditionError(
              "Object and chest save ranges overlap"));
        }
      }
    }
    if (manifest_context != nullptr &&
        !manifest_context->manifest
             .AnalyzePcWriteRanges(plan->protection_ranges())
             .empty()) {
      return fail(
          absl::PermissionDeniedError("Write conflict with Hack Manifest"));
    }
    if (const absl::Status applied =
            zelda3::ApplyChestSavePlan(scratch_rom->get(), *plan, lookup);
        !applied.ok())
      return fail(applied);
    candidate = (*scratch_rom)->vector();
    const auto writes = plan->write_ranges();
    ranges.insert(ranges.end(), writes.begin(), writes.end());
    formatter.AddField("chest_table_records",
                       static_cast<int>(room.GetChests().size()));
  }
  const auto planned = zelda3::ReadDungeonObjectStream(**scratch_rom, room_id);
  if (!planned.ok())
    return fail(planned.status());
  const uint32_t source_data_pc = source.ok() ? source->data_pc : 0u;
  formatter.AddHexField("source_data_pc", source_data_pc, 6);
  formatter.AddHexField("planned_data_pc", planned->data_pc, 6);
  formatter.AddField("planned_stream_bytes",
                     static_cast<int>(planned->encoded_stream.size()));
  formatter.AddField("storage_strategy", planned->data_pc == source_data_pc
                                             ? "native_in_place"
                                             : "native_copy_on_write");
  const bool check_chests = room.chests_dirty();
  return CommitNativeDungeonCandidate(
      rom, baseline, std::move(candidate), ranges,
      manifest_context != nullptr ? &manifest_context->manifest : nullptr,
      do_write, formatter, [&](const std::vector<uint8_t>& image) {
        RETURN_IF_ERROR(CheckReopenedRoomObjects(image, room_id, room));
        return check_chests ? CheckReopenedRoomChests(image, room_id, room)
                            : absl::OkStatus();
      });
}

absl::Status ValidateObjectSaveManifestConflicts(
    const Rom& source_rom, int room_id, const zelda3::Room& pending_room,
    const StreamSaveManifestContext& context) {
  std::vector<std::pair<uint32_t, uint32_t>> ranges;

  // Match DungeonEditorV2's conservative object-save prediction: validate the
  // selected in-place stream, the door pointer, every possible COW allocation,
  // and the selected object-pointer slot before exercising either save path.
  const auto room_layout =
      zelda3::ResolveDungeonRoomLayout(source_rom.vector());
  const bool is_v2_split =
      room_layout.ok() && room_layout->uses_v2_tables(room_id);

  uint64_t current_pointer_slot = 0;
  if (is_v2_split) {
    current_pointer_slot =
        *zelda3::ResolveV2RoomObjectSlotPc(*room_layout, room_id);
  } else {
    uint32_t object_pointer_table_snes = 0;
    ASSIGN_OR_RETURN(object_pointer_table_snes,
                     source_rom.ReadLong(zelda3::kRoomObjectPointer));
    const uint32_t object_pointer_table_pc =
        SnesToPc(object_pointer_table_snes);
    current_pointer_slot = static_cast<uint64_t>(object_pointer_table_pc) +
                           static_cast<uint64_t>(room_id) * 3u;
  }
  if (current_pointer_slot + 3u > source_rom.size()) {
    return absl::OutOfRangeError(
        "Selected object pointer slot is outside the ROM");
  }

  uint32_t current_stream_snes = 0;
  ASSIGN_OR_RETURN(current_stream_snes,
                   source_rom.ReadLong(static_cast<int>(current_pointer_slot)));
  const bool unstaged_v2_room =
      is_v2_split && (current_stream_snes & 0xFFFFFFu) == 0u;
  if (!unstaged_v2_room) {
    const uint32_t current_stream_pc = SnesToPc(current_stream_snes);
    const uint64_t current_stream_end =
        static_cast<uint64_t>(current_stream_pc) +
        pending_room.EncodeObjects().size() + 2u;
    if (current_stream_end > std::numeric_limits<uint32_t>::max()) {
      return absl::OutOfRangeError("Selected object write range overflows");
    }
    ranges.emplace_back(current_stream_pc,
                        static_cast<uint32_t>(current_stream_end));
  }

  const uint64_t door_pointer_slot =
      is_v2_split ? static_cast<uint64_t>(
                        *zelda3::ResolveV2RoomDoorSlotPc(*room_layout, room_id))
                  : static_cast<uint64_t>(zelda3::kDoorPointers) +
                        static_cast<uint64_t>(room_id) * 3u;
  if (door_pointer_slot + 3u > std::numeric_limits<uint32_t>::max()) {
    return absl::OutOfRangeError("Selected door pointer range overflows");
  }
  ranges.emplace_back(static_cast<uint32_t>(door_pointer_slot),
                      static_cast<uint32_t>(door_pointer_slot + 3u));

  for (const auto& range : context.allocator_layout.allocation_ranges) {
    ranges.emplace_back(range.begin, range.end);
  }
  const uint32_t pointer_width = context.allocator_layout.pointer_encoding ==
                                         zelda3::DungeonPointerEncoding::kLong24
                                     ? 3u
                                     : 2u;
  const uint64_t cow_pointer_slot =
      is_v2_split
          ? current_pointer_slot
          : static_cast<uint64_t>(context.allocator_layout.pointer_table_pc) +
                static_cast<uint64_t>(room_id) * pointer_width;
  if (cow_pointer_slot + pointer_width > std::numeric_limits<uint32_t>::max()) {
    return absl::OutOfRangeError("Selected COW pointer range overflows");
  }
  ranges.emplace_back(static_cast<uint32_t>(cow_pointer_slot),
                      static_cast<uint32_t>(cow_pointer_slot + pointer_width));

  const auto conflicts = context.manifest.AnalyzePcWriteRanges(ranges);
  if (conflicts.empty() ||
      context.write_policy != project::RomWritePolicy::kBlock) {
    return absl::OkStatus();
  }
  return absl::PermissionDeniedError("Write conflict with Hack Manifest");
}

absl::StatusOr<int> GetRequiredHex(const resources::ArgumentParser& parser,
                                   const char* name) {
  auto value_or = GetRequiredString(parser, name);
  if (!value_or.ok()) {
    return value_or.status();
  }

  int value = 0;
  if (!ParseHexString(*value_or, &value)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid --%s value '%s' (expected integer/hex)", name, *value_or));
  }
  return value;
}

bool ContainsRoomId(const std::vector<uint32_t>& room_ids, int room_id) {
  return std::find(room_ids.begin(), room_ids.end(),
                   static_cast<uint32_t>(room_id)) != room_ids.end();
}

bool IsLoRomDataPointer(uint32_t snes_address) {
  if ((snes_address & 0xFFFFu) < 0x8000u) {
    return false;
  }
  const uint8_t normalized_bank =
      static_cast<uint8_t>((snes_address >> 16) & 0x7Fu);
  if (normalized_bank >= 0x7Eu) {
    return false;
  }
  const uint32_t pc_address = SnesToPc(snes_address);
  return (PcToSnes(pc_address) & 0x7FFFFFu) == (snes_address & 0x7FFFFFu);
}

bool IsValidRomRange(const Rom& rom, uint64_t start, uint64_t length) {
  return start <= rom.size() && length <= rom.size() - start;
}

absl::Status ValidateDungeonWriteBaseline(const Rom& rom, bool strip_header) {
  if (rom.dirty()) {
    return absl::FailedPreconditionError(
        "Dungeon write requires a clean file-backed ROM; save or "
        "discard unrelated in-memory edits first");
  }
  if (rom.filename().empty()) {
    return absl::FailedPreconditionError(
        "Dungeon write requires a ROM filename");
  }

  Rom disk_rom;
  Rom::LoadOptions options;
  options.strip_header = strip_header;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(disk_rom.LoadFromFile(rom.filename(), options));
  if (disk_rom.vector() != rom.vector() ||
      disk_rom.copier_header() != rom.copier_header()) {
    return absl::FailedPreconditionError(
        "Dungeon write requires in-memory ROM bytes to exactly match "
        "the current file; refusing to persist unrelated or stale bytes");
  }
  return absl::OkStatus();
}

}  // namespace dungeon_edit_internal

using namespace dungeon_edit_internal;

absl::StatusOr<uint32_t> ResolveRoomHeaderPcStrict(const Rom& rom,
                                                   int room_id) {
  RETURN_IF_ERROR(ValidateRoomId(room_id, &rom));
  const auto& bytes = rom.vector();
  uint16_t header_offset = 0;
  uint8_t header_bank = 0;

  if (zelda3::Oosr2RoomInspection::HasDescriptor(bytes)) {
    ASSIGN_OR_RETURN(const auto layout,
                     zelda3::ResolveDungeonRoomLayout(bytes));
    if (room_id >= layout.room_count) {
      return absl::OutOfRangeError(
          absl::StrFormat("Room ID out of range: 0x%X (expected 0x00-0x%02X)",
                          room_id, layout.room_count - 1));
    }
    const auto v2_slot = zelda3::ResolveV2RoomHeaderSlotPc(layout, room_id);
    const uint64_t slot_pc =
        v2_slot.has_value()
            ? static_cast<uint64_t>(*v2_slot)
            : (0x110000ull + static_cast<uint64_t>(room_id) * 2u);
    if (!IsValidRomRange(rom, slot_pc, 2)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Dungeon room 0x%03X header pointer slot is outside the ROM",
          room_id));
    }
    ASSIGN_OR_RETURN(header_offset, rom.ReadWord(static_cast<int>(slot_pc)));
    header_bank =
        static_cast<uint8_t>((zelda3::kOosrV2HeaderPointersSnes >> 16) & 0x7Fu);
    if (v2_slot.has_value() && header_offset == 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Dungeon room 0x%03X header slot is unstaged (null pointer)",
          room_id));
    }
  } else {
    if (zelda3::kRoomHeaderPointer > 0 &&
        IsValidRomRange(rom, zelda3::kRoomHeaderPointer - 1, 1) &&
        bytes[zelda3::kRoomHeaderPointer - 1] == 0x22) {
      return absl::FailedPreconditionError(
          "Dungeon room-header JSL hook at $01:B5DC requires a valid OOSR v2 "
          "descriptor");
    }
    if (!IsValidRomRange(rom, zelda3::kRoomHeaderPointer, 3) ||
        !IsValidRomRange(rom, zelda3::kRoomHeaderPointerBank, 1)) {
      return absl::FailedPreconditionError(
          "Dungeon room-header pointer metadata is outside the ROM");
    }

    uint32_t table_snes = 0;
    ASSIGN_OR_RETURN(table_snes, rom.ReadLong(zelda3::kRoomHeaderPointer));
    if (!IsLoRomDataPointer(table_snes)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Dungeon room-header pointer table is not a valid LoROM pointer: "
          "0x%06X",
          table_snes));
    }
    const uint32_t table_pc = SnesToPc(table_snes);
    const uint64_t slot_pc =
        static_cast<uint64_t>(table_pc) + static_cast<uint64_t>(room_id) * 2u;
    if (!IsValidRomRange(rom, slot_pc, 2)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Dungeon room 0x%03X header pointer slot is outside the ROM",
          room_id));
    }

    ASSIGN_OR_RETURN(header_offset, rom.ReadWord(static_cast<int>(slot_pc)));
    ASSIGN_OR_RETURN(header_bank, rom.ReadByte(zelda3::kRoomHeaderPointerBank));
  }

  const uint32_t header_snes =
      (static_cast<uint32_t>(header_bank) << 16) | header_offset;
  if (!IsLoRomDataPointer(header_snes)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Dungeon room 0x%03X header is not a valid LoROM pointer: 0x%06X",
        room_id, header_snes));
  }

  const uint32_t header_pc = SnesToPc(header_snes);
  if (!IsValidRomRange(rom, header_pc, 14)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Dungeon room 0x%03X header is outside the ROM", room_id));
  }
  return header_pc;
}

// The decoder returns stream objects grouped by list, so lists are compared
// separately; within a list, order is the draw order and must match.
absl::Status CheckReopenedRoomObjects(const std::vector<uint8_t>& image,
                                      int room_id,
                                      const zelda3::Room& expected) {
  ASSIGN_OR_RETURN(auto scratch_rom, LoadScratchRom(image));
  const zelda3::Room reopened =
      zelda3::LoadRoomFromRom(scratch_rom.get(), room_id);
  const auto list = [](const zelda3::Room& room, int index) {
    std::vector<std::tuple<int, int, int, int>> out;
    for (const auto& object : room.GetTileObjects()) {
      if (zelda3::UsesRoomObjectStream(object) &&
          object.GetLayerValue() == index) {
        out.emplace_back(object.id_, object.x(), object.y(), object.size_);
      }
    }
    return out;
  };
  const auto doors = [](const zelda3::Room& room) {
    std::vector<std::pair<uint8_t, uint8_t>> out;
    for (const auto& door : room.GetDoors()) {
      out.push_back(door.EncodeBytes());
    }
    return out;
  };
  for (int index = 0; index < 3; ++index) {
    if (list(reopened, index) != list(expected, index)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Object list %d does not survive save/reopen", index));
    }
  }
  if (doors(reopened) != doors(expected) ||
      (expected.GetDoors().empty() &&
       reopened.door_marker() != expected.door_marker())) {
    return absl::FailedPreconditionError("Doors do not survive save/reopen");
  }
  // The room loader reads doors from the stream, but the game reads them
  // through kDoorPointers; a stale pointer reopens cleanly and plays wrong.
  ASSIGN_OR_RETURN(const auto stream,
                   zelda3::ReadDungeonObjectStream(*scratch_rom, room_id));
  ASSIGN_OR_RETURN(const uint32_t door_offset,
                   zelda3::DungeonObjectDoorListOffset(stream.encoded_stream));
  ASSIGN_OR_RETURN(const auto layout, zelda3::ResolveDungeonRoomLayout(image));
  const uint32_t slot = layout.uses_v2_tables(room_id)
                            ? *zelda3::ResolveV2RoomDoorSlotPc(layout, room_id)
                            : zelda3::kDoorPointers + room_id * 3;
  ASSIGN_OR_RETURN(const uint32_t door_pointer, scratch_rom->ReadLong(slot));
  if (SnesToPc(door_pointer & 0x7FFFFF) != stream.data_pc + door_offset) {
    if (const auto* original = expected.rom()) {
      ASSIGN_OR_RETURN(const auto source,
                       zelda3::ReadDungeonObjectStream(*original, room_id));
      ASSIGN_OR_RETURN(const auto source_pointer, original->ReadLong(slot));
      ASSIGN_OR_RETURN(
          const bool detached,
          zelda3::KeepDetachedDungeonDoors(
              source, source_pointer,
              std::span(stream.encoded_stream).subspan(door_offset)));
      if (detached && source_pointer == door_pointer) {
        ASSIGN_OR_RETURN(const auto range,
                         zelda3::ReadDungeonRoomDoorRange(*original, room_id));
        if (range && range->end <= image.size() &&
            std::equal(original->data() + range->begin,
                       original->data() + range->end,
                       image.begin() + range->begin))
          return absl::OkStatus();
      }
    }
    return absl::FailedPreconditionError(absl::StrFormat(
        "Door pointer $%06X does not reach the saved door list at PC 0x%06X",
        door_pointer, stream.data_pc + door_offset));
  }
  return absl::OkStatus();
}

absl::Status CheckReopenedRoomChests(const std::vector<uint8_t>& image,
                                     int room_id,
                                     const zelda3::Room& expected) {
  ASSIGN_OR_RETURN(auto scratch_rom, LoadScratchRom(image));
  const zelda3::Room reopened =
      zelda3::LoadRoomFromRom(scratch_rom.get(), room_id);
  const auto& got = reopened.GetChests();
  const auto& want = expected.GetChests();
  if (got.size() != want.size()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Chest records do not survive save/reopen: %d saved, %d reopened",
        static_cast<int>(want.size()), static_cast<int>(got.size())));
  }
  for (size_t i = 0; i < want.size(); ++i) {
    if (got[i].id != want[i].id || got[i].size != want[i].size) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Chest record %d does not survive save/reopen", static_cast<int>(i)));
    }
  }
  return absl::OkStatus();
}

bool IsNativeDungeonLayout(const Rom& rom) {
  return rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout());
}

absl::Status RefuseInvalidDungeonLayout(const Rom& rom) {
  const auto layout = rom.InspectLyraLayout();
  if (layout.presence != rom::LyraLayoutPresence::kInvalid) {
    return absl::OkStatus();
  }
  return absl::FailedPreconditionError(
      layout.error.empty() ? "Invalid Lyra layout" : layout.error);
}

absl::Status CommitNativeDungeonCandidate(
    Rom* rom, const std::vector<uint8_t>& baseline,
    std::vector<uint8_t> candidate,
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges,
    const core::HackManifest* manifest, bool do_write,
    resources::OutputFormatter& formatter, const NativeImageCheck& check) {
  const auto fail = [&formatter](const absl::Status& status) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error", std::string(status.message()));
    return status;
  };
  if (manifest != nullptr && !manifest->AnalyzePcWriteRanges(ranges).empty())
    return fail(
        absl::PermissionDeniedError("Write conflict with Hack Manifest"));
  const auto owned = rom::NativeOverworldOwnedRanges(
      rom->InspectLyraLayout(), baseline.data(), baseline.size());
  if (!owned.ok())
    return fail(owned.status());
  for (const auto& [begin, end] : ranges) {
    for (const auto& [owned_begin, owned_end] : *owned) {
      if (begin < owned_end && owned_begin < end)
        return fail(absl::PermissionDeniedError(absl::StrFormat(
            "Dungeon write 0x%06X-0x%06X overlaps native overworld storage "
            "0x%06X-0x%06X",
            begin, end, owned_begin, owned_end)));
    }
  }
  // Rom::CommitNativeDungeonImage refuses the same bytes on --write; checking
  // here keeps a dry run from reporting passed for a write that would fail.
  if (candidate.size() != baseline.size())
    return fail(absl::InvalidArgumentError(
        "Native dungeon candidate differs in size from the ROM"));
  int changed_bytes = 0;
  for (size_t pc = 0; pc < candidate.size(); ++pc) {
    if (candidate[pc] == baseline[pc])
      continue;
    ++changed_bytes;
    if (std::none_of(ranges.begin(), ranges.end(), [pc](const auto& range) {
          return pc >= range.first && pc < range.second;
        }))
      return fail(absl::PermissionDeniedError(absl::StrFormat(
          "Native dungeon candidate changed unplanned byte 0x%06X", pc)));
  }
  if (const absl::Status reopened = check(candidate); !reopened.ok())
    return fail(reopened);
  formatter.AddField("preflight_status", "passed");
  formatter.BeginArray("write_ranges");
  for (const auto& [begin, end] : ranges) {
    formatter.BeginObject();
    formatter.AddHexField("begin", begin, 6);
    formatter.AddHexField("end", end, 6);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.AddField("changed_bytes", changed_bytes);
  if (!do_write)
    return absl::OkStatus();

  RETURN_IF_ERROR(MutateAndSaveRomWithBackup(rom, formatter, [&]() {
    return rom->CommitNativeDungeonImage(baseline, std::move(candidate),
                                         ranges);
  }));
  Rom disk;
  RETURN_IF_ERROR(disk.LoadFromFile(rom->filename()));
  if (disk.vector() != rom->vector())
    return absl::DataLossError("Saved ROM differs from the committed image");
  if (const absl::Status saved = check(disk.vector()); !saved.ok())
    return absl::DataLossError(absl::StrCat(
        "Saved ROM does not reopen to the edited room: ", saved.message()));
  formatter.AddField("verified_reload", true);
  return absl::OkStatus();
}

namespace {

constexpr size_t kMaxPlanBinBytes = 64 * 1024;

absl::StatusOr<std::vector<uint8_t>> ReadPlanBinFile(
    const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return absl::NotFoundError(
        absl::StrFormat("Object bin file not found: %s", path.string()));
  }
  const auto size = std::filesystem::file_size(path, ec);
  if (ec) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Cannot stat object bin file %s: %s", path.string(), ec.message()));
  }
  if (size == 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Object bin file is empty (0 bytes): %s", path.string()));
  }
  if (size > kMaxPlanBinBytes) {
    return absl::ResourceExhaustedError(
        absl::StrFormat("Object bin file exceeds %zu bytes: %s",
                        kMaxPlanBinBytes, path.string()));
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Cannot open object bin file: %s", path.string()));
  }
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  input.read(reinterpret_cast<char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  if (!input || input.gcount() != static_cast<std::streamsize>(bytes.size())) {
    return absl::DataLossError(
        absl::StrFormat("Short read on object bin file: %s", path.string()));
  }
  return bytes;
}

// Atomically replaces `dest_path` via a sibling temp file + rename and verifies
// reload bytes and stream bounds. Leaves zero `.bak` files beside tracked bins.
absl::Status WriteBinAtomicVerified(const std::filesystem::path& dest_path,
                                    const std::vector<uint8_t>& bytes,
                                    bool expanded_records) {
  std::error_code ec;
  const bool existed = std::filesystem::exists(dest_path, ec);
  if (ec) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Cannot inspect output bin path %s: %s",
                        dest_path.string(), ec.message()));
  }
  if (existed && !std::filesystem::is_regular_file(dest_path, ec)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Output bin path is not a regular file: %s", dest_path.string()));
  }
  std::optional<std::vector<uint8_t>> prior_bytes;
  if (existed) {
    std::ifstream prev(dest_path, std::ios::binary);
    if (prev) {
      prior_bytes.emplace(std::istreambuf_iterator<char>(prev),
                          std::istreambuf_iterator<char>());
    }
  }
  if (dest_path.has_parent_path() && !dest_path.parent_path().empty()) {
    std::filesystem::create_directories(dest_path.parent_path(), ec);
    if (ec) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot create parent directory for %s: %s",
                          dest_path.string(), ec.message()));
    }
  }
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::filesystem::path tmp_path = dest_path;
  tmp_path += absl::StrFormat(".tmp.%lld", static_cast<long long>(stamp));
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "Cannot create temporary bin file: %s", tmp_path.string()));
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      std::filesystem::remove(tmp_path, ec);
      return absl::DataLossError(absl::StrFormat(
          "Failed writing temporary bin file: %s", tmp_path.string()));
    }
  }
  std::filesystem::rename(tmp_path, dest_path, ec);
  if (ec) {
    std::error_code rm_ec;
    std::filesystem::remove(tmp_path, rm_ec);
    return absl::PermissionDeniedError(absl::StrFormat(
        "Failed atomic rename into %s: %s", dest_path.string(), ec.message()));
  }

  auto restore_previous = [&]() {
    std::error_code rb_ec;
    if (prior_bytes.has_value()) {
      std::ofstream rb(dest_path, std::ios::binary | std::ios::trunc);
      if (rb) {
        rb.write(reinterpret_cast<const char*>(prior_bytes->data()),
                 static_cast<std::streamsize>(prior_bytes->size()));
        rb.flush();
      }
    } else {
      std::filesystem::remove(dest_path, rb_ec);
    }
  };

  auto reloaded = ReadPlanBinFile(dest_path);
  if (!reloaded.ok() || *reloaded != bytes) {
    restore_previous();
    return absl::DataLossError(absl::StrFormat(
        "Written bin %s failed byte-identical reload verification",
        dest_path.string()));
  }
  auto extent = zelda3::InspectDungeonObjectBytes(*reloaded, expanded_records);
  if (!extent.ok() || extent->size != reloaded->size()) {
    restore_previous();
    return absl::DataLossError(absl::StrFormat(
        "Written bin %s failed object-stream bounds verification on reload",
        dest_path.string()));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::optional<zelda3::ExpandedEntityCatalog>>
LoadBinExpandedCatalog(const resources::ArgumentParser& parser, const Rom* rom,
                       const project::YazeProject* project) {
  const auto objects_json = parser.GetString("objects-json");
  const auto doors_json = parser.GetString("doors-json");
  if (objects_json.has_value() || doors_json.has_value()) {
    zelda3::ExpandedEntityCatalog catalog;
    if (objects_json.has_value()) {
      ASSIGN_OR_RETURN(const auto path,
                       resources::ResolveStableArtifactPath(*objects_json));
      RETURN_IF_ERROR(catalog.LoadObjectsJsonFromFile(path));
    }
    if (doors_json.has_value()) {
      ASSIGN_OR_RETURN(const auto path,
                       resources::ResolveStableArtifactPath(*doors_json));
      RETURN_IF_ERROR(catalog.LoadDoorsJsonFromFile(path));
    }
    return catalog;
  }
  if (project != nullptr && !project->code_folder.empty()) {
    const std::filesystem::path code_root(
        project->GetAbsolutePath(project->code_folder));
    ASSIGN_OR_RETURN(
        auto loaded,
        zelda3::ExpandedEntityCatalog::LoadFromCodeFolder(code_root));
    if (loaded.has_value()) {
      return loaded;
    }
  }
  if (rom != nullptr && rom->is_loaded()) {
    const auto* manifest = project ? &project->hack_manifest : nullptr;
    const std::filesystem::path code_root =
        (project != nullptr && !project->code_folder.empty())
            ? std::filesystem::path(
                  project->GetAbsolutePath(project->code_folder))
            : std::filesystem::path{};
    ASSIGN_OR_RETURN(
        auto loaded,
        zelda3::ExpandedEntityCatalog::LoadFromRomWithProjectFallback(
            *rom, manifest, {}, code_root));
    if (!loaded.objects().empty() || !loaded.doors().empty()) {
      return loaded;
    }
  }
  return std::nullopt;
}

struct ProjectD4AsmCandidate {
  std::filesystem::path root;
  std::filesystem::path asm_path;
};

std::vector<ProjectD4AsmCandidate> CollectProjectD4AsmCandidates(
    const std::filesystem::path& primary_root, std::string_view manifest_source,
    const project::YazeProject* project) {
  std::vector<ProjectD4AsmCandidate> out;
  std::set<std::string> seen;
  auto add_candidate = [&](const std::filesystem::path& root,
                           const std::filesystem::path& candidate) {
    if (candidate.empty()) {
      return;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(candidate, ec)) {
      return;
    }
    const auto canonical = std::filesystem::weakly_canonical(candidate, ec);
    const std::string key =
        (ec ? candidate.lexically_normal() : canonical).string();
    if (!seen.insert(key).second) {
      return;
    }
    out.push_back({root, candidate});
  };

  std::filesystem::path code_root;
  if (project != nullptr && !project->code_folder.empty()) {
    code_root =
        std::filesystem::path(project->GetAbsolutePath(project->code_folder));
  }

  if (!manifest_source.empty()) {
    const std::filesystem::path src(manifest_source);
    if (absl::EqualsIgnoreCase(src.extension().string(), ".asm")) {
      if (src.is_absolute()) {
        add_candidate(primary_root.empty() ? code_root : primary_root, src);
      } else {
        if (!primary_root.empty()) {
          add_candidate(primary_root, primary_root / src);
        }
        if (!code_root.empty()) {
          add_candidate(code_root, code_root / src);
        }
      }
    }
  }
  if (!primary_root.empty()) {
    add_candidate(primary_root,
                  primary_root / zelda3::kDefaultD4WaterControlAsmPath);
  }
  if (!code_root.empty()) {
    add_candidate(code_root, code_root / zelda3::kDefaultD4WaterControlAsmPath);
  }
  return out;
}

absl::Status CheckBinAgainstProjectAsm(
    const std::filesystem::path& target_bin,
    const std::vector<ProjectD4AsmCandidate>& asm_candidates) {
  for (const auto& candidate : asm_candidates) {
    auto ref = zelda3::FindCompositeAsmReferenceForBin(
        candidate.root, target_bin, candidate.asm_path);
    if (!ref.ok()) {
      return ref.status();
    }
    if (ref->has_value()) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Target object bin %s is referenced by composite %s",
                          target_bin.string(), (*ref)->reason));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status DungeonApplyObjectPlanCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"room", "object-plan"}));
  if (parser.GetString("alloc-range").has_value() ||
      parser.HasFlag("alloc-range")) {
    return absl::InvalidArgumentError(
        "Object plans use the same manifest allocation as dungeon-render; "
        "--alloc-range is not supported");
  }
  for (const char* name : {"object-plan", "manifest", "bin", "out",
                           "objects-json", "doors-json"}) {
    const auto value = parser.GetString(name);
    if ((value.has_value() && value->empty()) ||
        (parser.HasFlag(name) && !value.has_value())) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s requires a file path", name));
    }
  }
  RETURN_IF_ERROR(ValidateRoomStateArgs(parser));
  const bool has_bin = parser.GetString("bin").has_value();
  const bool has_room_state = parser.GetString("room-state").has_value();
  if (has_bin && has_room_state) {
    return absl::InvalidArgumentError("Cannot combine --bin and --room-state");
  }
  if (!has_bin && !has_room_state) {
    if (parser.GetString("out").has_value() || parser.HasFlag("out")) {
      return absl::InvalidArgumentError(
          "--out is only supported with --bin or --room-state");
    }
    if (parser.GetString("room-states").has_value() ||
        parser.GetString("state-root").has_value()) {
      return absl::InvalidArgumentError(
          "--room-states and --state-root require --room-state");
    }
  } else {
    if (parser.GetString("manifest").has_value() ||
        parser.GetString("catalog-build-receipt").has_value()) {
      return absl::InvalidArgumentError(
          "--manifest and --catalog-build-receipt are only supported for ROM "
          "writes, not --bin or --room-state");
    }
  }
  ASSIGN_OR_RETURN(const int room_id, parser.GetInt("room"));
  if (room_id < 0 || room_id >= zelda3::kMaxExpandedDungeonRooms) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Room ID out of range: 0x%X (expected 0x00-0x%02X)",
                        room_id, zelda3::kMaxExpandedDungeonRooms - 1));
  }
  return absl::OkStatus();
}

absl::Status DungeonApplyObjectPlanCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  const bool has_bin =
      parser.GetString("bin").has_value() || parser.HasFlag("bin");
  const bool has_room_state = parser.GetString("room-state").has_value() ||
                              parser.HasFlag("room-state");
  if (!has_bin && !has_room_state) {
    return Execute(rom, parser, formatter);
  }
  RETURN_IF_ERROR(ValidateArgs(parser));
  ASSIGN_OR_RETURN(const int room_id, parser.GetInt("room"));
  const bool do_write = parser.HasFlag("write");
  ASSIGN_OR_RETURN(const auto plan_path, resources::ResolveStableArtifactPath(
                                             *parser.GetString("object-plan")));
  ASSIGN_OR_RETURN(const auto plan, LoadDungeonObjectPlanFile(plan_path));

  std::filesystem::path source_bin_path;
  std::vector<uint8_t> initial_bytes;
  if (has_room_state) {
    ASSIGN_OR_RETURN(const auto inputs, LoadRoomStateInputs(parser, project_));
    const std::string state_name = *parser.GetString("room-state");
    const zelda3::RoomStateSet* room_set = inputs.manifest.FindRoom(room_id);
    const zelda3::RoomStateDefinition* state_def =
        room_set != nullptr ? room_set->FindState(state_name) : nullptr;
    if (state_def != nullptr) {
      if (state_def->objects.native) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "room 0x%02X state '%s' uses the ROM's native object stream; edit "
            "the ROM directly without --room-state",
            room_id, state_name));
      }
      if (state_def->objects.composite_asm) {
        return absl::FailedPreconditionError(
            absl::StrFormat("room 0x%02X state '%s': %s", room_id, state_name,
                            state_def->objects.unsupported_reason));
      }
      if (do_write && state_def->objects.build_generated) {
        const std::string producer =
            state_def->objects.build_producer.empty()
                ? zelda3::BuildGeneratedRoomStateProducer(
                      state_def->objects.file)
                : state_def->objects.build_producer;
        return absl::FailedPreconditionError(absl::StrFormat(
            "room 0x%02X state '%s' object bin %s is build_generated "
            "(read-only) and cannot be edited with --write; regenerate it with "
            "%s",
            room_id, state_name, state_def->objects.file, producer));
      }
      if (inputs.source_kind == "json" && !state_def->objects.file.empty()) {
        const auto asm_candidates = CollectProjectD4AsmCandidates(
            inputs.root, inputs.manifest.source, project_);
        const std::filesystem::path candidate_bin =
            inputs.root / std::filesystem::path(state_def->objects.file);
        RETURN_IF_ERROR(
            CheckBinAgainstProjectAsm(candidate_bin, asm_candidates));
        for (const auto& asm_candidate : asm_candidates) {
          auto asm_manifest = zelda3::DiscoverRoomStatesFromD4WaterAsm(
              asm_candidate.root, asm_candidate.asm_path);
          if (!asm_manifest.ok()) {
            continue;
          }
          const zelda3::RoomStateSet* asm_room =
              asm_manifest->FindRoom(room_id);
          const zelda3::RoomStateDefinition* asm_state =
              asm_room != nullptr ? asm_room->FindState(state_name) : nullptr;
          if (asm_state == nullptr) {
            continue;
          }
          if (asm_state->objects.composite_asm) {
            return absl::FailedPreconditionError(absl::StrFormat(
                "room 0x%02X state '%s' (via JSON manifest %s) disagrees with "
                "project ASM: %s",
                room_id, state_name, inputs.manifest_path.string(),
                asm_state->objects.unsupported_reason));
          }
          if (do_write && asm_state->objects.build_generated) {
            const std::string producer =
                asm_state->objects.build_producer.empty()
                    ? zelda3::BuildGeneratedRoomStateProducer(
                          asm_state->objects.file)
                    : asm_state->objects.build_producer;
            return absl::FailedPreconditionError(absl::StrFormat(
                "room 0x%02X state '%s' (via JSON manifest %s) is "
                "build_generated (read-only) in %s (%s) and cannot be edited "
                "with --write; regenerate it with %s",
                room_id, state_name, inputs.manifest_path.string(),
                asm_candidate.asm_path.string(), asm_state->objects.file,
                producer));
          }
        }
      }
    }
    ASSIGN_OR_RETURN(const auto resolved,
                     zelda3::ResolveRoomStateObjects(inputs.manifest, room_id,
                                                     state_name, inputs.root));
    if (resolved.definition.objects.native) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "room 0x%02X state '%s' uses the ROM's native object stream; edit "
          "the ROM directly without --room-state",
          room_id, state_name));
    }
    source_bin_path =
        inputs.root / std::filesystem::path(resolved.definition.objects.file);
    initial_bytes = resolved.object_stream;
    formatter.AddField("room_state", state_name);
    formatter.AddField("manifest", inputs.manifest_path.string());
    formatter.AddField("state_root", inputs.root.string());
    formatter.AddField("room_state_source_kind", inputs.source_kind);
    if (resolved.definition.objects.build_generated) {
      formatter.AddField("build_generated", true);
      formatter.AddField("read_only", true);
      const std::string producer =
          resolved.definition.objects.build_producer.empty()
              ? zelda3::BuildGeneratedRoomStateProducer(
                    resolved.definition.objects.file)
              : resolved.definition.objects.build_producer;
      if (!producer.empty()) {
        formatter.AddField("build_producer", producer);
      }
    }
  } else {
    ASSIGN_OR_RETURN(source_bin_path, resources::ResolveStableArtifactPath(
                                          *parser.GetString("bin")));
    if (project_ != nullptr && !project_->code_folder.empty()) {
      const std::filesystem::path code_root(
          project_->GetAbsolutePath(project_->code_folder));
      RETURN_IF_ERROR(CheckBinAgainstProjectAsm(
          source_bin_path,
          CollectProjectD4AsmCandidates(code_root, "", project_)));
    }
    ASSIGN_OR_RETURN(initial_bytes, ReadPlanBinFile(source_bin_path));
  }

  std::filesystem::path dest_path = source_bin_path;
  const bool has_out = parser.GetString("out").has_value();
  if (has_out) {
    ASSIGN_OR_RETURN(dest_path, resources::ResolveStableArtifactPath(
                                    *parser.GetString("out")));
  }
  if (do_write) {
    if (zelda3::IsBuildGeneratedRoomStatePath(dest_path)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Output object bin %s is build_generated (read-only) and cannot be "
          "written with --write; regenerate it with %s",
          dest_path.string(),
          zelda3::BuildGeneratedRoomStateProducer(dest_path)));
    }
    RETURN_IF_ERROR(resources::RejectArtifactRomAliases(
        has_out ? "--out" : (has_room_state ? "--room-state" : "--bin"),
        dest_path, invocation_context));
  }

  ASSIGN_OR_RETURN(auto bin_catalog,
                   LoadBinExpandedCatalog(parser, rom, project_));
  zelda3::ExpandedEntityCatalog::ScopedActiveCatalog active_catalog(
      bin_catalog ? &*bin_catalog : nullptr);

  DungeonObjectStreamPlanOptions options;
  options.encoded_stream = initial_bytes;
  options.source_rom = (rom != nullptr && rom->is_loaded()) ? rom : nullptr;
  options.manifest = project_ ? &project_->hack_manifest : nullptr;
  options.require_object_stream_sha256 = true;
  options.allow_uncompiled_catalog = true;
  ASSIGN_OR_RETURN(const auto staged,
                   StageDungeonObjectStreamPlan(room_id, plan, options));
  const auto& output_bytes = *staged.encoded_object_stream;
  const std::string output_sha256 = core::ComputeSourceArtifactSha256(
      std::string_view(reinterpret_cast<const char*>(output_bytes.data()),
                       output_bytes.size()));

  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("target_kind", has_room_state ? "room_state_bin" : "bin");
  formatter.AddField("source_bin", source_bin_path.string());
  formatter.AddField("target_bin", dest_path.string());
  formatter.AddField("source_stream_sha256", staged.source_stream_sha256);
  formatter.AddField("output_stream_sha256", output_sha256);
  formatter.AddField("bytes_before", static_cast<int>(initial_bytes.size()));
  formatter.AddField("bytes_after", static_cast<int>(output_bytes.size()));
  formatter.AddField("edit_count", staged.edit_count);
  formatter.AddField("objects_before", staged.objects_before);
  formatter.AddField("objects_after", staged.objects_after);
  AddPitMaskWarnings(staged.pit_mask_warnings, formatter);
  formatter.AddField("bin_file_written", false);
  formatter.AddField("rom_file_written", false);

  if (do_write) {
    // Recheck source bin bytes immediately before writing to detect drift.
    ASSIGN_OR_RETURN(const auto latest_bytes, ReadPlanBinFile(source_bin_path));
    if (latest_bytes != initial_bytes) {
      return absl::FailedPreconditionError(
          "Source object bin changed on disk before commit");
    }
    RETURN_IF_ERROR(WriteBinAtomicVerified(dest_path, output_bytes,
                                           /*expanded_records=*/true));
    formatter.AddField("verified_reload", true);
    formatter.AddField("bin_file_written", true);
  }
  return absl::OkStatus();
}

absl::Status DungeonApplyObjectPlanCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  const bool do_write = parser.HasFlag("write");
  if (do_write) {
    RETURN_IF_ERROR(ValidateDungeonWriteBaseline(*rom, true));
  }
  ASSIGN_OR_RETURN(const int room_id, parser.GetInt("room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  ASSIGN_OR_RETURN(const auto input, resources::ResolveStableArtifactPath(
                                         *parser.GetString("object-plan")));
  ASSIGN_OR_RETURN(const auto plan, LoadDungeonObjectPlanFile(input));
  ASSIGN_OR_RETURN(
      auto manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kObjects));
  const auto* manifest = manifest_context.has_value()
                             ? &manifest_context->manifest
                             : (project_ ? &project_->hack_manifest : nullptr);
  // $F7 plan entries are named against the manifest's catalog overlay when one
  // is available; otherwise the ROM-compiled OOSO table resolves hex ids.
  ASSIGN_OR_RETURN(const auto catalog,
                   LoadObjectPlanCatalog(*rom, parser, manifest));
  zelda3::ExpandedEntityCatalog::ScopedActiveCatalog active_catalog(
      catalog.expanded ? &catalog.expanded->catalog : nullptr);
  if (catalog.companion) {
    formatter.AddField("catalog_compiled_rom_sha256",
                       catalog.companion->output_rom_sha256);
    formatter.AddField("catalog_build_receipt_sha256",
                       catalog.companion->receipt_sha256);
  }
  ASSIGN_OR_RETURN(auto staged,
                   StageDungeonRenderObjectPlan(*rom, room_id, plan, manifest));
  // The preview has already reopened the normal serializer's exact result.
  // Persist that image, rather than planning the edits a second time.
  const auto& candidate = staged.rom->vector();
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("source_stream_sha256", staged.source_stream_sha256);
  formatter.AddField("edit_count", staged.edit_count);
  formatter.AddField("objects_before", staged.objects_before);
  formatter.AddField("objects_after", staged.objects_after);
  AddPitMaskWarnings(staged.pit_mask_warnings, formatter);
  formatter.AddField("rom_file_written", false);
  if (do_write) {
    // Recheck the clean file preimage after planning, immediately before Save.
    RETURN_IF_ERROR(ValidateDungeonWriteBaseline(*rom, true));
  }
  const auto check = [&candidate](const std::vector<uint8_t>& image) {
    return image == candidate
               ? absl::OkStatus()
               : absl::DataLossError(
                     "Saved ROM differs from object-plan preview");
  };
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  if (IsNativeDungeonLayout(*rom)) {
    RETURN_IF_ERROR(CommitNativeDungeonCandidate(rom, rom->vector(), candidate,
                                                 staged.write_ranges, manifest,
                                                 do_write, formatter, check));
  } else {
    formatter.AddField("preflight_status", "passed");
    formatter.BeginArray("write_ranges");
    for (const auto& [begin, end] : staged.write_ranges) {
      formatter.BeginObject();
      formatter.AddHexField("begin", begin, 6);
      formatter.AddHexField("end", end, 6);
      formatter.EndObject();
    }
    formatter.EndArray();
    if (do_write) {
      RETURN_IF_ERROR(MutateAndSaveRomWithBackup(rom, formatter, [&]() {
        for (const auto& [begin, end] : staged.write_ranges) {
          RETURN_IF_ERROR(rom->WriteVector(
              begin, std::vector<uint8_t>(candidate.begin() + begin,
                                          candidate.begin() + end)));
        }
        return check(rom->vector());
      }));
      Rom disk;
      RETURN_IF_ERROR(disk.LoadFromFile(rom->filename()));
      RETURN_IF_ERROR(check(disk.vector()));
      formatter.AddField("verified_reload", true);
    }
  }
  if (do_write) {
    formatter.AddField("rom_file_written", true);
  }
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-pit-platform
// ---------------------------------------------------------------------------

absl::Status DungeonPitPlatformCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return parser.RequireArgs({"x", "y", "width", "height"});
}

absl::Status DungeonPitPlatformCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  using Side = zelda3::PitPlatformSpec::Side;
  zelda3::PitPlatformSpec spec;
  ASSIGN_OR_RETURN(spec.x, parser.GetInt("x"));
  ASSIGN_OR_RETURN(spec.y, parser.GetInt("y"));
  ASSIGN_OR_RETURN(spec.width, parser.GetInt("width"));
  ASSIGN_OR_RETURN(spec.height, parser.GetInt("height"));
  ASSIGN_OR_RETURN(spec.list, GetOptionalInt(parser, "list", 0));
  if (const auto floor_id = parser.GetString("floor-id")) {
    if (!ParseHexString(*floor_id, &spec.floor_id)) {
      return absl::InvalidArgumentError("--floor-id must be hex");
    }
  }
  const auto side_of = [](std::string_view name) -> absl::StatusOr<Side> {
    if (name == "north")
      return Side::kNorth;
    if (name == "south")
      return Side::kSouth;
    if (name == "west")
      return Side::kWest;
    if (name == "east")
      return Side::kEast;
    return absl::InvalidArgumentError(absl::StrFormat(
        "Unknown side '%s' (use north, south, west or east)", name));
  };
  if (const auto open = parser.GetString("open")) {
    for (absl::string_view name :
         absl::StrSplit(*open, ',', absl::SkipEmpty())) {
      ASSIGN_OR_RETURN(const Side side, side_of(std::string(name)));
      spec.open[side] = true;
    }
  }
  if (const auto gaps = parser.GetString("gap")) {
    for (absl::string_view gap :
         absl::StrSplit(*gaps, ',', absl::SkipEmpty())) {
      const std::vector<std::string> parts = absl::StrSplit(gap, ':');
      std::vector<std::string> range;
      if (parts.size() == 2) {
        range = absl::StrSplit(parts[1], '-');
      }
      int begin = 0;
      int end = 0;
      if (range.size() != 2 || !absl::SimpleAtoi(range[0], &begin) ||
          !absl::SimpleAtoi(range[1], &end)) {
        return absl::InvalidArgumentError(
            "--gap entries must be <side>:<begin>-<end>, e.g. south:30-33");
      }
      ASSIGN_OR_RETURN(const Side side, side_of(parts[0]));
      spec.gaps[side].push_back({begin, end});
    }
  }
  ASSIGN_OR_RETURN(const auto objects, zelda3::BuildPitPlatformObjects(spec));
  int floors = 0;
  formatter.BeginArray("edits");
  for (const auto& object : objects) {
    floors += object.id_ == spec.floor_id ? 1 : 0;
    formatter.BeginObject();
    formatter.AddField("op", "append");
    formatter.BeginObject("object");
    formatter.AddField("id", object.id_);
    formatter.AddField("x", object.x());
    formatter.AddField("y", object.y());
    formatter.AddField("size", object.size());
    formatter.AddField("list", object.GetLayerValue());
    formatter.EndObject();
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.AddField("floor_objects", floors);
  formatter.AddField("rim_objects", static_cast<int>(objects.size()) - floors);
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-place-sprite
// ---------------------------------------------------------------------------

absl::Status DungeonCreateRoomHeaderCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  std::optional<int> template_room;
  if (parser.GetString("from-room").has_value()) {
    int from_room = 0;
    ASSIGN_OR_RETURN(from_room, GetRequiredHex(parser, "from-room"));
    RETURN_IF_ERROR(ValidateRoomId(from_room, rom));
    template_room = from_room;
  }
  const bool do_write = parser.HasFlag("write");
  const auto alloc_range = parser.GetString("alloc-range");
  const auto manifest_path = parser.GetString("manifest");
  if (!alloc_range.has_value() && !manifest_path.has_value()) {
    return absl::InvalidArgumentError(
        "dungeon-create-room-header needs --alloc-range or --manifest; it "
        "never scans the whole ROM for free space");
  }

  std::optional<core::HackManifest> manifest;
  if (manifest_path.has_value()) {
    manifest.emplace();
    RETURN_IF_ERROR(manifest->LoadFromFile(*manifest_path));
  }

  std::vector<zelda3::DungeonStreamPcRange> ranges;
  if (alloc_range.has_value()) {
    const std::vector<std::string> parts = absl::StrSplit(*alloc_range, '-');
    int begin_snes = 0;
    int end_snes = 0;
    if (parts.size() != 2 || !ParseHexString(parts[0], &begin_snes) ||
        !ParseHexString(parts[1], &end_snes)) {
      return absl::InvalidArgumentError(
          "--alloc-range must be <snes_begin>-<snes_end>, e.g. "
          "0x22B790-0x22C000");
    }
    // The end is exclusive and may sit on the next bank's boundary.
    const uint32_t begin_pc = SnesToPc(begin_snes);
    const uint32_t end_pc = SnesToPc(end_snes - 1) + 1;
    if (begin_pc >= end_pc ||
        (begin_snes & 0xFF0000) != ((end_snes - 1) & 0xFF0000)) {
      return absl::InvalidArgumentError(
          "--alloc-range must be a non-empty range inside one bank");
    }
    ranges.push_back({begin_pc, end_pc});
  } else {
    for (const auto& region : manifest->editor_managed_regions()) {
      if (region.end <= region.start) {
        continue;
      }
      ranges.push_back({SnesToPc(region.start), SnesToPc(region.end - 1) + 1});
    }
  }

  formatter.BeginObject("Create Room Header");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  if (template_room.has_value()) {
    formatter.AddHexField("from_room", *template_room, 3);
  }
  formatter.BeginArray("alloc_ranges_pc");
  for (const auto& range : ranges) {
    formatter.AddArrayItem(
        absl::StrFormat("0x%06X-0x%06X", range.begin, range.end));
  }
  formatter.EndArray();
  if (manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  const auto refuse = [&formatter](const absl::Status& status) {
    formatter.AddField("status", "refused");
    formatter.AddField("error", std::string(status.message()));
    formatter.EndObject();
    return status;
  };

  const auto plan_or = zelda3::PlanRoomHeaderAllocation(
      std::span<const uint8_t>(rom->vector()), room_id, template_room, ranges);
  if (!plan_or.ok()) {
    return refuse(plan_or.status());
  }
  const zelda3::RoomHeaderAllocationPlan& plan = *plan_or;
  formatter.AddHexField("slot_pc", plan.slot_pc, 6);
  formatter.AddHexField("old_word", plan.old_word, 4);
  formatter.AddHexField("new_word", plan.new_word, 4);
  formatter.AddHexField("header_pc", plan.header_pc, 6);
  formatter.AddHexField("header_snes", plan.header_snes, 6);
  formatter.AddField("existing_headers_checked", plan.existing_header_count);
  formatter.BeginArray("header_bytes");
  for (uint8_t byte : plan.header_bytes) {
    formatter.AddArrayItem(absl::StrFormat("0x%02X", byte));
  }
  formatter.EndArray();
  formatter.BeginArray("write_ranges_pc");
  for (const auto& [begin, end] : plan.WriteRanges()) {
    formatter.AddArrayItem(absl::StrFormat("0x%06X-0x%06X", begin, end));
  }
  formatter.EndArray();

  if (manifest.has_value()) {
    const auto conflicts = manifest->AnalyzePcWriteRanges(plan.WriteRanges());
    if (!conflicts.empty()) {
      formatter.BeginArray("manifest_conflicts");
      for (const auto& conflict : conflicts) {
        formatter.AddArrayItem(
            absl::StrFormat("$%06X %s %s", conflict.address,
                            core::AddressOwnershipToString(conflict.ownership),
                            conflict.module));
      }
      formatter.EndArray();
      return refuse(
          absl::PermissionDeniedError("Write conflict with Hack Manifest"));
    }
  }

  if (!do_write) {
    formatter.AddField("status", "planned");
    formatter.EndObject();
    return absl::OkStatus();
  }

  const absl::Status write_status =
      MutateAndSaveRomWithBackup(rom, formatter, [&]() -> absl::Status {
        // CAS: re-check the null slot and the erased run on the live image,
        // apply on a copy with readback, then write only the two ranges.
        const std::vector<uint8_t> baseline = rom->vector();
        std::vector<uint8_t> image = baseline;
        RETURN_IF_ERROR(zelda3::ApplyRoomHeaderAllocation(image, plan));
        if (IsNativeDungeonLayout(*rom)) {
          // Native special-overworld ROMs only accept exact non-overworld
          // image commits limited to the planned ranges.
          const auto ranges = plan.WriteRanges();
          return rom->CommitNativeNonOverworldImage(baseline, std::move(image),
                                                    ranges);
        }
        RETURN_IF_ERROR(
            rom->WriteVector(static_cast<int>(plan.header_pc),
                             std::vector<uint8_t>(plan.header_bytes.begin(),
                                                  plan.header_bytes.end())));
        return rom->WriteWord(static_cast<int>(plan.slot_pc), plan.new_word);
      });
  if (!write_status.ok()) {
    return refuse(write_status);
  }
  const auto readback = zelda3::ResolveRoomHeaderPc(
      std::span<const uint8_t>(rom->vector()), room_id);
  if (!readback.ok() || *readback != plan.header_pc) {
    return refuse(absl::InternalError("Saved room header did not read back"));
  }
  formatter.AddHexField("readback_header_pc", *readback, 6);
  formatter.AddField("status", "written");
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status DungeonImportRoomObjectsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  std::string source_path;
  ASSIGN_OR_RETURN(source_path, GetRequiredString(parser, "source-rom"));
  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kObjects));
  const zelda3::DungeonStreamLayout* layout =
      manifest_context.has_value() ? &manifest_context->allocator_layout
                                   : nullptr;
  const bool do_write = parser.HasFlag("write");

  Rom source_rom;
  Rom::LoadOptions options;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(source_rom.LoadFromFile(source_path, options));
  ASSIGN_OR_RETURN(const auto source_stream,
                   zelda3::ReadDungeonObjectStream(source_rom, room_id));
  ASSIGN_OR_RETURN(const auto target_stream,
                   zelda3::ReadDungeonObjectStream(*rom, room_id));
  const zelda3::Room source_room =
      zelda3::LoadRoomFromRom(&source_rom, room_id);
  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);

  const auto count_stream = [](const zelda3::Room& r) {
    return static_cast<int>(std::count_if(r.GetTileObjects().begin(),
                                          r.GetTileObjects().end(),
                                          zelda3::UsesRoomObjectStream));
  };

  formatter.BeginObject("Import Room Objects");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddField("source_rom", source_path);
  formatter.AddHexField("source_data_pc_in_source", source_stream.data_pc, 6);
  formatter.AddField("objects_before", count_stream(room));
  formatter.AddField("objects_after", count_stream(source_room));
  formatter.AddField("doors_before", static_cast<int>(room.GetDoors().size()));
  formatter.AddField("doors_after",
                     static_cast<int>(source_room.GetDoors().size()));
  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  formatter.AddField("allocator_capability",
                     layout != nullptr ? "copy_on_write" : "none");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  const auto refuse = [&formatter](const absl::Status& status) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error", std::string(status.message()));
    formatter.EndObject();
    return status;
  };

  // The two header bytes hold floor graphics and layout, which
  // dungeon-set-room-property edits; chest objects pair with chest-table rows
  // in order, which this command does not edit.
  if (!std::equal(source_stream.encoded_stream.begin(),
                  source_stream.encoded_stream.begin() + 2,
                  target_stream.encoded_stream.begin())) {
    return refuse(absl::FailedPreconditionError(
        "Source and target object stream headers (floor/layout) differ"));
  }
  // Chests and big-key locks share the room's event slots in list order.
  struct EventSlotObject {
    int id;
    int x;
    int y;
    int list;
    int order;
    bool operator==(const EventSlotObject&) const = default;
  };
  const auto event_slot_sequence = [](const zelda3::Room& r) {
    std::vector<EventSlotObject> out;
    int order = 0;
    for (int list = 0; list < 3; ++list) {
      for (const auto& object : r.GetTileObjects()) {
        if (zelda3::UsesRoomObjectStream(object) &&
            object.GetLayerValue() == list &&
            (zelda3::IsStatefulChestObjectId(object.id_) ||
             object.id_ == 0xF98)) {
          out.push_back(EventSlotObject{object.id_, object.x(), object.y(),
                                        list, order++});
        }
      }
    }
    return out;
  };
  const auto report_event_slots =
      [&formatter](const char* field,
                   const std::vector<EventSlotObject>& slots) {
        formatter.BeginArray(field);
        for (const auto& slot : slots) {
          formatter.BeginObject();
          formatter.AddHexField("id", slot.id, 3);
          formatter.AddField("kind",
                             slot.id == 0xF98
                                 ? "big_key_lock"
                                 : (slot.id == 0xFB1 ? "big_chest" : "chest"));
          formatter.AddField("tile8_x", slot.x);
          formatter.AddField("tile8_y", slot.y);
          formatter.AddField("list", slot.list);
          formatter.AddField("order", slot.order);
          formatter.EndObject();
        }
        formatter.EndArray();
      };
  const auto source_slots = event_slot_sequence(source_room);
  const auto target_slots = event_slot_sequence(room);
  if (source_slots != target_slots) {
    report_event_slots("source_event_slot_objects", source_slots);
    report_event_slots("target_event_slot_objects", target_slots);
    formatter.AddField(
        "event_slot_guidance",
        "Import refuses when chest/big-key-lock event slots differ. "
        "Intentional new chests or F98 locks need ordinary "
        "dungeon-place-object / chest authoring and room-state review; this "
        "command does not insert or reorder event-slot objects.");
    return refuse(absl::FailedPreconditionError(
        "Source and target chest and big-key lock objects differ in order, "
        "kind or position; chest-table rows pair with room event slots in "
        "list order"));
  }

  std::vector<zelda3::RoomObject> objects;
  for (zelda3::RoomObject object : source_room.GetTileObjects()) {
    if (zelda3::UsesRoomObjectStream(object)) {
      object.SetRom(rom);
      objects.push_back(object);
    }
  }
  for (const auto& object : room.GetTileObjects()) {
    if (!zelda3::UsesRoomObjectStream(object)) {
      objects.push_back(object);
    }
  }
  room.GetTileObjects() = std::move(objects);
  room.GetDoors() = source_room.GetDoors();
  room.set_door_marker(source_room.door_marker());
  room.MarkObjectStreamDirty();

  std::vector<uint8_t> planned_stream(source_stream.encoded_stream.begin(),
                                      source_stream.encoded_stream.begin() + 2);
  const auto encoded = room.EncodeObjects();
  planned_stream.insert(planned_stream.end(), encoded.begin(), encoded.end());
  formatter.AddField("stream_matches_source",
                     planned_stream == source_stream.encoded_stream);

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  if (IsNativeDungeonLayout(*rom)) {
    const auto status = SaveNativeRoomObjects(
        rom, room_id, room,
        manifest_context.has_value() ? &*manifest_context : nullptr, do_write,
        formatter);
    formatter.EndObject();
    return status;
  }

  if (manifest_context.has_value()) {
    if (const auto status = ValidateObjectSaveManifestConflicts(
            *rom, room_id, room, *manifest_context);
        !status.ok()) {
      return refuse(status);
    }
  }
  const auto ranges = room.GetObjectSaveWriteRanges(layout);
  if (!ranges.ok()) {
    return refuse(ranges.status());
  }
  formatter.AddField("preflight_status", "passed");
  if (do_write) {
    if (const auto status = MutateAndSaveRomWithBackup(
            rom, formatter,
            [&]() -> absl::Status {
              RETURN_IF_ERROR(room.SaveObjects(layout));
              return CheckReopenedRoomObjects(rom->vector(), room_id, room);
            });
        !status.ok()) {
      formatter.EndObject();
      return status;
    }
    formatter.AddField("verified_reload", true);
  }
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-get-palette
// ---------------------------------------------------------------------------

absl::Status DungeonSetCollisionTileCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  auto room_id_str_or = GetRequiredString(parser, "room");
  if (!room_id_str_or.ok()) {
    return room_id_str_or.status();
  }
  auto tiles_str_or = GetRequiredString(parser, "tiles");
  if (!tiles_str_or.ok()) {
    return tiles_str_or.status();
  }
  const std::string room_id_str = room_id_str_or.value();
  const std::string tiles_str = tiles_str_or.value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID. Must be hex.");
  }
  auto room_status = ValidateRoomId(room_id, rom);
  if (!room_status.ok()) {
    return room_status;
  }

  bool do_write = parser.HasFlag("write");

  // Parse tile specifications: "x,y,tile;x,y,tile;..."
  struct TileSpec {
    int x, y, tile;
  };
  std::vector<TileSpec> specs;

  for (absl::string_view entry :
       absl::StrSplit(tiles_str, ';', absl::SkipEmpty())) {
    std::vector<std::string> parts =
        absl::StrSplit(entry, ',', absl::SkipEmpty());
    if (parts.size() != 3) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Invalid tile spec '%s'. Expected x,y,tile (e.g. 10,5,0xB7)", entry));
    }
    TileSpec spec;

    // x and y are decimal tile coords
    if (!absl::SimpleAtoi(parts[0], &spec.x)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid X coord '%s'", parts[0]));
    }
    if (!absl::SimpleAtoi(parts[1], &spec.y)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid Y coord '%s'", parts[1]));
    }
    if (!ParseHexString(parts[2], &spec.tile)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid tile value '%s'. Must be hex.", parts[2]));
    }

    // Validate ranges
    if (spec.x < 0 || spec.x > 63 || spec.y < 0 || spec.y > 63) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Tile coords (%d,%d) out of range (0-63)", spec.x, spec.y));
    }
    if (spec.tile < 0 || spec.tile > 0xFF) {
      return absl::InvalidArgumentError("Tile value must be 0x00-0xFF");
    }

    specs.push_back(spec);
  }

  if (specs.empty()) {
    return absl::InvalidArgumentError("No tile specs provided");
  }

  // Load room with custom collision data
  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);

  formatter.BeginObject("Set Collision Tiles");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddField("had_custom_collision", room.has_custom_collision());
  formatter.AddField("tile_count", static_cast<int>(specs.size()));
  formatter.AddField("mode", do_write ? "write" : "dry-run");

  // Every tuple sets an explicit override; 00 is floor, not removal.
  formatter.BeginArray("changes");
  for (const auto& spec : specs) {
    uint8_t old_value = room.GetCollisionTile(spec.x, spec.y);
    const bool old_override_present = room.HasCollisionOverride(spec.x, spec.y);
    room.SetCollisionTile(spec.x, spec.y, static_cast<uint8_t>(spec.tile));

    formatter.BeginObject();
    formatter.AddField("x", spec.x);
    formatter.AddField("y", spec.y);
    formatter.AddHexField("old_tile", old_value, 2);
    formatter.AddHexField("new_tile", spec.tile, 2);
    formatter.AddField("old_override_present", old_override_present);
    formatter.AddField("new_override_present",
                       room.HasCollisionOverride(spec.x, spec.y));
    formatter.EndObject();
  }
  formatter.EndArray();

  if (do_write) {
    auto save_status =
        MutateAndSaveRomWithBackup(rom, formatter, [&rom, &room]() mutable {
          // Flush collision changes to ROM.
          std::array<zelda3::Room, 1> rooms_arr = {std::move(room)};
          return zelda3::SaveAllCollision(rom, absl::MakeSpan(rooms_arr));
        });
    if (!save_status.ok()) {
      formatter.EndObject();
      return save_status;
    }
  }

  formatter.EndObject();
  return absl::OkStatus();
}

// ============================================================================
// dungeon-move-torch
// ============================================================================

absl::Status DungeonMoveTorchCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(
      parser.RequireArgs({"room", "from-x", "from-y", "to-x", "to-y"}));
  for (const char* name : {"from-x", "from-y", "to-x", "to-y"}) {
    ASSIGN_OR_RETURN(const int coord, GetRequiredInt(parser, name));
    if (coord < 0 || coord > 62) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s must be in range 0..62 (got %d)", name, coord));
    }
  }
  if (parser.GetString("layer").has_value()) {
    ASSIGN_OR_RETURN(const int layer, GetRequiredInt(parser, "layer"));
    if (layer != 0 && layer != 1) {
      return absl::InvalidArgumentError("--layer must be 0 or 1");
    }
  }
  return absl::OkStatus();
}

absl::Status DungeonMoveTorchCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const std::string room_str,
                   GetRequiredString(parser, "room"));
  int room_id = 0;
  if (!ParseHexString(room_str, &room_id)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid room ID: %s", room_str));
  }
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  ASSIGN_OR_RETURN(const int from_x, GetRequiredInt(parser, "from-x"));
  ASSIGN_OR_RETURN(const int from_y, GetRequiredInt(parser, "from-y"));
  ASSIGN_OR_RETURN(const int to_x, GetRequiredInt(parser, "to-x"));
  ASSIGN_OR_RETURN(const int to_y, GetRequiredInt(parser, "to-y"));
  const bool filter_layer = parser.GetString("layer").has_value();
  const int expected_layer =
      filter_layer ? GetRequiredInt(parser, "layer").value_or(0) : -1;
  const bool do_write = parser.HasFlag("write");

  RETURN_IF_ERROR(zelda3::ValidateDungeonTorchTable(*rom, room_id));

  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  room.LoadTorches();

  auto& objects = room.GetTileObjects();
  int match_index = -1;
  for (int i = 0; i < static_cast<int>(objects.size()); ++i) {
    const auto& obj = objects[i];
    if ((obj.options() & zelda3::ObjectOption::Torch) ==
        zelda3::ObjectOption::Nothing) {
      continue;
    }
    const int obj_layer = static_cast<int>(obj.GetLayerValue()) & 0x01;
    if (obj.x() == to_x && obj.y() == to_y &&
        (!filter_layer || obj_layer == expected_layer) &&
        !(from_x == to_x && from_y == to_y)) {
      return absl::AlreadyExistsError(absl::StrFormat(
          "Room 0x%02X already has a lightable torch at (%d,%d)", room_id, to_x,
          to_y));
    }
    if (obj.x() == from_x && obj.y() == from_y &&
        (!filter_layer || obj_layer == expected_layer)) {
      if (match_index != -1) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Multiple torches matched (%d,%d) in room 0x%02X; pass --layer",
            from_x, from_y, room_id));
      }
      match_index = i;
    }
  }
  if (match_index < 0) {
    return absl::NotFoundError(
        absl::StrFormat("No lightable torch found at (%d,%d) in room 0x%02X",
                        from_x, from_y, room_id));
  }

  auto& torch_obj = objects[match_index];
  const int torch_layer = static_cast<int>(torch_obj.GetLayerValue()) & 0x01;
  const bool torch_lit = torch_obj.id_ == 0x0151;
  const uint8_t torch_reserved = torch_obj.torch_reserved_bit();

  torch_obj.set_x(static_cast<uint8_t>(to_x));
  torch_obj.set_y(static_cast<uint8_t>(to_y));
  room.MarkTorchesDirty();

  const int room_count = zelda3::ResolveRoomCount(rom);
  auto lookup = [&](int id) -> const zelda3::Room* {
    return id == room_id ? &room : nullptr;
  };
  ASSIGN_OR_RETURN(const auto write_ranges,
                   zelda3::GetTorchSaveWriteRanges(rom, room_count, lookup));

  formatter.BeginObject("Move Torch");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddField("from_x", from_x);
  formatter.AddField("from_y", from_y);
  formatter.AddField("to_x", to_x);
  formatter.AddField("to_y", to_y);
  formatter.AddField("draw_layer", torch_layer);
  formatter.AddField("lit", torch_lit);
  formatter.AddField("reserved_bit", static_cast<int>(torch_reserved));
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.BeginArray("write_ranges");
  for (const auto& [begin, end] : write_ranges) {
    formatter.BeginObject();
    formatter.AddHexField("begin", begin, 6);
    formatter.AddHexField("end", end, 6);
    formatter.EndObject();
  }
  formatter.EndArray();

  if (do_write) {
    auto save_status = MutateAndSaveRomWithBackup(rom, formatter, [&]() {
      return zelda3::SaveAllTorches(rom, room_count, lookup);
    });
    if (!save_status.ok()) {
      formatter.EndObject();
      return save_status;
    }
    Rom verify_rom;
    RETURN_IF_ERROR(verify_rom.LoadFromFile(rom->filename()));
    zelda3::Room verify_room = zelda3::LoadRoomFromRom(&verify_rom, room_id);
    verify_room.LoadTorches();
    bool verified = false;
    for (const auto& obj : verify_room.GetTileObjects()) {
      if ((obj.options() & zelda3::ObjectOption::Torch) !=
              zelda3::ObjectOption::Nothing &&
          obj.x() == to_x && obj.y() == to_y &&
          (static_cast<int>(obj.GetLayerValue()) & 0x01) == torch_layer) {
        verified = true;
        break;
      }
    }
    formatter.AddField("verified_reload", verified);
    if (!verified) {
      formatter.EndObject();
      return absl::InternalError(
          "Disk readback failed to verify moved torch coordinates");
    }
  }

  formatter.EndObject();
  return absl::OkStatus();
}

// ============================================================================
// dungeon-place-torch
// ============================================================================

absl::Status DungeonPlaceTorchCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"room", "x", "y"}));
  for (const char* name : {"x", "y"}) {
    ASSIGN_OR_RETURN(const int coord, GetRequiredInt(parser, name));
    if (coord < 0 || coord > 62) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s must be in range 0..62 (got %d)", name, coord));
    }
  }
  if (parser.GetString("layer").has_value()) {
    ASSIGN_OR_RETURN(const int layer, GetRequiredInt(parser, "layer"));
    if (layer != 0 && layer != 1) {
      return absl::InvalidArgumentError("--layer must be 0 or 1");
    }
  }
  return absl::OkStatus();
}

absl::Status DungeonPlaceTorchCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  // $0520/$0540 hold 16 words. Pots, pegs, rocks and blocks fill them first,
  // then torches; RoomTag_TorchPuzzleDoor ($01:C629) reads only those 16.
  constexpr int kRoomObjectSlots = 16;

  ASSIGN_OR_RETURN(const std::string room_str,
                   GetRequiredString(parser, "room"));
  int room_id = 0;
  if (!ParseHexString(room_str, &room_id)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid room ID: %s", room_str));
  }
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  ASSIGN_OR_RETURN(const int x, GetRequiredInt(parser, "x"));
  ASSIGN_OR_RETURN(const int y, GetRequiredInt(parser, "y"));
  int layer = 0;
  if (parser.GetString("layer").has_value()) {
    ASSIGN_OR_RETURN(layer, GetRequiredInt(parser, "layer"));
  }
  const bool lit = parser.HasFlag("lit");
  const bool do_write = parser.HasFlag("write");

  RETURN_IF_ERROR(zelda3::ValidateDungeonTorchTable(*rom, room_id));

  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  room.LoadTorches();

  const auto is_torch = [](const zelda3::RoomObject& obj) {
    return (obj.options() & zelda3::ObjectOption::Torch) !=
           zelda3::ObjectOption::Nothing;
  };
  int torch_count = 0;
  for (const auto& obj : room.GetTileObjects()) {
    if (!is_torch(obj)) {
      continue;
    }
    ++torch_count;
    if (obj.x() == x && obj.y() == y) {
      return absl::AlreadyExistsError(absl::StrFormat(
          "Room 0x%02X already has a lightable torch at (%d,%d)", room_id, x,
          y));
    }
  }
  const int other_slots = static_cast<int>(
      zelda3::ResolveVanillaManipulables(
          *rom, zelda3::MakeRoomCollisionInput(room, zelda3::RoomTilemaps{}))
          .size());
  const int slots_used = other_slots + torch_count + 1;
  if (slots_used > kRoomObjectSlots) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Room 0x%02X would use %d of %d object slots (%d torches, %d pots, "
        "pegs, rocks or blocks)",
        room_id, slots_used, kRoomObjectSlots, torch_count + 1, other_slots));
  }

  zelda3::RoomObject torch(0x150, static_cast<uint8_t>(x),
                           static_cast<uint8_t>(y), 0,
                           static_cast<uint8_t>(layer));
  torch.SetRom(rom);
  torch.set_options(zelda3::ObjectOption::Torch);
  torch.set_torch_reserved_bit(0);
  torch.lit_ = lit;
  room.GetTileObjects().push_back(torch);
  room.MarkTorchesDirty();

  const int room_count = zelda3::ResolveRoomCount(rom);
  auto lookup = [&](int id) -> const zelda3::Room* {
    return id == room_id ? &room : nullptr;
  };
  ASSIGN_OR_RETURN(const auto write_ranges,
                   zelda3::GetTorchSaveWriteRanges(rom, room_count, lookup));

  formatter.BeginObject("Place Torch");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddField("x", x);
  formatter.AddField("y", y);
  formatter.AddField("draw_layer", layer);
  formatter.AddField("lit", lit);
  formatter.AddField("room_torch_count", torch_count + 1);
  formatter.AddField("object_slots_used", slots_used);
  formatter.AddField("object_slots_max", kRoomObjectSlots);
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.BeginArray("write_ranges");
  for (const auto& [begin, end] : write_ranges) {
    formatter.BeginObject();
    formatter.AddHexField("begin", begin, 6);
    formatter.AddHexField("end", end, 6);
    formatter.EndObject();
  }
  formatter.EndArray();

  if (do_write) {
    auto save_status = MutateAndSaveRomWithBackup(rom, formatter, [&]() {
      return zelda3::SaveAllTorches(rom, room_count, lookup);
    });
    if (!save_status.ok()) {
      formatter.EndObject();
      return save_status;
    }
    Rom verify_rom;
    RETURN_IF_ERROR(verify_rom.LoadFromFile(rom->filename()));
    zelda3::Room verify_room = zelda3::LoadRoomFromRom(&verify_rom, room_id);
    verify_room.LoadTorches();
    int reloaded = 0;
    bool found = false;
    for (const auto& obj : verify_room.GetTileObjects()) {
      if (!is_torch(obj)) {
        continue;
      }
      ++reloaded;
      found |= obj.x() == x && obj.y() == y && obj.lit_ == lit &&
               (static_cast<int>(obj.GetLayerValue()) & 0x01) == layer;
    }
    const bool verified = found && reloaded == torch_count + 1;
    formatter.AddField("verified_reload", verified);
    if (!verified) {
      formatter.EndObject();
      return absl::InternalError(
          "Disk readback failed to verify the placed torch");
    }
  }

  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
