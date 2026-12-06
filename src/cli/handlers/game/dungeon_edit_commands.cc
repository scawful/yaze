#include "cli/handlers/game/dungeon_edit_commands.h"

#include "zelda3/dungeon/room_pattern.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "app/gfx/types/snes_palette.h"
#include "cli/handlers/game/dungeon_expanded_commands.h"
#include "cli/handlers/game/dungeon_render_object_plan.h"
#include "cli/util/hex_util.h"
#include "core/dungeon_stream_layout_adapter.h"
#include "core/hack_manifest.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "rom/write_fence.h"
#include "util/macro.h"
#include "zelda3/dungeon/chest_edit.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/object_draw_code.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/pot_item_position.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_header_allocator.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/dungeon/track_collision_generator.h"
#include "zelda3/game_data.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"

namespace yaze {
namespace cli {
namespace handlers {

using util::ParseHexString;

namespace {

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

absl::Status ValidateRoomId(int room_id, const Rom* rom = nullptr) {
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

absl::Status ValidateSpriteCoord(int value, char axis) {
  if (value < 0 || value > 31) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%c must be 0-31 (5-bit tile coord)", axis));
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

template <typename Mutation>
absl::Status MutateAndSaveRomWithBackup(Rom* rom,
                                        resources::OutputFormatter& formatter,
                                        Mutation&& mutation) {
  ScopedRomTransaction transaction(*rom);

  auto write_status = std::forward<Mutation>(mutation)();
  if (!write_status.ok()) {
    formatter.AddField("write_error", std::string(write_status.message()));
    return write_status;
  }
  formatter.AddField("write_status", "success");

  RETURN_IF_ERROR(SaveRomWithBackup(rom, formatter));
  transaction.Commit();
  return absl::OkStatus();
}

struct StreamSaveManifestContext {
  core::HackManifest manifest;
  zelda3::DungeonStreamLayout allocator_layout;
  // A standalone --manifest is a safety capability, not permission to ignore
  // ownership. Unlike a project, the CLI has no separate policy setting, so
  // protected writes are always blocked.
  project::RomWritePolicy write_policy = project::RomWritePolicy::kBlock;
};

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

struct SpriteSavePreview {
  uint32_t source_data_pc = 0;
  uint32_t planned_data_pc = 0;
  std::vector<std::pair<uint32_t, uint32_t>> write_ranges;
};

absl::Status ValidateSpriteEncoding(int id, int x, int y, int subtype,
                                    int layer) {
  // The low subtype bits select the engine's overlord record format. Only
  // IDs 01-1A represent overlords; a cart with track/subtype 7 is not a cart.
  if ((subtype & 0x07) == 0x07 && (id == 0 || id > 0x1A)) {
    return absl::InvalidArgumentError(
        "Subtype low bits 7 encode an overlord; only IDs 0x01-0x1A are valid");
  }
  if ((y | ((subtype & 0x18) << 2) | (layer << 7)) == 0xFF) {
    return absl::InvalidArgumentError(
        "Sprite encoding is the end of the sprite list (0xFF)");
  }
  if (id == 0xE4 && x == 0 && (y == 29 || y == 30) && subtype == 24 &&
      layer == 1) {
    return absl::InvalidArgumentError(
        "This E4 position/subtype/layer encodes a hidden key marker; use "
        "the owning sprite's Key drop property");
  }
  return absl::OkStatus();
}

bool SameSprites(const std::vector<zelda3::Sprite>& actual,
                 const std::vector<zelda3::Sprite>& expected) {
  return std::equal(actual.begin(), actual.end(), expected.begin(),
                    expected.end(), [](const auto& a, const auto& b) {
                      return a.id() == b.id() && a.x() == b.x() &&
                             a.y() == b.y() && a.subtype() == b.subtype() &&
                             a.layer() == b.layer() &&
                             a.key_drop() == b.key_drop();
                    });
}

absl::StatusOr<SpriteSavePreview> PreflightSpriteSave(
    const Rom& source_rom, int room_id, const zelda3::Room& pending_room,
    const StreamSaveManifestContext* manifest_context) {
  const auto* layout = manifest_context != nullptr
                           ? &manifest_context->allocator_layout
                           : nullptr;
  SpriteSavePreview preview;
  ASSIGN_OR_RETURN(const auto source,
                   zelda3::ReadDungeonSpriteStream(source_rom, room_id));
  preview.source_data_pc = source.data_pc;
  ASSIGN_OR_RETURN(preview.write_ranges,
                   pending_room.GetSpriteSaveWriteRanges(layout));
  // Check exactly the selected plan's payload and pointer writes, rather than
  // assuming that any apparently empty bytes belong to the allocator.
  if (manifest_context != nullptr &&
      !manifest_context->manifest.AnalyzePcWriteRanges(preview.write_ranges)
           .empty()) {
    return absl::PermissionDeniedError("Write conflict with Hack Manifest");
  }

  Rom scratch_rom;
  Rom::LoadOptions options;
  options.strip_header = false;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(scratch_rom.LoadFromData(source_rom.vector(), options));
  zelda3::Room scratch_room =
      zelda3::LoadRoomHeaderFromRom(&scratch_rom, room_id);
  scratch_room.GetSprites() = pending_room.GetSprites();
  scratch_room.MarkSpritesDirty();
  RETURN_IF_ERROR(scratch_room.SaveSprites(layout));
  ASSIGN_OR_RETURN(const auto saved,
                   zelda3::ReadDungeonSpriteStream(scratch_rom, room_id));
  preview.planned_data_pc = saved.data_pc;

  // A syntactically valid stream can still fold a marker into another sprite.
  // Reload through the editor's decoder before declaring placement saveable.
  scratch_room.LoadSprites();
  if (!SameSprites(scratch_room.GetSprites(), pending_room.GetSprites())) {
    return absl::FailedPreconditionError(
        "Sprite placement does not survive save/reopen");
  }
  return preview;
}

// admission_source carries the caller's explicit Lyra page-Tile16 admission
// onto the scratch copy; the scratch ROM never saves to disk.
absl::StatusOr<std::unique_ptr<Rom>> LoadScratchRom(
    const std::vector<uint8_t>& image, const Rom* admission_source = nullptr) {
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

absl::StatusOr<std::vector<zelda3::Sprite>> ReopenRoomSprites(
    const std::vector<uint8_t>& image, int room_id) {
  ASSIGN_OR_RETURN(auto scratch_rom, LoadScratchRom(image));
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(scratch_rom.get(), room_id);
  room.LoadSprites();
  return room.GetSprites();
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
  if (!source.ok())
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
  formatter.AddHexField("source_data_pc", source->data_pc, 6);
  formatter.AddHexField("planned_data_pc", planned->data_pc, 6);
  formatter.AddField("planned_stream_bytes",
                     static_cast<int>(planned->encoded_stream.size()));
  formatter.AddField("storage_strategy", planned->data_pc == source->data_pc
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
  uint32_t object_pointer_table_snes = 0;
  ASSIGN_OR_RETURN(object_pointer_table_snes,
                   source_rom.ReadLong(zelda3::kRoomObjectPointer));
  const uint32_t object_pointer_table_pc = SnesToPc(object_pointer_table_snes);
  const uint64_t current_pointer_slot =
      static_cast<uint64_t>(object_pointer_table_pc) +
      static_cast<uint64_t>(room_id) * 3u;
  if (current_pointer_slot + 3u > source_rom.size()) {
    return absl::OutOfRangeError(
        "Selected object pointer slot is outside the ROM");
  }

  uint32_t current_stream_snes = 0;
  ASSIGN_OR_RETURN(current_stream_snes,
                   source_rom.ReadLong(static_cast<int>(current_pointer_slot)));
  const uint32_t current_stream_pc = SnesToPc(current_stream_snes);
  const uint64_t current_stream_end = static_cast<uint64_t>(current_stream_pc) +
                                      pending_room.EncodeObjects().size() + 2u;
  if (current_stream_end > std::numeric_limits<uint32_t>::max()) {
    return absl::OutOfRangeError("Selected object write range overflows");
  }
  ranges.emplace_back(current_stream_pc,
                      static_cast<uint32_t>(current_stream_end));

  const uint64_t door_pointer_slot =
      static_cast<uint64_t>(zelda3::kDoorPointers) +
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
      static_cast<uint64_t>(context.allocator_layout.pointer_table_pc) +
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

absl::Status SavePlacedObject(
    Rom* rom, int room_id, zelda3::Room& room,
    const StreamSaveManifestContext* manifest_context) {
  const auto* layout = manifest_context != nullptr
                           ? &manifest_context->allocator_layout
                           : nullptr;
  if (!room.chests_dirty()) {
    return room.SaveObjects(layout);
  }

  const auto lookup = [&](int id) -> const zelda3::Room* {
    return id == room_id ? &room : nullptr;
  };
  const int room_count = zelda3::ResolveRoomCount(rom);
  ASSIGN_OR_RETURN(auto plan,
                   zelda3::BuildChestSavePlan(rom, room_count, lookup));
  ASSIGN_OR_RETURN(auto object_ranges, room.GetObjectSaveWriteRanges(layout));
  auto chest_ranges = plan.write_ranges();
  // Preserve unused chest capacity as well as the current changed records.
  chest_ranges.emplace_back(
      plan.data_pc, static_cast<uint32_t>(plan.data_pc +
                                          plan.original_capacity_bytes.size()));
  for (const auto& object_range : object_ranges) {
    for (const auto& chest_range : chest_ranges) {
      if (object_range.first < chest_range.second &&
          chest_range.first < object_range.second) {
        return absl::FailedPreconditionError(
            "Object and chest save ranges overlap");
      }
    }
  }
  if (manifest_context != nullptr &&
      !manifest_context->manifest.AnalyzePcWriteRanges(plan.protection_ranges())
           .empty()) {
    return absl::PermissionDeniedError("Write conflict with Hack Manifest");
  }

  // Reject overlap even when an object write would preserve the old table
  // bytes. The chest planner also verifies the preimage before applying.
  RETURN_IF_ERROR(room.SaveObjects(layout));
  return zelda3::ApplyChestSavePlan(rom, plan, lookup);
}

// Drops every object and door a room read from its stream.
void ClearRoomObjectStream(zelda3::Room& room) {
  room.ClearTileObjects();
  while (!room.GetDoors().empty()) {
    room.RemoveDoor(room.GetDoors().size() - 1);
  }
}

absl::Status PreflightObjectSave(
    const Rom& source_rom, int room_id, const zelda3::RoomObject& object,
    const zelda3::Room& pending_room,
    const StreamSaveManifestContext* manifest_context,
    bool start_empty = false) {
  if (manifest_context != nullptr) {
    RETURN_IF_ERROR(ValidateObjectSaveManifestConflicts(
        source_rom, room_id, pending_room, *manifest_context));
  }

  // Exercise the exact Room::SaveObjects path against an isolated snapshot so
  // dry-run capacity and allocator outcomes match --write without mutating the
  // caller's ROM.
  Rom scratch_rom;
  Rom::LoadOptions options;
  options.strip_header = false;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(scratch_rom.LoadFromData(source_rom.vector(), options));

  zelda3::Room scratch_room = zelda3::LoadRoomFromRom(&scratch_rom, room_id);
  if (start_empty) {
    ClearRoomObjectStream(scratch_room);
  }
  RETURN_IF_ERROR(scratch_room.AddObject(object));
  if (pending_room.chests_dirty()) {
    scratch_room.GetChests() = pending_room.GetChests();
    scratch_room.MarkChestsDirty();
  }
  return SavePlacedObject(&scratch_rom, room_id, scratch_room,
                          manifest_context);
}

absl::Status PreflightObjectRemoval(
    const Rom& source_rom, int room_id, int object_vector_index,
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
  RETURN_IF_ERROR(scratch_room.RemoveObject(object_vector_index));
  return scratch_room.SaveObjects(manifest_context != nullptr
                                      ? &manifest_context->allocator_layout
                                      : nullptr);
}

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

constexpr int kDungeonPaletteColorCount = 90;
constexpr int kDungeonPaletteCount = gfx::DungeonsMainPalettesMax;
constexpr uint32_t kDungeonPaletteDataStart = gfx::kDungeonMainPalettes;
constexpr uint32_t kSnesDestinationCodePc = 0x7FD9;
constexpr uint32_t kDungeonPaletteDataEnd =
    kDungeonPaletteDataStart +
    kDungeonPaletteCount * zelda3::kDungeonPaletteBytes;

bool IsValidRomRange(const Rom& rom, uint64_t start, uint64_t length) {
  return start <= rom.size() && length <= rom.size() - start;
}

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

}  // namespace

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

namespace {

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

absl::Status ValidateDungeonWriteBaseline(const Rom& rom,
                                          bool strip_header = false) {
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
  // The runtime object and door pointer tables are contiguous through 0x13F.
  // OOSR v2 rooms 0x140..0x14F use split tables this path does not edit.
  const int room_count = zelda3::ResolveContiguousRoomCount(rom->vector());
  if (manifest_context.allocator_layout.pointer_encoding !=
      zelda3::DungeonPointerEncoding::kLong24) {
    return absl::FailedPreconditionError(
        "Dungeon object manifest pointer encoding must be long24");
  }
  if (room_id >= room_count) {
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
  if (static_cast<uint32_t>(room_id) >= declared) {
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
  if (static_cast<size_t>(room_id) >= inventory.streams.size()) {
    return absl::FailedPreconditionError(
        "Selected room is absent from the object stream inventory");
  }
  for (const auto& issue : inventory.issues) {
    if (issue.room_id == static_cast<uint32_t>(room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected object stream is invalid: %s", issue.message));
    }
  }

  const auto& stream = inventory.streams[room_id];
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
  for (int other_room_id = 0; other_room_id < room_count; ++other_room_id) {
    if (other_room_id == room_id) {
      continue;
    }
    const uint32_t other_door_pointer_slot =
        zelda3::kDoorPointers + static_cast<uint32_t>(other_room_id) * 3u;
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
      static_cast<uint64_t>(runtime_pointer_table_pc) +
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
      static_cast<uint64_t>(zelda3::kDoorPointers) +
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

struct PotItemManifestContext {
  core::HackManifest manifest;
  zelda3::DungeonStreamLayout layout;
};

absl::StatusOr<PotItemManifestContext> LoadPotItemManifestContext(
    const resources::ArgumentParser& parser) {
  std::string manifest_path;
  ASSIGN_OR_RETURN(manifest_path, GetRequiredString(parser, "manifest"));

  PotItemManifestContext context;
  RETURN_IF_ERROR(context.manifest.LoadFromFile(manifest_path));
  const core::DungeonStreamLayout* manifest_layout =
      context.manifest.GetDungeonStreamLayout(
          core::DungeonStreamType::kPotItems);
  if (manifest_layout == nullptr) {
    return absl::FailedPreconditionError(
        "Manifest does not define dungeon_stream_regions.pot_items");
  }
  ASSIGN_OR_RETURN(context.layout,
                   core::ToDungeonStreamAllocatorLayout(
                       core::DungeonStreamType::kPotItems, *manifest_layout));
  return context;
}

struct PotItemEntryView {
  int index = -1;
  zelda3::PotItem item;
  uint32_t entry_pc = 0;
  uint32_t item_pc = 0;
};

struct PotItemStreamView {
  uint32_t pointer_slot_pc = 0;
  uint32_t stream_pc = 0;
  uint32_t stream_end_pc = 0;
  std::vector<PotItemEntryView> entries;
};

absl::StatusOr<PotItemStreamView> ResolveRuntimePotItemStream(Rom* rom,
                                                              int room_id) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }

  const int room_count = zelda3::ResolveRoomCount(rom->vector());
  const uint64_t pointer_table_end =
      static_cast<uint64_t>(zelda3::kRoomItemsPointers) +
      static_cast<uint64_t>(room_count) * 2u;
  if (pointer_table_end > rom->size()) {
    return absl::OutOfRangeError(
        "Complete pot-item pointer table is outside ROM");
  }
  const uint32_t pointer_slot_pc =
      zelda3::kRoomItemsPointers + static_cast<uint32_t>(room_id) * 2u;
  uint16_t pointer_word = 0;
  ASSIGN_OR_RETURN(pointer_word,
                   rom->ReadWord(static_cast<int>(pointer_slot_pc)));
  // RevealPotItem supplies the data bank from its operand at PC 0xE6C8.
  const uint8_t data_bank = zelda3::ResolveRoomItemsDataBank(rom->vector());
  const uint32_t pointer_snes =
      (static_cast<uint32_t>(data_bank) << 16) | pointer_word;
  if (!zelda3::IsRoomItemsDataBankReadable(data_bank) ||
      !IsLoRomDataPointer(pointer_snes)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Selected pot-item pointer 0x%04X is not a valid LoROM pointer in "
        "pot-item data bank 0x%02X (RevealPotItem operand at PC 0x%06X)",
        pointer_word, data_bank, zelda3::kRoomItemsBankOperand));
  }
  const uint32_t stream_pc = SnesToPc(pointer_snes);
  const uint64_t bank_end =
      (static_cast<uint64_t>(stream_pc) / 0x8000u + 1u) * 0x8000u;
  const uint32_t parse_end =
      static_cast<uint32_t>(std::min<uint64_t>(rom->size(), bank_end));
  if (stream_pc >= parse_end) {
    return absl::OutOfRangeError("Selected pot-item stream is outside ROM");
  }

  PotItemStreamView view;
  view.pointer_slot_pc = pointer_slot_pc;
  view.stream_pc = stream_pc;

  uint32_t cursor = stream_pc;
  while (true) {
    if (static_cast<uint64_t>(cursor) + 2u > parse_end) {
      return absl::DataLossError("Pot-item stream has no 0xFFFF terminator");
    }
    uint16_t position = 0;
    ASSIGN_OR_RETURN(position, rom->ReadWord(static_cast<int>(cursor)));
    if (position == 0xFFFFu) {
      view.stream_end_pc = cursor + 2u;
      break;
    }
    if (static_cast<uint64_t>(cursor) + 3u > parse_end) {
      return absl::DataLossError("Pot-item stream has a truncated record");
    }
    uint8_t item = 0;
    ASSIGN_OR_RETURN(item, rom->ReadByte(static_cast<int>(cursor + 2u)));
    view.entries.push_back({.index = static_cast<int>(view.entries.size()),
                            .item = {.position = position, .item = item},
                            .entry_pc = cursor,
                            .item_pc = cursor + 2u});
    cursor += 3u;
  }

  zelda3::Room room(room_id, rom);
  room.LoadPotItems();
  if (!room.ArePotItemsLoaded() ||
      room.GetPotItems().size() != view.entries.size()) {
    return absl::DataLossError(
        "Pot-item room model count does not match the raw stream");
  }
  for (size_t index = 0; index < view.entries.size(); ++index) {
    const zelda3::PotItem& model = room.GetPotItems()[index];
    if (model.position != view.entries[index].item.position ||
        model.item != view.entries[index].item.item) {
      return absl::DataLossError(
          "Pot-item room model does not match the raw stream");
    }
  }
  return view;
}

// Only slots 0-15 get a liftable attribute (0x70-0x7F); later ones reach 0x80+.
constexpr int kLiftableAttributeSlots = 16;

const char* ManipulableKind(uint16_t type) {
  switch (type & 0xF0F0) {
    case 0x0000:
      return "pushable_block";
    case 0x1010:
      return "pot";
    case 0x2020:
      return "big_gray_rock";
    case 0x3030:
      return "bombable_floor";
    case 0x4040:
      return "hammer_peg";
    default:
      return "other";
  }
}

const char* PotWordPlane(uint16_t word) {
  return (word & 0x2000) != 0 ? "lower" : "upper";
}

// The bank-01 draw routines the replay models (usdasm), keyed by object ID.
struct ModeledLiftableRoutine {
  int object_id;
  uint32_t routine;
};
constexpr ModeledLiftableRoutine kModeledLiftableRoutines[] = {
    {0x095, 0x01B381},  // RoomDraw_DownwardsPots2x2_1to16
    {0x096, 0x01B47F},  // RoomDraw_DownwardsHammerPegs2x2_1to16
    {0x0BC, 0x01B376},  // RoomDraw_RightwardsPots2x2_1to16
    {0x0BD, 0x01B474},  // RoomDraw_RightwardsHammerPegs2x2_1to16
    {0xF96, 0x01B493},  // RoomDraw_HammerPegSingle
    {0xFAB, 0x01B306},  // RoomDraw_WeirdGloveRequiredPot
    {0xFAC, 0x01B310},  // RoomDraw_BigGrayRock
    {0xFAF, 0x01B395},  // RoomDraw_SinglePot
    {0xFB0, 0x01B30B},  // RoomDraw_WeirdUglyPot
    {0xFC7, 0x01B3E1},  // RoomDraw_BombableFloor
};
// A row this close (tiles right/down) to an expanded-code object's origin is
// reported against that object instead of as orphaned.
constexpr int kUnmodeledObjectReach = 4;

// Pairs the pot-item rows with the room's replayed $0500/$0540 list the way
// Underworld_LiftAndReplaceLiftable (#_01D9EC) and RevealPotItem (#_01E6B2)
// do: a pot reveals the row equal to its own $0540, a big gray rock the row
// equal to its first segment's.
struct LiftablePairing {
  std::vector<zelda3::ManipulableSlot> slots;
  std::vector<zelda3::RoomObject> objects;
  std::vector<int> anchor;     // per slot: slot whose word it reveals, or -1
  std::vector<int> slot_drop;  // per anchor slot: first exact row, or -1
  // Per slot: the loaded ROM's routine for a dispatched object (blocks have
  // none) and whether it differs from the modeled vanilla routine.
  std::vector<std::optional<uint32_t>> slot_routine;
  std::vector<bool> slot_hooked;
  // Stream objects whose routine jumps to expanded code: they may record
  // liftables the vanilla replay cannot see.
  std::vector<zelda3::ObjectDrawCode> unmodeled_code;
  std::vector<size_t> unmodeled_objects;
  std::vector<std::string> item_status;
  std::vector<int> item_slot;       // per row: slot it was classified against
  std::vector<int> item_unmodeled;  // per row: unmodeled object index, or -1
};

LiftablePairing PairLiftables(Rom* rom, int room_id,
                              const std::vector<PotItemEntryView>& entries) {
  const zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  LiftablePairing pairing;
  const zelda3::RoomCollisionInput input =
      zelda3::MakeRoomCollisionInput(room, zelda3::RoomTilemaps{});
  pairing.objects = input.objects;
  pairing.slots = zelda3::ResolveVanillaManipulables(*rom, input);

  std::map<int, zelda3::ObjectDrawCode> draw_code;
  for (const zelda3::ObjectDrawCode& code : zelda3::ReadObjectDrawCode(*rom)) {
    draw_code[code.object_id] = code;
  }
  for (const zelda3::ManipulableSlot& slot : pairing.slots) {
    const zelda3::RoomObject& object = pairing.objects[slot.object_index];
    std::optional<uint32_t> routine;
    bool hooked = false;
    if (zelda3::UsesRoomObjectStream(object)) {
      const auto code = draw_code.find(object.id_);
      routine = code == draw_code.end() ? 0 : code->second.routine_start;
      hooked = true;
      for (const auto& modeled : kModeledLiftableRoutines) {
        if (modeled.object_id == object.id_) {
          hooked = modeled.routine != *routine;
        }
      }
    }
    pairing.slot_routine.push_back(routine);
    pairing.slot_hooked.push_back(hooked);
  }
  for (size_t i = 0; i < pairing.objects.size(); ++i) {
    const zelda3::RoomObject& object = pairing.objects[i];
    const auto code = draw_code.find(object.id_);
    if (zelda3::UsesRoomObjectStream(object) && code != draw_code.end() &&
        code->second.jumps_to_expanded_code) {
      pairing.unmodeled_objects.push_back(i);
      pairing.unmodeled_code.push_back(code->second);
    }
  }

  const auto& slots = pairing.slots;
  pairing.anchor.assign(slots.size(), -1);
  pairing.slot_drop.assign(slots.size(), -1);
  for (size_t i = 0; i < slots.size(); ++i) {
    const uint16_t kind = slots[i].type & 0xF0F0;
    if (kind == 0x1010) {
      pairing.anchor[i] = static_cast<int>(i);
    } else if (kind == 0x2020) {
      const int base = static_cast<int>(i) - (slots[i].type & 0x000F);
      if (base >= 0 && (slots[base].type & 0xF0F0) == 0x2020) {
        pairing.anchor[i] = base;
      }
    }
  }
  const auto is_anchor = [&](size_t i) {
    return pairing.anchor[i] == static_cast<int>(i);
  };
  const auto anchor_reachable = [&](size_t a) {
    for (size_t i = 0; i < slots.size(); ++i) {
      if (pairing.anchor[i] == static_cast<int>(a) &&
          slots[i].slot < kLiftableAttributeSlots) {
        return true;
      }
    }
    return false;
  };
  const auto tile = [](uint16_t word) {
    return std::pair<int, int>((word >> 1) & 63, (word >> 7) & 63);
  };

  for (const PotItemEntryView& entry : entries) {
    const uint16_t word = entry.item.position & 0x7FFF;
    const auto drop_tile = tile(word);
    const int x = drop_tile.first;
    const int y = drop_tile.second;
    std::string status = "orphaned";
    int match = -1;
    const auto find = [&](auto&& predicate) {
      for (size_t i = 0; i < slots.size(); ++i) {
        if (predicate(i)) {
          return static_cast<int>(i);
        }
      }
      return -1;
    };
    const auto same_plane = [&](size_t i) {
      return ((slots[i].position ^ word) & 0x2000) == 0;
    };
    const auto same_tile = [&](size_t i) {
      return ((slots[i].position ^ word) & zelda3::kPotItemCoordinateMask) == 0;
    };
    if ((match = find([&](size_t i) {
           return is_anchor(i) && slots[i].position == word;
         })) >= 0) {
      status = anchor_reachable(match) ? "paired" : "unreachable_slot";
      if (pairing.slot_drop[match] < 0) {
        pairing.slot_drop[match] = entry.index;
      }
    } else if ((match = find([&](size_t i) {
                  return is_anchor(i) && same_tile(i) && same_plane(i);
                })) >= 0) {
      status = "extra_bits";
    } else if ((match = find([&](size_t i) {
                  return is_anchor(i) && same_tile(i);
                })) >= 0) {
      status = "plane_mismatch";
    } else if ((match = find([&](size_t i) {
                  if (!is_anchor(i) || !same_plane(i)) {
                    return false;
                  }
                  const int size = (slots[i].type & 0xF0F0) == 0x2020 ? 4 : 2;
                  const auto [ax, ay] = tile(slots[i].position);
                  return x >= ax && x < ax + size && y >= ay && y < ay + size;
                })) >= 0) {
      status = "off_anchor";
    } else if ((match = find([&](size_t i) {
                  return pairing.anchor[i] < 0 && same_tile(i) && same_plane(i);
                })) >= 0) {
      status = "non_revealing_target";
    }
    int unmodeled = -1;
    if (status == "orphaned") {
      for (const size_t index : pairing.unmodeled_objects) {
        const zelda3::RoomObject& object = pairing.objects[index];
        if (x >= object.x() && x < object.x() + kUnmodeledObjectReach &&
            y >= object.y() && y < object.y() + kUnmodeledObjectReach) {
          status = "unmodeled_target";
          unmodeled = static_cast<int>(index);
          break;
        }
      }
    }
    pairing.item_status.push_back(status);
    pairing.item_slot.push_back(match);
    pairing.item_unmodeled.push_back(unmodeled);
  }
  return pairing;
}

// The runtime pot table covers rooms 0x000..0x13F on OOSR ROMs. A manifest
// made from the dev ROM declares the legacy 296 entries. Rows past the
// manifest hold the shared $FFFE bank-end sentinel or a live list the
// manifest does not cover. Live lists are returned as reserved [begin, end)
// ranges: an in-place edit must not touch them, and an allocating edit
// (allow_uncovered_live_lists = false) is refused, because the manifest's
// allocation space could cover them.
struct UncoveredPotList {
  int room_id = 0;
  uint32_t begin = 0;
  uint32_t end = 0;
};

absl::StatusOr<std::vector<UncoveredPotList>> CheckPotItemManifestCoversTable(
    const Rom& rom, const zelda3::DungeonStreamLayout& layout, int room_id,
    bool allow_uncovered_live_lists) {
  const int runtime = zelda3::ResolveContiguousRoomCount(rom.vector());
  const uint32_t declared = layout.pointer_count;
  const bool legacy = declared == static_cast<uint32_t>(zelda3::kNumberOfRooms);
  if (declared != static_cast<uint32_t>(runtime) && !legacy) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Dungeon pot-item manifest pointer_count must equal %s rooms (got %u)",
        runtime == zelda3::kNumberOfRooms
            ? absl::StrFormat("%d", runtime)
            : absl::StrFormat("%d or %d", zelda3::kNumberOfRooms, runtime),
        declared));
  }
  if (room_id < 0 || static_cast<uint32_t>(room_id) >= declared) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room 0x%03X is outside the manifest's %u-room pot-item table", room_id,
        declared));
  }
  std::vector<UncoveredPotList> uncovered;
  for (int id = static_cast<int>(declared); id < runtime; ++id) {
    ASSIGN_OR_RETURN(const uint16_t word,
                     rom.ReadWord(zelda3::kRoomItemsPointers + 2 * id));
    if (word == 0xFFFE) {
      continue;
    }
    if (!allow_uncovered_live_lists) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Pot-item table room 0x%03X has a live list (pointer 0x%04X) the "
          "manifest does not cover; an allocating edit could overwrite it",
          id, word));
    }
    if (word < 0x8000) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Pot-item table room 0x%03X has an invalid pointer 0x%04X", id,
          word));
    }
    const uint32_t begin =
        SnesToPc((static_cast<uint32_t>(layout.pointer_bank) << 16) | word);
    const uint32_t bank_end = (begin / 0x8000 + 1) * 0x8000;
    uint32_t pc = begin;
    while (true) {
      if (pc + 2 > bank_end || pc + 2 > rom.size()) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Pot-item list for uncovered room 0x%03X at PC 0x%06X has no "
            "terminator",
            id, begin));
      }
      ASSIGN_OR_RETURN(const uint16_t position, rom.ReadWord(pc));
      if (position == 0xFFFF) {
        break;
      }
      pc += 3;
    }
    uncovered.push_back({id, begin, pc + 2});
  }
  return uncovered;
}

struct PotItemTarget {
  PotItemEntryView entry;
  uint32_t pointer_slot_pc = 0;
  uint32_t stream_pc = 0;
  uint32_t stream_end_pc = 0;
};

absl::StatusOr<PotItemTarget> ResolvePotItemTarget(
    Rom* rom, int room_id, int index,
    const PotItemManifestContext& manifest_context) {
  std::vector<UncoveredPotList> uncovered;
  ASSIGN_OR_RETURN(uncovered, CheckPotItemManifestCoversTable(
                                  *rom, manifest_context.layout, room_id,
                                  /*allow_uncovered_live_lists=*/true));

  zelda3::DungeonStreamInventory inventory;
  ASSIGN_OR_RETURN(inventory, zelda3::InventoryDungeonStreams(
                                  *rom, manifest_context.layout));
  if (static_cast<size_t>(room_id) >= inventory.streams.size()) {
    return absl::FailedPreconditionError(
        "Selected room is absent from the pot-item stream inventory");
  }
  if (!inventory.issues.empty()) {
    const auto& issue = inventory.issues.front();
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item stream inventory is invalid at room 0x%03X: %s",
        issue.room_id, issue.message));
  }

  const auto& stream = inventory.streams[room_id];
  if (!stream.valid) {
    return absl::FailedPreconditionError("Selected pot-item stream is invalid");
  }
  for (const auto& alias : inventory.aliases) {
    if (ContainsRoomId(alias.room_ids, room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected pot-item stream at PC 0x%06X is shared by %d rooms",
          alias.data_pc, static_cast<int>(alias.room_ids.size())));
    }
  }
  for (const auto& overlap : inventory.overlaps) {
    if (ContainsRoomId(overlap.first_room_ids, room_id) ||
        ContainsRoomId(overlap.second_room_ids, room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected pot-item stream overlaps PC range [0x%06X, 0x%06X)",
          overlap.intersection.begin, overlap.intersection.end));
    }
  }
  for (const auto& list : uncovered) {
    if (list.begin < stream.logical_end_pc && stream.data_pc < list.end) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected pot-item stream [0x%06X, 0x%06X) overlaps the live list "
          "of room 0x%03X [0x%06X, 0x%06X), which the manifest does not "
          "cover",
          stream.data_pc, stream.logical_end_pc, list.room_id, list.begin,
          list.end));
    }
  }
  for (const auto& other_stream : inventory.streams) {
    if (other_stream.room_id == static_cast<uint32_t>(room_id)) {
      continue;
    }
    if (other_stream.data_pc >= stream.data_pc &&
        other_stream.data_pc < stream.logical_end_pc) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x%03X pot-item pointer PC 0x%06X starts inside selected "
          "pot-item stream [0x%06X, 0x%06X)",
          other_stream.room_id, other_stream.data_pc, stream.data_pc,
          stream.logical_end_pc));
    }
  }

  PotItemStreamView runtime;
  ASSIGN_OR_RETURN(runtime, ResolveRuntimePotItemStream(rom, room_id));
  if (runtime.pointer_slot_pc != stream.pointer_slot_pc ||
      runtime.stream_pc != stream.data_pc ||
      runtime.stream_end_pc != stream.logical_end_pc ||
      runtime.entries.size() * 3u + 2u != stream.encoded_stream.size()) {
    return absl::DataLossError(
        "Runtime pot-item stream does not match the manifest inventory");
  }
  if (index < 0 || index >= static_cast<int>(runtime.entries.size())) {
    return absl::OutOfRangeError(
        absl::StrFormat("Pot-item index %d out of range (room has %d entries)",
                        index, static_cast<int>(runtime.entries.size())));
  }

  const PotItemEntryView& entry = runtime.entries[index];
  const auto conflicts = manifest_context.manifest.AnalyzePcWriteRanges(
      {{entry.item_pc, entry.item_pc + 1u}});
  if (!conflicts.empty()) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Pot-item byte at PC 0x%06X conflicts with Hack Manifest (%s)",
        entry.item_pc,
        core::AddressOwnershipToString(conflicts.front().ownership)));
  }

  return PotItemTarget{
      .entry = entry,
      .pointer_slot_pc = runtime.pointer_slot_pc,
      .stream_pc = runtime.stream_pc,
      .stream_end_pc = runtime.stream_end_pc,
  };
}

std::string HashEncodedStream(const std::vector<uint8_t>& bytes) {
  return core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

std::vector<std::pair<uint32_t, uint32_t>> RangesFromDungeonStreamPlan(
    const zelda3::DungeonStreamWritePlan& plan) {
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  const auto add = [&](const zelda3::DungeonStreamWrite& write) {
    ranges.emplace_back(write.address, write.address + static_cast<uint32_t>(
                                                           write.bytes.size()));
  };
  for (const auto& write : plan.payload_writes)
    add(write);
  for (const auto& write : plan.pointer_writes)
    add(write);
  for (const auto& write : plan.auxiliary_pointer_writes)
    add(write);
  return ranges;
}

struct AppendPotItemContext {
  PotItemManifestContext manifest_context;
  zelda3::DungeonStreamInventory inventory;
  PotItemStreamView runtime;
  const zelda3::DungeonStreamRecord* record = nullptr;
  bool aliased = false;
  size_t alias_room_count = 1;
};

// Unlike ResolvePotItemTarget, append may own an exact alias of an empty
// terminator so copy-on-write can give the room a unique stream.
absl::StatusOr<AppendPotItemContext> PrepareAppendPotItemContext(
    Rom* rom, int room_id, const resources::ArgumentParser& parser) {
  AppendPotItemContext context;
  ASSIGN_OR_RETURN(context.manifest_context,
                   LoadPotItemManifestContext(parser));
  RETURN_IF_ERROR(CheckPotItemManifestCoversTable(
                      *rom, context.manifest_context.layout, room_id,
                      /*allow_uncovered_live_lists=*/false)
                      .status());
  ASSIGN_OR_RETURN(
      context.inventory,
      zelda3::InventoryDungeonStreams(*rom, context.manifest_context.layout));
  if (!context.inventory.issues.empty()) {
    const auto& issue = context.inventory.issues.front();
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item stream inventory is invalid at room 0x%03X: %s",
        issue.room_id, issue.message));
  }
  if (static_cast<size_t>(room_id) >= context.inventory.streams.size()) {
    return absl::FailedPreconditionError(
        "Selected room is absent from the pot-item stream inventory");
  }
  context.record = &context.inventory.streams[room_id];
  if (!context.record->valid) {
    return absl::FailedPreconditionError("Selected pot-item stream is invalid");
  }
  for (const auto& alias : context.inventory.aliases) {
    if (ContainsRoomId(alias.room_ids, room_id)) {
      context.aliased = true;
      context.alias_room_count = alias.room_ids.size();
      break;
    }
  }
  for (const auto& overlap : context.inventory.overlaps) {
    if (ContainsRoomId(overlap.first_room_ids, room_id) ||
        ContainsRoomId(overlap.second_room_ids, room_id)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Selected pot-item stream overlaps PC range [0x%06X, 0x%06X)",
          overlap.intersection.begin, overlap.intersection.end));
    }
  }
  for (const auto& other_stream : context.inventory.streams) {
    if (other_stream.room_id == static_cast<uint32_t>(room_id)) {
      continue;
    }
    // Exact aliases share data_pc; those rooms are owned via COW, not refused.
    if (other_stream.data_pc == context.record->data_pc) {
      continue;
    }
    if (other_stream.data_pc > context.record->data_pc &&
        other_stream.data_pc < context.record->logical_end_pc) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x%03X pot-item pointer PC 0x%06X starts inside selected "
          "pot-item stream [0x%06X, 0x%06X)",
          other_stream.room_id, other_stream.data_pc, context.record->data_pc,
          context.record->logical_end_pc));
    }
  }
  ASSIGN_OR_RETURN(context.runtime, ResolveRuntimePotItemStream(rom, room_id));
  if (context.runtime.pointer_slot_pc != context.record->pointer_slot_pc ||
      context.runtime.stream_pc != context.record->data_pc ||
      context.runtime.stream_end_pc != context.record->logical_end_pc ||
      context.runtime.entries.size() * 3u + 2u !=
          context.record->encoded_stream.size()) {
    return absl::DataLossError(
        "Runtime pot-item stream does not match the manifest inventory");
  }
  return context;
}

}  // namespace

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

// Persist a room's edited sprite list using the manifest-backed COW allocator
// when provided, in-place saves when they fit, or bank-$09 vanilla-tail
// relocation when no manifest was supplied and the ROM inhabits that region.
absl::Status SaveRoomSprites(Rom* rom, int room_id, zelda3::Room& room,
                             const StreamSaveManifestContext* manifest_context,
                             bool do_write,
                             resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  const bool native = IsNativeDungeonLayout(*rom);
  const auto* layout = manifest_context != nullptr
                           ? &manifest_context->allocator_layout
                           : nullptr;
  const auto fail = [&formatter](const absl::Status& status) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error", std::string(status.message()));
    return status;
  };
  const auto reopen_check = [&](const std::vector<uint8_t>& image) {
    ASSIGN_OR_RETURN(const auto sprites, ReopenRoomSprites(image, room_id));
    if (!SameSprites(sprites, room.GetSprites())) {
      return absl::FailedPreconditionError(
          "Sprite placement does not survive save/reopen");
    }
    return absl::OkStatus();
  };

  absl::Status primary_status;
  if (native) {
    const auto source = zelda3::ReadDungeonSpriteStream(*rom, room_id);
    if (!source.ok()) {
      formatter.AddField("allocator_capability",
                         layout != nullptr ? "copy_on_write" : "none");
      formatter.AddField("layout", "native");
      return fail(source.status());
    }
    const auto baseline = rom->vector();
    auto candidate = baseline;
    const auto ranges = room.StageSpriteSave(layout, candidate);
    if (ranges.ok()) {
      auto scratch_rom = LoadScratchRom(candidate);
      if (!scratch_rom.ok()) {
        formatter.AddField("allocator_capability",
                           layout != nullptr ? "copy_on_write" : "none");
        formatter.AddField("layout", "native");
        return fail(scratch_rom.status());
      }
      const auto planned =
          zelda3::ReadDungeonSpriteStream(**scratch_rom, room_id);
      if (!planned.ok()) {
        formatter.AddField("allocator_capability",
                           layout != nullptr ? "copy_on_write" : "none");
        formatter.AddField("layout", "native");
        return fail(planned.status());
      }
      formatter.AddField("allocator_capability",
                         layout != nullptr ? "copy_on_write" : "none");
      formatter.AddField("layout", "native");
      formatter.AddHexField("source_data_pc", source->data_pc, 6);
      formatter.AddHexField("planned_data_pc", planned->data_pc, 6);
      formatter.AddHexField("source_snes_address", PcToSnes(source->data_pc),
                            6);
      formatter.AddHexField("planned_snes_address", PcToSnes(planned->data_pc),
                            6);
      formatter.AddField("planned_stream_bytes",
                         static_cast<int>(planned->encoded_stream.size()));
      formatter.AddField("bytes_written", TotalWriteRangeBytes(*ranges));
      formatter.AddField("storage_strategy", planned->data_pc == source->data_pc
                                                 ? "native_in_place"
                                                 : "native_copy_on_write");
      return CommitNativeDungeonCandidate(
          rom, baseline, std::move(candidate), *ranges,
          manifest_context != nullptr ? &manifest_context->manifest : nullptr,
          do_write, formatter, reopen_check);
    }
    primary_status = ranges.status();
  } else {
    const auto preview =
        PreflightSpriteSave(*rom, room_id, room, manifest_context);
    if (preview.ok()) {
      const int stream_bytes =
          1 + static_cast<int>(room.EncodeSprites().size());
      formatter.AddField("allocator_capability",
                         layout != nullptr ? "copy_on_write" : "none");
      formatter.AddField("preflight_status", "passed");
      formatter.AddField("storage_strategy",
                         preview->source_data_pc == preview->planned_data_pc
                             ? "in_place"
                             : "relocate");
      formatter.AddHexField("source_data_pc", preview->source_data_pc, 6);
      formatter.AddHexField("planned_data_pc", preview->planned_data_pc, 6);
      formatter.AddHexField("source_snes_address",
                            PcToSnes(preview->source_data_pc), 6);
      formatter.AddHexField("planned_snes_address",
                            PcToSnes(preview->planned_data_pc), 6);
      formatter.AddField("planned_stream_bytes", stream_bytes);
      formatter.AddField("bytes_written",
                         TotalWriteRangeBytes(preview->write_ranges));
      EmitWriteRanges(formatter, preview->write_ranges);
      if (do_write) {
        return MutateAndSaveRomWithBackup(rom, formatter, [&room, layout]() {
          return room.SaveSprites(layout);
        });
      }
      return absl::OkStatus();
    }
    primary_status = preview.status();
  }

  const bool eligible_for_tail_relocation =
      layout == nullptr && (absl::IsResourceExhausted(primary_status) ||
                            absl::IsFailedPrecondition(primary_status));
  if (!eligible_for_tail_relocation) {
    formatter.AddField("allocator_capability",
                       layout != nullptr ? "copy_on_write" : "none");
    if (native) {
      formatter.AddField("layout", "native");
    }
    return fail(primary_status);
  }

  const auto encoded_sprites = room.EncodeSprites();
  const auto reloc = zelda3::PlanBank09SpriteRelocation(
      rom->vector(), room_id, encoded_sprites,
      /*require_inhabited_vanilla_region=*/true);
  if (!reloc.ok()) {
    formatter.AddField("allocator_capability", "none");
    if (native) {
      formatter.AddField("layout", "native");
    }
    return fail(reloc.status());
  }

  const auto baseline = rom->vector();
  auto candidate = baseline;
  std::copy(reloc->relocated_stream.begin(), reloc->relocated_stream.end(),
            candidate.begin() + reloc->target_data_pc);
  std::copy(reloc->pointer_bytes.begin(), reloc->pointer_bytes.end(),
            candidate.begin() + reloc->pointer_slot_pc);
  if (const auto status = reopen_check(candidate); !status.ok()) {
    formatter.AddField("allocator_capability", "bank09_tail");
    if (native) {
      formatter.AddField("layout", "native");
    }
    return fail(status);
  }

  formatter.AddField("allocator_capability", "bank09_tail");
  if (native) {
    formatter.AddField("layout", "native");
  }
  formatter.AddField("storage_strategy",
                     native ? "native_relocate" : "relocate");
  formatter.AddHexField("source_data_pc", reloc->source_data_pc, 6);
  formatter.AddHexField("planned_data_pc", reloc->target_data_pc, 6);
  formatter.AddHexField("source_snes_address", reloc->source_snes_address, 6);
  formatter.AddHexField("planned_snes_address", reloc->target_snes_address, 6);
  formatter.AddField("planned_stream_bytes",
                     static_cast<int>(reloc->relocated_stream.size()));
  formatter.AddField("bytes_written",
                     TotalWriteRangeBytes(reloc->write_ranges));

  if (native) {
    return CommitNativeDungeonCandidate(rom, baseline, std::move(candidate),
                                        reloc->write_ranges, nullptr, do_write,
                                        formatter, reopen_check);
  }

  // Enforce WriteFence / read-only policy on dry-run as well as --write.
  {
    ScopedRomTransaction dry_tx(*rom);
    const auto write_check =
        zelda3::RelocateSpriteData(rom, room_id, encoded_sprites);
    if (!write_check.ok()) {
      return fail(write_check);
    }
  }
  formatter.AddField("preflight_status", "passed");
  EmitWriteRanges(formatter, reloc->write_ranges);
  if (!do_write) {
    return absl::OkStatus();
  }

  RETURN_IF_ERROR(MutateAndSaveRomWithBackup(rom, formatter, [&]() {
    return zelda3::RelocateSpriteData(rom, room_id, encoded_sprites);
  }));
  Rom disk;
  RETURN_IF_ERROR(disk.LoadFromFile(rom->filename()));
  if (disk.vector() != rom->vector()) {
    return absl::DataLossError("Saved ROM differs from the committed image");
  }
  if (const absl::Status saved = reopen_check(disk.vector()); !saved.ok()) {
    return absl::DataLossError(absl::StrCat(
        "Saved ROM does not reopen to the edited room: ", saved.message()));
  }
  formatter.AddField("verified_reload", true);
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
  for (const char* name : {"object-plan", "manifest"}) {
    const auto value = parser.GetString(name);
    if ((value.has_value() && value->empty()) ||
        (parser.HasFlag(name) && !value.has_value())) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s requires a file path", name));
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

absl::Status DungeonPlaceSpriteCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_str_or = GetRequiredString(parser, "room");
  if (!room_id_str_or.ok()) {
    return room_id_str_or.status();
  }
  auto sprite_id_str_or = GetRequiredString(parser, "id");
  if (!sprite_id_str_or.ok()) {
    return sprite_id_str_or.status();
  }
  const std::string room_id_str = room_id_str_or.value();
  const std::string sprite_id_str = sprite_id_str_or.value();

  int room_id, sprite_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID. Must be hex.");
  }
  if (!ParseHexString(sprite_id_str, &sprite_id)) {
    return absl::InvalidArgumentError("Invalid sprite ID. Must be hex.");
  }
  auto room_status = ValidateRoomId(room_id, rom);
  if (!room_status.ok()) {
    return room_status;
  }

  auto x_or = GetRequiredInt(parser, "x");
  if (!x_or.ok()) {
    return x_or.status();
  }
  auto y_or = GetRequiredInt(parser, "y");
  if (!y_or.ok()) {
    return y_or.status();
  }
  auto subtype_or = GetOptionalInt(parser, "subtype", 0);
  if (!subtype_or.ok()) {
    return subtype_or.status();
  }
  auto layer_or = GetOptionalInt(parser, "layer", 0);
  if (!layer_or.ok()) {
    return layer_or.status();
  }

  int x = x_or.value();
  int y = y_or.value();
  int subtype = subtype_or.value();
  int layer = layer_or.value();
  bool do_write = parser.HasFlag("write");

  // Validate ranges
  RETURN_IF_ERROR(ValidateSpriteCoord(x, 'X'));
  RETURN_IF_ERROR(ValidateSpriteCoord(y, 'Y'));
  if (sprite_id < 0 || sprite_id > 0xFF) {
    return absl::InvalidArgumentError("Sprite ID must be 0x00-0xFF");
  }
  if (subtype < 0 || subtype > 0x1F) {
    return absl::InvalidArgumentError("Subtype must be 0-31 (5-bit flags)");
  }
  if (layer < 0 || layer > 1) {
    return absl::InvalidArgumentError("Layer must be 0 or 1");
  }

  RETURN_IF_ERROR(ValidateSpriteEncoding(sprite_id, x, y, subtype, layer));
  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kSprites));

  // Load room and its sprites
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();

  int count_before = static_cast<int>(room.GetSprites().size());

  // Add the new sprite
  room.GetSprites().emplace_back(
      static_cast<uint8_t>(sprite_id), static_cast<uint8_t>(x),
      static_cast<uint8_t>(y), static_cast<uint8_t>(subtype),
      static_cast<uint8_t>(layer));
  room.MarkSpritesDirty();

  formatter.BeginObject("Place Sprite");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddHexField("sprite_id", sprite_id, 2);
  formatter.AddField("sprite_name", zelda3::ResolveSpriteName(sprite_id));
  formatter.AddField("x", x);
  formatter.AddField("y", y);
  formatter.AddField("subtype", subtype);
  formatter.AddField("layer", layer);
  formatter.AddField("sprites_before", count_before);
  formatter.AddField("sprites_after",
                     static_cast<int>(room.GetSprites().size()));
  formatter.AddField("mode", do_write ? "write" : "dry-run");

  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  const absl::Status status = SaveRoomSprites(
      rom, room_id, room,
      manifest_context.has_value() ? &*manifest_context : nullptr, do_write,
      formatter);
  formatter.EndObject();
  return status;
}

// ---------------------------------------------------------------------------
// dungeon-remove-sprite
// ---------------------------------------------------------------------------

absl::Status DungeonRemoveSpriteCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_str_or = GetRequiredString(parser, "room");
  if (!room_id_str_or.ok()) {
    return room_id_str_or.status();
  }
  const std::string room_id_str = room_id_str_or.value();

  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID. Must be hex.");
  }
  auto room_status = ValidateRoomId(room_id, rom);
  if (!room_status.ok()) {
    return room_status;
  }

  bool do_write = parser.HasFlag("write");

  // Load room and its sprites
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();

  auto& sprites = room.GetSprites();
  int count_before = static_cast<int>(sprites.size());

  // Find sprite to remove: by --index or by --x/--y position.
  const bool has_index = parser.GetString("index").has_value();
  const bool has_x = parser.GetString("x").has_value();
  const bool has_y = parser.GetString("y").has_value();
  if (has_index && (has_x || has_y)) {
    return absl::InvalidArgumentError(
        "Use either --index or --x/--y, not both");
  }
  if (!has_index && has_x != has_y) {
    return absl::InvalidArgumentError(
        "Both --x and --y are required when removing by position");
  }
  if (!has_index && !has_x) {
    return absl::InvalidArgumentError(
        "Either --index or both --x and --y are required");
  }

  int remove_index = -1;
  if (has_index) {
    auto index_or = GetRequiredInt(parser, "index");
    if (!index_or.ok()) {
      return index_or.status();
    }
    remove_index = index_or.value();
  } else {
    auto x_or = GetRequiredInt(parser, "x");
    if (!x_or.ok()) {
      return x_or.status();
    }
    auto y_or = GetRequiredInt(parser, "y");
    if (!y_or.ok()) {
      return y_or.status();
    }

    const int x = x_or.value();
    const int y = y_or.value();
    RETURN_IF_ERROR(ValidateSpriteCoord(x, 'X'));
    RETURN_IF_ERROR(ValidateSpriteCoord(y, 'Y'));

    for (int i = 0; i < static_cast<int>(sprites.size()); ++i) {
      if (sprites[i].x() == x && sprites[i].y() == y) {
        remove_index = i;
        break;
      }
    }
    if (remove_index < 0) {
      return absl::NotFoundError(absl::StrFormat(
          "No sprite at (%d, %d) in room 0x%02X", x, y, room_id));
    }
  }

  if (remove_index < 0 || remove_index >= static_cast<int>(sprites.size())) {
    return absl::OutOfRangeError(
        absl::StrFormat("Sprite index %d out of range (room has %d sprites)",
                        remove_index, count_before));
  }

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kSprites));

  // Report which sprite we're removing
  const auto& target = sprites[remove_index];
  formatter.BeginObject("Remove Sprite");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddField("removed_index", remove_index);
  formatter.AddHexField("sprite_id", target.id(), 2);
  formatter.AddField("sprite_name", zelda3::ResolveSpriteName(target.id()));
  formatter.AddField("x", target.x());
  formatter.AddField("y", target.y());
  formatter.AddField("sprites_before", count_before);

  // Remove
  sprites.erase(sprites.begin() + remove_index);
  room.MarkSpritesDirty();
  formatter.AddField("sprites_after", static_cast<int>(sprites.size()));
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  const absl::Status status = SaveRoomSprites(
      rom, room_id, room,
      manifest_context.has_value() ? &*manifest_context : nullptr, do_write,
      formatter);
  formatter.EndObject();
  return status;
}

// ---------------------------------------------------------------------------
// dungeon-move-sprite
// ---------------------------------------------------------------------------

absl::Status DungeonMoveSpriteCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const std::string room_id_str,
                   GetRequiredString(parser, "room"));
  int room_id;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID. Must be hex.");
  }
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  ASSIGN_OR_RETURN(const int index, GetRequiredInt(parser, "index"));
  ASSIGN_OR_RETURN(const int x, GetRequiredInt(parser, "x"));
  ASSIGN_OR_RETURN(const int y, GetRequiredInt(parser, "y"));
  RETURN_IF_ERROR(ValidateSpriteCoord(x, 'X'));
  RETURN_IF_ERROR(ValidateSpriteCoord(y, 'Y'));
  const bool do_write = parser.HasFlag("write");

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kSprites));

  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadSprites();
  auto& sprites = room.GetSprites();
  if (index < 0 || index >= static_cast<int>(sprites.size())) {
    return absl::OutOfRangeError(
        absl::StrFormat("Sprite index %d out of range (room has %d sprites)",
                        index, static_cast<int>(sprites.size())));
  }
  auto& sprite = sprites[index];
  RETURN_IF_ERROR(ValidateSpriteEncoding(sprite.id(), x, y, sprite.subtype(),
                                         sprite.layer()));

  formatter.BeginObject("Move Sprite");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddField("index", index);
  formatter.AddHexField("sprite_id", sprite.id(), 2);
  formatter.AddField("sprite_name", zelda3::ResolveSpriteName(sprite.id()));
  formatter.AddField("from_x", sprite.x());
  formatter.AddField("from_y", sprite.y());
  formatter.AddField("to_x", x);
  formatter.AddField("to_y", y);
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  sprite.set_x(x);
  sprite.set_y(y);
  room.MarkSpritesDirty();
  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  const absl::Status status = SaveRoomSprites(
      rom, room_id, room,
      manifest_context.has_value() ? &*manifest_context : nullptr, do_write,
      formatter);
  formatter.EndObject();
  return status;
}

// ---------------------------------------------------------------------------
// dungeon-place-object
// ---------------------------------------------------------------------------

namespace {
absl::StatusOr<std::optional<std::string>> LayoutIntent(
    const resources::ArgumentParser& parser) {
  auto intent = parser.GetString("layout-intent");
  if ((parser.HasFlag("layout-intent") ||
       parser.HasExplicitValue("layout-intent")) &&
      (!intent || intent->starts_with("--") ||
       intent->find_first_not_of(" \t\n\r") == std::string::npos))
    return absl::InvalidArgumentError("--layout-intent needs a written reason");
  return intent;
}
}  // namespace

absl::Status DungeonPlaceObjectCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto room_id_str_or = GetRequiredString(parser, "room");
  if (!room_id_str_or.ok()) {
    return room_id_str_or.status();
  }
  // $F7 expanded objects replace --id with --expanded <slug|hex> and carry a
  // 4-bit --param and 4-bit --flags instead of --size.
  const bool is_expanded = parser.GetString("expanded").has_value();
  if (is_expanded && parser.GetString("id").has_value()) {
    return absl::InvalidArgumentError(
        "--expanded and --id are mutually exclusive");
  }
  if (is_expanded && parser.GetString("size").has_value()) {
    return absl::InvalidArgumentError(
        "--size is not valid with --expanded; use --param");
  }
  if (!is_expanded && (parser.GetString("param").has_value() ||
                       parser.GetString("flags").has_value())) {
    return absl::InvalidArgumentError("--param and --flags require --expanded");
  }
  const std::string room_id_str = room_id_str_or.value();

  int room_id = 0;
  int object_id = zelda3::kExpandedObjectOpcode;
  if (!ParseHexString(room_id_str, &room_id)) {
    return absl::InvalidArgumentError("Invalid room ID. Must be hex.");
  }
  if (!is_expanded) {
    auto object_id_str_or = GetRequiredString(parser, "id");
    if (!object_id_str_or.ok()) {
      return object_id_str_or.status();
    }
    if (!ParseHexString(object_id_str_or.value(), &object_id)) {
      return absl::InvalidArgumentError("Invalid object ID. Must be hex.");
    }
  }
  auto room_status = ValidateRoomId(room_id, rom);
  if (!room_status.ok()) {
    return room_status;
  }
  if (object_id < 0 || object_id > 0xFFFF) {
    return absl::InvalidArgumentError("Object ID must be 0x0000-0xFFFF");
  }

  auto x_or = GetRequiredInt(parser, "x");
  if (!x_or.ok()) {
    return x_or.status();
  }
  auto y_or = GetRequiredInt(parser, "y");
  if (!y_or.ok()) {
    return y_or.status();
  }
  auto layer_or = GetOptionalInt(parser, "layer", 0);
  if (!layer_or.ok()) {
    return layer_or.status();
  }

  int x = x_or.value();
  int y = y_or.value();
  // Preserve the command's legacy omitted Type 1 size of zero while deriving
  // the fixed, ID-backed size required by Type 2/3 stream entries.
  int size = zelda3::CanonicalRoomObjectSize(object_id, 0);
  if (parser.GetString("size").has_value()) {
    auto size_or = parser.GetInt("size");
    if (!size_or.ok()) {
      return size_or.status();
    }
    size = size_or.value();
  }
  int layer = layer_or.value();
  bool do_write = parser.HasFlag("write");

  // Validate ranges
  if (x < 0 || x > 63) {
    return absl::InvalidArgumentError("X must be 0-63");
  }
  if (y < 0 || y > 63) {
    return absl::InvalidArgumentError("Y must be 0-63");
  }
  if (layer < 0 || layer > 2) {
    return absl::InvalidArgumentError("Layer must be 0, 1, or 2");
  }
  if (size < 0 || size > 0xFF) {
    return absl::InvalidArgumentError("Size must be 0-255");
  }
  const uint8_t canonical_size =
      zelda3::CanonicalRoomObjectSize(object_id, static_cast<uint8_t>(size));
  if (size != canonical_size) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Size %d is not encodable for object 0x%03X; expected %d", size,
        object_id, canonical_size));
  }

  const bool is_chest = zelda3::IsStatefulChestObjectId(object_id);
  const auto chest_item_arg = parser.GetString("chest-item");
  if (is_chest && !chest_item_arg.has_value()) {
    return absl::InvalidArgumentError(
        "Stateful chest placement requires --chest-item <hex receipt>");
  }
  if (!is_chest && chest_item_arg.has_value()) {
    return absl::InvalidArgumentError(
        "--chest-item is only valid for stateful chest objects");
  }
  int chest_item = 0;
  if (chest_item_arg.has_value()) {
    ASSIGN_OR_RETURN(chest_item, GetRequiredHex(parser, "chest-item"));
    if (chest_item < 0 || chest_item > 0xFF) {
      return absl::InvalidArgumentError("Chest receipt must be 0x00-0xFF");
    }
  }

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kObjects));
  const zelda3::DungeonStreamLayout* layout =
      manifest_context.has_value() ? &manifest_context->allocator_layout
                                   : nullptr;

  // Resolve the expanded entity against the ROM OOSO table (+ catalog
  // overlay) before anything is written; uncompiled ids are refused.
  std::optional<ExpandedCliCatalog> expanded_catalog;
  const zelda3::ExpandedObjectDef* expanded_def = nullptr;
  int expanded_flags = 0;
  if (is_expanded) {
    if (manifest_context.has_value()) {
      ASSIGN_OR_RETURN(
          expanded_catalog,
          LoadExpandedCliCatalog(*rom, parser, &manifest_context->manifest,
                                 *parser.GetString("manifest")));
    } else {
      ASSIGN_OR_RETURN(expanded_catalog, LoadExpandedCliCatalog(*rom, parser));
    }
    uint16_t expanded_id = 0;
    ASSIGN_OR_RETURN(expanded_id,
                     ResolveExpandedObjectId(expanded_catalog->catalog,
                                             *parser.GetString("expanded")));
    expanded_def = expanded_catalog->catalog.FindObject(expanded_id);
    int param = expanded_def->default_param;
    if (const auto param_arg = parser.GetString("param");
        param_arg.has_value()) {
      ASSIGN_OR_RETURN(const uint8_t resolved,
                       ResolveExpandedParam(*expanded_def, *param_arg));
      param = resolved;
    }
    if (parser.GetString("flags").has_value()) {
      ASSIGN_OR_RETURN(expanded_flags, GetRequiredHex(parser, "flags"));
      if (expanded_flags < 0 || expanded_flags > 0x0F) {
        return absl::InvalidArgumentError("--flags must be 0x0-0xF");
      }
    }
    if (x > 62) {
      return absl::InvalidArgumentError(
          "X must be 0-62 for expanded ($F7) objects");
    }
    size = param;
    object_id = zelda3::kExpandedObjectOpcode;
  }

  // Load room with full objects
  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  if (expanded_catalog.has_value()) {
    room.SetExpandedEntityCatalog(&expanded_catalog->catalog);
  }

  // --start-empty: an unstaged room whose object pointer is a placeholder
  // shared with other rooms starts from no objects and no doors, instead of
  // copying the placeholder's bytes into its first copy-on-write stream.
  const bool start_empty = parser.HasFlag("start-empty");
  int discarded_objects = 0;
  int discarded_doors = 0;
  if (start_empty) {
    if (!manifest_context.has_value()) {
      return absl::InvalidArgumentError(
          "--start-empty requires --manifest (copy-on-write allocation)");
    }
    ASSIGN_OR_RETURN(const auto inventory,
                     zelda3::InventoryDungeonStreams(
                         *rom, manifest_context->allocator_layout));
    const bool shared = std::any_of(
        inventory.aliases.begin(), inventory.aliases.end(),
        [room_id](const zelda3::DungeonStreamAliasGroup& group) {
          return std::find(group.room_ids.begin(), group.room_ids.end(),
                           static_cast<uint32_t>(room_id)) !=
                 group.room_ids.end();
        });
    if (!shared) {
      return absl::FailedPreconditionError(
          "--start-empty only applies to a room whose object stream is "
          "shared with other rooms; this room owns its stream");
    }
    discarded_objects = static_cast<int>(room.GetTileObjects().size());
    discarded_doors = static_cast<int>(room.GetDoors().size());
    ClearRoomObjectStream(room);
  }

  int count_before = static_cast<int>(room.GetTileObjects().size());

  // Create the new object
  zelda3::RoomObject obj =
      is_expanded
          ? zelda3::RoomObject::MakeExpanded(
                expanded_def->id, static_cast<uint8_t>(x),
                static_cast<uint8_t>(y), static_cast<uint8_t>(size),
                static_cast<uint8_t>(expanded_flags),
                static_cast<uint8_t>(layer))
          : zelda3::RoomObject(static_cast<int16_t>(object_id),
                               static_cast<uint8_t>(x), static_cast<uint8_t>(y),
                               static_cast<uint8_t>(size),
                               static_cast<uint8_t>(layer));

  ASSIGN_OR_RETURN(auto layout_intent, LayoutIntent(parser));
  if (!layout_intent)
    RETURN_IF_ERROR(
        zelda3::CheckFloorLayout(*rom, room_id, room.layout_id(), obj));
  std::optional<std::vector<chest_data>> planned_chests;
  if (is_chest) {
    const auto& original = room.GetTileObjects();
    auto candidate = original;
    candidate.push_back(obj);
    std::vector<std::optional<size_t>> source_indices;
    source_indices.reserve(candidate.size());
    for (size_t i = 0; i < original.size(); ++i) {
      source_indices.emplace_back(i);
    }
    source_indices.emplace_back(std::nullopt);
    std::vector<std::optional<chest_data>> overrides(candidate.size());
    overrides.back() =
        chest_data{static_cast<uint8_t>(chest_item), object_id == 0xFB1};
    ASSIGN_OR_RETURN(planned_chests, zelda3::PlanChestObjectEdit(
                                         original, room.GetChests(), candidate,
                                         source_indices, overrides));
  }

  // Determine type for reporting
  int type = zelda3::RoomObject::DetermineObjectType((object_id & 0xFF),
                                                     (object_id >> 8));

  formatter.BeginObject("Place Object");
  if (layout_intent)
    formatter.AddField("layout_intent", *layout_intent);
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddHexField("object_id", object_id, 4);
  formatter.AddField("object_name", is_expanded
                                        ? expanded_def->display_name
                                        : zelda3::GetObjectName(object_id));
  formatter.AddField("object_type", type);
  formatter.AddField("x", x);
  formatter.AddField("y", y);
  formatter.AddField("size", size);
  AddExpandedObjectFields(
      formatter, obj,
      expanded_catalog.has_value() ? &expanded_catalog->catalog : nullptr);
  formatter.AddField("layer", layer);
  if (start_empty) {
    formatter.AddField("start_empty", true);
    formatter.AddField("discarded_shared_objects", discarded_objects);
    formatter.AddField("discarded_shared_doors", discarded_doors);
  }
  formatter.AddField("objects_before", count_before);
  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  formatter.AddField("allocator_capability",
                     layout != nullptr ? "copy_on_write" : "none");

  // Add the object
  auto add_status = room.AddObject(obj);
  if (!add_status.ok()) {
    formatter.AddField("error", std::string(add_status.message()));
    formatter.EndObject();
    return add_status;
  }
  if (planned_chests.has_value()) {
    room.GetChests() = std::move(*planned_chests);
    room.MarkChestsDirty();
    formatter.AddHexField("chest_item", chest_item, 2);
    formatter.AddField("chest_index",
                       static_cast<int>(*zelda3::ChestIndexForObject(
                           room.GetTileObjects(), count_before)));
  }

  formatter.AddField("objects_after",
                     static_cast<int>(room.GetTileObjects().size()));
  formatter.AddField("mode", do_write ? "write" : "dry-run");

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  if (IsNativeDungeonLayout(*rom)) {
    const auto status = SaveNativeRoomObjects(
        rom, room_id, room,
        manifest_context.has_value() ? &*manifest_context : nullptr, do_write,
        formatter);
    formatter.EndObject();
    return status;
  }

  const auto preflight_status = PreflightObjectSave(
      *rom, room_id, obj, room,
      manifest_context.has_value() ? &*manifest_context : nullptr, start_empty);
  if (!preflight_status.ok()) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error",
                       std::string(preflight_status.message()));
    formatter.EndObject();
    return preflight_status;
  }
  formatter.AddField("preflight_status", "success");

  if (do_write) {
    auto save_status = MutateAndSaveRomWithBackup(
        rom, formatter, [&room, rom, room_id, &manifest_context]() {
          return SavePlacedObject(
              rom, room_id, room,
              manifest_context.has_value() ? &*manifest_context : nullptr);
        });
    if (!save_status.ok()) {
      formatter.EndObject();
      return save_status;
    }
  }

  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-remove-object
// ---------------------------------------------------------------------------

absl::Status DungeonRemoveObjectCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));

  int remove_index = 0;
  ASSIGN_OR_RETURN(remove_index, GetRequiredInt(parser, "index"));
  if (remove_index < 0) {
    return absl::InvalidArgumentError("Object index must be non-negative");
  }

  int expected_id = 0;
  ASSIGN_OR_RETURN(expected_id, GetRequiredHex(parser, "expect-id"));
  int expected_x = 0;
  ASSIGN_OR_RETURN(expected_x, GetRequiredInt(parser, "expect-x"));
  int expected_y = 0;
  ASSIGN_OR_RETURN(expected_y, GetRequiredInt(parser, "expect-y"));
  int expected_size = 0;
  ASSIGN_OR_RETURN(expected_size, GetRequiredInt(parser, "expect-size"));
  int expected_layer = 0;
  ASSIGN_OR_RETURN(expected_layer, GetRequiredInt(parser, "expect-layer"));

  if (expected_id < 0 || expected_id > 0xFFF) {
    return absl::InvalidArgumentError("Expected object ID must be 0x000-0xFFF");
  }
  if (expected_x < 0 || expected_x > 63) {
    return absl::InvalidArgumentError("Expected X must be 0-63");
  }
  if (expected_y < 0 || expected_y > 63) {
    return absl::InvalidArgumentError("Expected Y must be 0-63");
  }
  if (expected_size < 0 || expected_size > 0xFF) {
    return absl::InvalidArgumentError("Expected size must be 0-255");
  }
  if (expected_layer < 0 || expected_layer > 2) {
    return absl::InvalidArgumentError("Expected layer must be 0, 1, or 2");
  }

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kObjects));
  const zelda3::DungeonStreamLayout* layout =
      manifest_context.has_value() ? &manifest_context->allocator_layout
                                   : nullptr;

  zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
  const auto& objects = room.GetTileObjects();
  int object_vector_index = -1;
  int stream_object_count = 0;
  for (int i = 0; i < static_cast<int>(objects.size()); ++i) {
    if (!zelda3::UsesRoomObjectStream(objects[i])) {
      continue;
    }
    if (stream_object_count == remove_index) {
      object_vector_index = i;
    }
    ++stream_object_count;
  }
  if (object_vector_index < 0) {
    return absl::OutOfRangeError(
        absl::StrFormat("Object index %d out of range (room has %d objects)",
                        remove_index, stream_object_count));
  }

  const auto& target = objects[object_vector_index];
  const bool removes_chest = (target.options() & zelda3::ObjectOption::Chest) !=
                             zelda3::ObjectOption::Nothing;
  if (removes_chest && !IsNativeDungeonLayout(*rom)) {
    return absl::FailedPreconditionError(
        "Removing chest objects on non-native layouts requires coordinated "
        "chest-table editing");
  }

  if (target.id_ != expected_id || target.x() != expected_x ||
      target.y() != expected_y || target.size_ != expected_size ||
      target.GetLayerValue() != expected_layer) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Object guard mismatch at index %d: expected 0x%03X at "
                        "(%d,%d) size=%d layer=%d; found 0x%03X at (%d,%d) "
                        "size=%d layer=%d",
                        remove_index, expected_id, expected_x, expected_y,
                        expected_size, expected_layer, target.id_, target.x(),
                        target.y(), target.size_, target.GetLayerValue()));
  }

  // A removed stateful chest drops its own contents record; later chests in
  // the room keep theirs (PlanChestObjectEdit preserves identity by source).
  std::optional<std::vector<chest_data>> planned_chests;
  if (removes_chest) {
    auto candidate = objects;
    candidate.erase(candidate.begin() + object_vector_index);
    std::vector<std::optional<size_t>> source_indices;
    source_indices.reserve(candidate.size());
    for (size_t i = 0; i < objects.size(); ++i) {
      if (static_cast<int>(i) != object_vector_index) {
        source_indices.emplace_back(i);
      }
    }
    ASSIGN_OR_RETURN(planned_chests,
                     zelda3::PlanChestObjectEdit(objects, room.GetChests(),
                                                 candidate, source_indices));
  }

  const int object_id = target.id_;
  const int object_x = target.x();
  const int object_y = target.y();
  const int object_size = target.size_;
  const int object_layer = target.GetLayerValue();
  const auto encoded = target.EncodeObjectToBytes();
  const int object_type =
      zelda3::RoomObject::DetermineObjectType(encoded.b1, encoded.b3);

  formatter.BeginObject("Remove Object");
  formatter.AddHexField("room_id", room_id, 2);
  formatter.AddField("removed_index", remove_index);
  formatter.AddHexField("object_id", object_id, 3);
  formatter.AddField("object_name", zelda3::GetObjectName(object_id));
  formatter.AddField("object_type", object_type);
  formatter.AddField("x", object_x);
  formatter.AddField("y", object_y);
  formatter.AddField("size", object_size);
  formatter.AddField("layer", object_layer);
  formatter.AddField("objects_before", stream_object_count);
  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    formatter.AddField("manifest", *manifest_path);
    formatter.AddField("manifest_write_policy", "block");
  }
  formatter.AddField("allocator_capability",
                     layout != nullptr ? "copy_on_write" : "none");

  const absl::Status remove_status = room.RemoveObject(object_vector_index);
  if (!remove_status.ok()) {
    formatter.AddField("remove_error", std::string(remove_status.message()));
    formatter.EndObject();
    return remove_status;
  }
  if (planned_chests.has_value()) {
    formatter.AddField("chest_records_before",
                       static_cast<int>(room.GetChests().size()));
    room.GetChests() = std::move(*planned_chests);
    room.MarkChestsDirty();
    formatter.AddField("chest_records_after",
                       static_cast<int>(room.GetChests().size()));
  }
  formatter.AddField("objects_after", stream_object_count - 1);
  const bool do_write = parser.HasFlag("write");
  formatter.AddField("mode", do_write ? "write" : "dry-run");

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  if (IsNativeDungeonLayout(*rom)) {
    const auto status = SaveNativeRoomObjects(
        rom, room_id, room,
        manifest_context.has_value() ? &*manifest_context : nullptr, do_write,
        formatter);
    formatter.EndObject();
    return status;
  }

  const absl::Status preflight_status = PreflightObjectRemoval(
      *rom, room_id, object_vector_index, room,
      manifest_context.has_value() ? &*manifest_context : nullptr);
  if (!preflight_status.ok()) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error",
                       std::string(preflight_status.message()));
    formatter.EndObject();
    return preflight_status;
  }
  formatter.AddField("preflight_status", "success");

  if (do_write) {
    const absl::Status save_status = MutateAndSaveRomWithBackup(
        rom, formatter, [&room, layout]() { return room.SaveObjects(layout); });
    if (!save_status.ok()) {
      formatter.EndObject();
      return save_status;
    }
  }

  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// Chest-table writers: dungeon-set-chest-item, dungeon-prune-chest-rows
// ---------------------------------------------------------------------------

namespace {

int CountStatefulChestObjects(const zelda3::Room& room) {
  const auto& objects = room.GetTileObjects();
  int count = 0;
  for (size_t i = 0; i < objects.size(); ++i) {
    if (zelda3::ChestIndexForObject(objects, i).has_value()) {
      ++count;
    }
  }
  return count;
}

// Writes chest-table edits for the given rooms without touching any object
// stream. Native layouts commit through the staged-image path; other layouts
// preflight on a scratch copy, then apply with a backup. Both reopen every
// edited room and compare its chest records.
absl::Status SaveChestTableEdits(Rom* rom,
                                 const std::map<int, zelda3::Room>& rooms,
                                 bool do_write,
                                 resources::OutputFormatter& formatter) {
  const auto fail = [&formatter](const absl::Status& status) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error", std::string(status.message()));
    return status;
  };
  const auto lookup = [&rooms](int id) -> const zelda3::Room* {
    const auto it = rooms.find(id);
    return it == rooms.end() ? nullptr : &it->second;
  };
  const auto check = [&rooms](const std::vector<uint8_t>& image) {
    for (const auto& [id, room] : rooms) {
      RETURN_IF_ERROR(CheckReopenedRoomChests(image, id, room));
    }
    return absl::OkStatus();
  };
  if (do_write) {
    RETURN_IF_ERROR(ValidateDungeonWriteBaseline(*rom, true));
  }
  const auto plan =
      zelda3::BuildChestSavePlan(rom, zelda3::ResolveRoomCount(rom), lookup);
  if (!plan.ok())
    return fail(plan.status());
  formatter.AddField("chest_table_bytes_before",
                     static_cast<int>(plan->original_byte_length));
  auto scratch = LoadScratchRom(rom->vector(), rom);
  if (!scratch.ok())
    return fail(scratch.status());
  if (const absl::Status applied =
          zelda3::ApplyChestSavePlan(scratch->get(), *plan, lookup);
      !applied.ok())
    return fail(applied);

  if (IsNativeDungeonLayout(*rom)) {
    formatter.AddField("layout", "native");
    return CommitNativeDungeonCandidate(
        rom, rom->vector(), (*scratch)->vector(), plan->write_ranges(), nullptr,
        do_write, formatter, check);
  }
  formatter.AddField("layout", "legacy");
  if (const absl::Status reopened = check((*scratch)->vector()); !reopened.ok())
    return fail(reopened);
  formatter.AddField("preflight_status", "passed");
  if (!do_write)
    return absl::OkStatus();
  RETURN_IF_ERROR(MutateAndSaveRomWithBackup(rom, formatter, [&]() {
    return zelda3::ApplyChestSavePlan(rom, *plan, lookup);
  }));
  return check(rom->vector());
}

}  // namespace

absl::Status DungeonSetChestItemCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  int chest_index = 0;
  ASSIGN_OR_RETURN(chest_index, GetRequiredInt(parser, "index"));
  int item = 0;
  ASSIGN_OR_RETURN(item, GetRequiredHex(parser, "item"));
  if (item < 0 || item > 0xFF) {
    return absl::InvalidArgumentError("Chest receipt must be 0x00-0xFF");
  }
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));

  std::map<int, zelda3::Room> rooms;
  auto& room = rooms.emplace(room_id, zelda3::LoadRoomFromRom(rom, room_id))
                   .first->second;
  auto& chests = room.GetChests();
  if (chest_index < 0 || chest_index >= static_cast<int>(chests.size())) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Chest index %d out of range (room has %d chest records)", chest_index,
        static_cast<int>(chests.size())));
  }
  const int before = chests[chest_index].id;
  if (const auto expect = parser.GetString("expect-item"); expect.has_value()) {
    int expected = 0;
    ASSIGN_OR_RETURN(expected, GetRequiredHex(parser, "expect-item"));
    if (expected != before) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Chest item guard mismatch: expected 0x%02X, found 0x%02X", expected,
          before));
    }
  }
  const bool do_write = parser.HasFlag("write");
  formatter.BeginObject("Set Chest Item");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("chest_index", chest_index);
  formatter.AddField("big_chest", static_cast<bool>(chests[chest_index].size));
  formatter.AddField("chest_objects", CountStatefulChestObjects(room));
  formatter.AddHexField("item_before", before, 2);
  formatter.AddHexField("item_after", item, 2);
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  if (before == item) {
    formatter.AddField("changed_bytes", 0);
    formatter.EndObject();
    return absl::OkStatus();
  }
  chests[chest_index].id = static_cast<uint8_t>(item);
  room.MarkChestsDirty();
  const absl::Status status =
      SaveChestTableEdits(rom, rooms, do_write, formatter);
  formatter.EndObject();
  return status;
}

absl::Status DungeonPruneChestRowsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  const bool all = parser.HasFlag("all");
  const auto room_arg = parser.GetString("room");
  if (all == room_arg.has_value()) {
    return absl::InvalidArgumentError("Pass exactly one of --room or --all");
  }
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  std::vector<int> room_ids;
  if (all) {
    const int room_count = zelda3::ResolveRoomCount(rom);
    for (int id = 0; id < room_count; ++id)
      room_ids.push_back(id);
  } else {
    int room_id = 0;
    ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
    RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
    room_ids.push_back(room_id);
  }

  const bool do_write = parser.HasFlag("write");
  formatter.BeginObject("Prune Chest Rows");
  formatter.AddField("scope", all ? "all" : "room");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  std::map<int, zelda3::Room> rooms;
  int pruned = 0;
  formatter.BeginArray("rooms");
  for (const int id : room_ids) {
    zelda3::Room room = zelda3::LoadRoomFromRom(rom, id);
    const int objects = CountStatefulChestObjects(room);
    const int records = static_cast<int>(room.GetChests().size());
    if (records <= objects)
      continue;
    formatter.BeginObject();
    formatter.AddHexField("room_id", id, 3);
    formatter.AddField("chest_objects", objects);
    formatter.AddField("chest_records", records);
    formatter.BeginArray("pruned_items");
    for (int i = objects; i < records; ++i) {
      formatter.AddArrayItem(absl::StrFormat("0x%02X", room.GetChests()[i].id));
    }
    formatter.EndArray();
    formatter.EndObject();
    pruned += records - objects;
    room.GetChests().resize(objects);
    room.MarkChestsDirty();
    rooms.emplace(id, std::move(room));
  }
  formatter.EndArray();
  formatter.AddField("rooms_changed", static_cast<int>(rooms.size()));
  formatter.AddField("records_pruned", pruned);
  if (rooms.empty()) {
    formatter.AddField("changed_bytes", 0);
    formatter.EndObject();
    return absl::OkStatus();
  }
  const absl::Status status =
      SaveChestTableEdits(rom, rooms, do_write, formatter);
  formatter.EndObject();
  return status;
}

// ---------------------------------------------------------------------------
// dungeon-import-room-objects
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
  ASSIGN_OR_RETURN(position, GetRequiredInt(parser, "pos"));
  if (position < 0 || position > 11) {
    return absl::InvalidArgumentError("--pos must be in range 0-11");
  }

  std::string type_text;
  ASSIGN_OR_RETURN(type_text, GetRequiredString(parser, "type"));

  std::optional<StreamSaveManifestContext> manifest_context;
  ASSIGN_OR_RETURN(
      manifest_context,
      LoadStreamSaveManifestContext(parser, core::DungeonStreamType::kObjects));
  if (!manifest_context.has_value()) {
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
    ASSIGN_OR_RETURN(
        expanded_catalog,
        LoadExpandedCliCatalog(*rom, parser, &manifest_context->manifest,
                               *parser.GetString("manifest")));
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
  for (const auto& existing : room.GetDoors()) {
    if (existing.direction == direction &&
        existing.position == static_cast<uint8_t>(position)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Door slot already used: %s pos=%d holds type 0x%02X",
                          zelda3::GetDoorDirectionName(direction), position,
                          static_cast<uint8_t>(existing.type)));
    }
  }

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
// dungeon-list-pot-items
// ---------------------------------------------------------------------------

absl::Status DungeonListPotItemsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));

  return WriteDungeonPotItems(*rom, room_id, parser.HasFlag("pair-liftables"),
                              "Dungeon Pot Items", formatter);
}

absl::Status WriteDungeonPotItems(Rom& rom, int room_id, bool pair_liftables,
                                  const std::string& section,
                                  resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const auto stream,
                   ResolveRuntimePotItemStream(&rom, room_id));
  std::optional<LiftablePairing> pairing;
  if (pair_liftables) {
    pairing = PairLiftables(&rom, room_id, stream.entries);
  }

  formatter.BeginObject(section);
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddHexField("pointer_slot_pc", stream.pointer_slot_pc, 6);
  formatter.AddHexField("stream_pc", stream.stream_pc, 6);
  formatter.AddHexField("stream_end_pc", stream.stream_end_pc, 6);
  formatter.AddField("item_count", static_cast<int>(stream.entries.size()));
  formatter.BeginArray("items");
  for (const PotItemEntryView& entry : stream.entries) {
    formatter.BeginObject();
    formatter.AddField("index", entry.index);
    formatter.AddHexField("position", entry.item.position, 4);
    formatter.AddField("tile_x", entry.item.GetTileX());
    formatter.AddField("tile_y", entry.item.GetTileY());
    formatter.AddHexField("item_id", entry.item.item, 2);
    formatter.AddHexField("item_pc", entry.item_pc, 6);
    formatter.AddHexField("item_snes", PcToSnes(entry.item_pc), 6);
    if (pairing) {
      formatter.AddField("plane", PotWordPlane(entry.item.position));
      formatter.AddField("pixel_x", entry.item.GetPixelX());
      formatter.AddField("pixel_y", entry.item.GetPixelY());
      formatter.AddField("pair_status", pairing->item_status[entry.index]);
      const int slot = pairing->item_slot[entry.index];
      if (slot >= 0) {
        formatter.AddField("liftable_slot", slot);
        if (pairing->slot_hooked[slot]) {
          formatter.AddField("liftable_routine_hooked", true);
        }
      }
      if (pairing->item_unmodeled[entry.index] >= 0) {
        formatter.AddField("unmodeled_object_index",
                           pairing->item_unmodeled[entry.index]);
      }
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  if (pairing) {
    int paired = 0;
    int without_drop = 0;
    int hooked = 0;
    for (const std::string& status : pairing->item_status) {
      paired += status == "paired";
    }
    formatter.BeginObject("liftables");
    formatter.AddField("model",
                       "vanilla Underworld_LoadRoom replay ($0500 type, $0540 "
                       "position), new-file load state");
    formatter.AddField(
        "units",
        "tile_x/tile_y: 8-pixel tiles of the 64x64 room tilemap; "
        "object_x/object_y: object grid (8-pixel tiles); position: $0540 "
        "tilemap byte index, bit 13 = lower plane (COLMAPB)");
    formatter.AddField("object_index_domain", "decoded_room_objects");
    formatter.BeginArray("slots");
    for (size_t i = 0; i < pairing->slots.size(); ++i) {
      const zelda3::ManipulableSlot& slot = pairing->slots[i];
      const zelda3::RoomObject& object = pairing->objects[slot.object_index];
      formatter.BeginObject();
      formatter.AddField("slot", slot.slot);
      formatter.AddHexField("attribute", 0x70 + slot.slot, 2);
      formatter.AddField("reachable", slot.slot < kLiftableAttributeSlots);
      formatter.AddField("kind", ManipulableKind(slot.type));
      formatter.AddHexField("type", slot.type, 4);
      formatter.AddHexField("position", slot.position, 4);
      formatter.AddField("plane", PotWordPlane(slot.position));
      formatter.AddField("tile_x", (slot.position >> 1) & 63);
      formatter.AddField("tile_y", (slot.position >> 7) & 63);
      formatter.AddField("object_index", static_cast<int>(slot.object_index));
      if (zelda3::UsesRoomObjectStream(object)) {
        formatter.AddField("object_source", "room_object_stream");
      } else {
        formatter.AddField("object_source", "pushable_block_table");
        formatter.AddField("global_block_index", object.block_load_order());
      }
      formatter.AddHexField("object_id", static_cast<uint16_t>(object.id_), 3);
      formatter.AddField("object_x", static_cast<int>(object.x()));
      formatter.AddField("object_y", static_cast<int>(object.y()));
      formatter.AddField("object_list", object.GetLayerValue());
      if (pairing->slot_routine[i]) {
        formatter.AddField("draw_routine",
                           pairing->slot_hooked[i] ? "hooked" : "vanilla");
        formatter.AddHexField("routine", *pairing->slot_routine[i], 6);
        hooked += pairing->slot_hooked[i];
      } else {
        formatter.AddField("draw_routine", "pushable_block_table");
      }
      const int anchor = pairing->anchor[i];
      if (anchor >= 0 && anchor != static_cast<int>(i)) {
        formatter.AddField("anchor_slot", anchor);
      } else if (anchor == static_cast<int>(i)) {
        const int drop = pairing->slot_drop[i];
        formatter.AddField("drop", drop >= 0 ? "paired" : "no_drop_row");
        if (drop >= 0) {
          formatter.AddField("drop_index", drop);
        } else {
          ++without_drop;
        }
      }
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.AddField("paired_drops", paired);
    formatter.AddField("unpaired_drops",
                       static_cast<int>(stream.entries.size()) - paired);
    formatter.AddField("liftables_without_drop", without_drop);
    formatter.AddField("hooked_slots", hooked);
    formatter.BeginArray("unmodeled_objects");
    for (size_t u = 0; u < pairing->unmodeled_objects.size(); ++u) {
      const size_t index = pairing->unmodeled_objects[u];
      const zelda3::RoomObject& object = pairing->objects[index];
      const zelda3::ObjectDrawCode& code = pairing->unmodeled_code[u];
      formatter.BeginObject();
      formatter.AddField("object_index", static_cast<int>(index));
      formatter.AddHexField("object_id", static_cast<uint16_t>(object.id_), 3);
      formatter.AddField("object_x", static_cast<int>(object.x()));
      formatter.AddField("object_y", static_cast<int>(object.y()));
      formatter.AddField("object_list", object.GetLayerValue());
      formatter.AddHexField("routine", code.routine_start, 6);
      formatter.AddHexField("jump_target", code.jump_target, 6);
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-set-pot-item
// ---------------------------------------------------------------------------

absl::Status DungeonSetPotItemCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  int room_id = 0;
  int index = 0;
  int expected_position = 0;
  int expected_item = 0;
  int new_item = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  ASSIGN_OR_RETURN(index, GetRequiredInt(parser, "index"));
  ASSIGN_OR_RETURN(expected_position,
                   GetRequiredHex(parser, "expect-position"));
  ASSIGN_OR_RETURN(expected_item, GetRequiredHex(parser, "expect-item"));
  ASSIGN_OR_RETURN(new_item, GetRequiredHex(parser, "item"));
  if (expected_position < 0 || expected_position > 0xFFFF) {
    return absl::InvalidArgumentError(
        "--expect-position must be in range 0x0000-0xFFFF");
  }
  if (expected_item < 0 || expected_item > 0xFF) {
    return absl::InvalidArgumentError(
        "--expect-item must be in range 0x00-0xFF");
  }
  if (new_item < 0 || new_item > 0xFF) {
    return absl::InvalidArgumentError("--item must be in range 0x00-0xFF");
  }

  PotItemManifestContext manifest_context;
  ASSIGN_OR_RETURN(manifest_context, LoadPotItemManifestContext(parser));
  PotItemTarget target;
  ASSIGN_OR_RETURN(target,
                   ResolvePotItemTarget(rom, room_id, index, manifest_context));
  if (target.entry.item.position != expected_position ||
      target.entry.item.item != expected_item) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item compare-and-swap failed at index %d: expected "
        "position/item 0x%04X/0x%02X, found 0x%04X/0x%02X",
        index, expected_position, expected_item, target.entry.item.position,
        target.entry.item.item));
  }
  int new_position = expected_position;
  if (parser.GetString("new-position").has_value() ||
      parser.HasFlag("new-position")) {
    ASSIGN_OR_RETURN(new_position, GetRequiredHex(parser, "new-position"));
    if (new_position < 0 || new_position >= 0xFFFF) {
      return absl::InvalidArgumentError(
          "--new-position must be in range 0x0000-0xFFFE");
    }
    const auto encoded = zelda3::EncodePotItemPosition(
        zelda3::PotItemPixelX(static_cast<uint16_t>(new_position)),
        zelda3::PotItemPixelY(static_cast<uint16_t>(new_position)),
        target.entry.item.position);
    if (!encoded.has_value() || *encoded != new_position) {
      return absl::InvalidArgumentError(
          "--new-position must preserve the pot item's layer/control bits");
    }
  }
  const bool move_position = new_position != expected_position;
  if (new_item == expected_item && !move_position) {
    return absl::InvalidArgumentError(
        "Pot-item edit must change its position or item");
  }
  if (move_position) {
    ASSIGN_OR_RETURN(const auto stream,
                     ResolveRuntimePotItemStream(rom, room_id));
    for (const auto& entry : stream.entries) {
      // RevealPotItem ignores bit15, but layer/control bits remain meaningful.
      if (entry.index != index &&
          (entry.item.position & 0x7FFF) == (new_position & 0x7FFF)) {
        return absl::FailedPreconditionError(
            "Pot-item destination is occupied by another item row");
      }
    }
  }
  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  const bool native = IsNativeDungeonLayout(*rom);
  const uint32_t write_begin =
      native || move_position ? target.entry.entry_pc : target.entry.item_pc;
  const uint32_t write_end = target.entry.item_pc + 1u;
  const auto conflicts = manifest_context.manifest.AnalyzePcWriteRanges(
      {{write_begin, write_end}});
  if (!conflicts.empty()) {
    return absl::PermissionDeniedError(
        "Pot-item row conflicts with Hack Manifest");
  }

  const bool do_write = parser.HasFlag("write");
  if (do_write && rom->filename().empty()) {
    return absl::FailedPreconditionError("Write mode requires a ROM filename");
  }

  formatter.BeginObject("Set Pot Item");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("index", index);
  formatter.AddHexField("position", target.entry.item.position, 4);
  formatter.AddField("tile_x", target.entry.item.GetTileX());
  formatter.AddField("tile_y", target.entry.item.GetTileY());
  formatter.AddHexField("new_position", new_position, 4);
  formatter.AddHexField("entry_pc", target.entry.entry_pc, 6);
  formatter.AddHexField("old_item", expected_item, 2);
  formatter.AddHexField("new_item", new_item, 2);
  formatter.AddHexField("pointer_slot_pc", target.pointer_slot_pc, 6);
  formatter.AddHexField("stream_pc", target.stream_pc, 6);
  formatter.AddHexField("stream_end_pc", target.stream_end_pc, 6);
  formatter.AddHexField("item_pc", target.entry.item_pc, 6);
  formatter.AddHexField("item_snes", PcToSnes(target.entry.item_pc), 6);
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
      [&target, new_item,
       new_position](const PotItemTarget& readback) -> absl::Status {
    if (readback.entry.index != target.entry.index ||
        readback.entry.entry_pc != target.entry.entry_pc ||
        readback.entry.item_pc != target.entry.item_pc ||
        readback.entry.item.position != new_position ||
        readback.entry.item.item != new_item ||
        readback.stream_pc != target.stream_pc ||
        readback.stream_end_pc != target.stream_end_pc) {
      return absl::DataLossError(
          "Pot-item readback does not match the requested change");
    }
    return absl::OkStatus();
  };

  const std::vector<uint8_t> before = rom->vector();
  auto candidate = before;
  candidate[target.entry.entry_pc] = static_cast<uint8_t>(new_position);
  candidate[target.entry.entry_pc + 1u] =
      static_cast<uint8_t>(new_position >> 8);
  candidate[target.entry.item_pc] = static_cast<uint8_t>(new_item);
  if (native) {
    formatter.AddField("layout", "native");
    const auto status = CommitNativeDungeonCandidate(
        rom, before, std::move(candidate), {{write_begin, write_end}},
        &manifest_context.manifest, do_write, formatter,
        [&](const std::vector<uint8_t>& image) -> absl::Status {
          ASSIGN_OR_RETURN(auto reopened, LoadScratchRom(image));
          ASSIGN_OR_RETURN(const auto readback,
                           ResolvePotItemTarget(reopened.get(), room_id, index,
                                                manifest_context));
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
  const absl::Status allow_status =
      write_fence.Allow(write_begin, write_end, "dungeon pot item");
  if (!allow_status.ok()) {
    return finish_error(allow_status, "write_error");
  }

  ScopedRomTransaction transaction(*rom);
  {
    rom::ScopedWriteFence write_scope(rom, &write_fence);
    if (move_position) {
      const auto position_status =
          rom->WriteWord(static_cast<int>(target.entry.entry_pc),
                         static_cast<uint16_t>(new_position));
      if (!position_status.ok()) {
        return finish_error(position_status, "write_error");
      }
    }
    const absl::Status write_status = rom->WriteByte(
        static_cast<int>(target.entry.item_pc), static_cast<uint8_t>(new_item));
    if (!write_status.ok()) {
      return finish_error(write_status, "write_error");
    }
  }

  if (rom->size() != before.size()) {
    return finish_error(
        absl::DataLossError("Pot-item edit unexpectedly resized the ROM"),
        "write_error");
  }
  if (rom->vector() != candidate) {
    return finish_error(
        absl::DataLossError(
            "Pot-item edit differs from the exact row candidate"),
        "write_error");
  }

  auto memory_readback =
      ResolvePotItemTarget(rom, room_id, index, manifest_context);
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
  if (move_position) {
    Rom disk;
    const auto reopen_status = disk.LoadFromFile(rom->filename());
    if (!reopen_status.ok()) {
      return finish_error(reopen_status, "readback_error");
    }
    if (disk.vector() != rom->vector()) {
      return finish_error(absl::DataLossError("Saved pot-item ROM differs"),
                          "readback_error");
    }
    const auto disk_target =
        ResolvePotItemTarget(&disk, room_id, index, manifest_context);
    if (!disk_target.ok()) {
      return finish_error(disk_target.status(), "readback_error");
    }
    const auto disk_verify = verify_readback(*disk_target);
    if (!disk_verify.ok()) {
      return finish_error(disk_verify, "readback_error");
    }
    formatter.AddField("verified_reload", true);
  }
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-append-pot-item
// ---------------------------------------------------------------------------

absl::Status DungeonAppendPotItemCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  int room_id = 0;
  int tile_x = 0;
  int tile_y = 0;
  int item = 0;
  int expect_count = 0;
  ASSIGN_OR_RETURN(room_id, GetRequiredHex(parser, "room"));
  RETURN_IF_ERROR(ValidateRoomId(room_id, rom));
  ASSIGN_OR_RETURN(tile_x, GetRequiredInt(parser, "x"));
  ASSIGN_OR_RETURN(tile_y, GetRequiredInt(parser, "y"));
  ASSIGN_OR_RETURN(item, GetRequiredHex(parser, "item"));
  ASSIGN_OR_RETURN(expect_count, GetRequiredInt(parser, "expect-count"));
  std::string expect_stream_sha256;
  ASSIGN_OR_RETURN(expect_stream_sha256,
                   GetRequiredString(parser, "expect-stream-sha256"));
  if (tile_x < 0 || tile_x > 63 || tile_y < 0 || tile_y > 63) {
    return absl::InvalidArgumentError(
        "Pot-item tile coordinates must be in range 0-63");
  }
  if (item < 0 || item > 0xFF) {
    return absl::InvalidArgumentError("--item must be in range 0x00-0xFF");
  }
  if (expect_count < 0) {
    return absl::InvalidArgumentError("--expect-count must be non-negative");
  }
  const auto encoded_position =
      zelda3::EncodePotItemPosition(tile_x * 8, tile_y * 8);
  if (!encoded_position.has_value()) {
    return absl::InvalidArgumentError(
        "Unable to encode pot-item position from tile coordinates");
  }

  AppendPotItemContext context;
  ASSIGN_OR_RETURN(context, PrepareAppendPotItemContext(rom, room_id, parser));
  if (static_cast<int>(context.runtime.entries.size()) != expect_count) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item count compare-and-swap failed: expected %d, found %d",
        expect_count, static_cast<int>(context.runtime.entries.size())));
  }
  const std::string actual_stream_sha256 =
      HashEncodedStream(context.record->encoded_stream);
  if (actual_stream_sha256 != expect_stream_sha256) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Pot-item stream sha256 compare-and-swap failed: expected %s, found %s",
        expect_stream_sha256, actual_stream_sha256));
  }
  for (const auto& entry : context.runtime.entries) {
    if ((entry.item.position & 0x7FFF) == (*encoded_position & 0x7FFF)) {
      return absl::FailedPreconditionError(
          "Pot-item destination is occupied by another item row");
    }
  }

  std::vector<uint8_t> encoded = context.record->encoded_stream;
  if (encoded.size() < 2 || encoded[encoded.size() - 2] != 0xFF ||
      encoded[encoded.size() - 1] != 0xFF) {
    return absl::DataLossError(
        "Selected pot-item stream is missing its 0xFFFF terminator");
  }
  encoded.pop_back();
  encoded.pop_back();
  encoded.push_back(static_cast<uint8_t>(*encoded_position));
  encoded.push_back(static_cast<uint8_t>(*encoded_position >> 8));
  encoded.push_back(static_cast<uint8_t>(item));
  encoded.push_back(0xFF);
  encoded.push_back(0xFF);

  ASSIGN_OR_RETURN(
      const auto plan,
      zelda3::PlanDungeonStreamWrites(
          context.inventory, {{static_cast<uint32_t>(room_id), encoded}}));
  if (plan.payload_writes.size() != 1 || plan.pointer_writes.size() != 1) {
    return absl::DataLossError(
        "Pot-item append plan did not produce one payload and one pointer "
        "write");
  }
  if (context.aliased &&
      plan.payload_writes[0].address == context.record->data_pc) {
    return absl::FailedPreconditionError(
        "Refusing in-place append onto a shared pot-item stream");
  }
  const auto ranges = RangesFromDungeonStreamPlan(plan);
  const auto conflicts =
      context.manifest_context.manifest.AnalyzePcWriteRanges(ranges);
  if (!conflicts.empty()) {
    return absl::PermissionDeniedError(
        "Pot-item append conflicts with Hack Manifest");
  }

  RETURN_IF_ERROR(RefuseInvalidDungeonLayout(*rom));
  const bool do_write = parser.HasFlag("write");
  if (do_write && rom->filename().empty()) {
    return absl::FailedPreconditionError("Write mode requires a ROM filename");
  }

  const std::vector<uint8_t> baseline = rom->vector();
  auto candidate = baseline;
  RETURN_IF_ERROR(zelda3::StageDungeonStreamWritePlan(*rom, plan, candidate));

  // Shared empty terminator must stay byte-identical for every alias peer.
  if (context.aliased) {
    for (uint32_t pc = context.record->data_pc;
         pc < context.record->logical_end_pc; ++pc) {
      if (candidate[pc] != baseline[pc]) {
        return absl::FailedPreconditionError(
            "Pot-item append mutated the shared empty stream target");
      }
    }
  }

  const uint32_t planned_pc = plan.payload_writes[0].address;
  const auto verify_readback =
      [&](const std::vector<uint8_t>& image) -> absl::Status {
    ASSIGN_OR_RETURN(auto scratch, LoadScratchRom(image));
    ASSIGN_OR_RETURN(const auto runtime,
                     ResolveRuntimePotItemStream(scratch.get(), room_id));
    if (runtime.stream_pc != planned_pc ||
        runtime.entries.size() != static_cast<size_t>(expect_count) + 1u) {
      return absl::DataLossError(
          "Pot-item append readback count/pointer mismatch");
    }
    const auto& added = runtime.entries.back();
    if (added.item.position != *encoded_position || added.item.item != item) {
      return absl::DataLossError(
          "Pot-item append readback does not match the requested row");
    }
    if (context.aliased) {
      for (const auto& alias : context.inventory.aliases) {
        if (!ContainsRoomId(alias.room_ids, room_id)) {
          continue;
        }
        for (const uint32_t peer : alias.room_ids) {
          if (peer == static_cast<uint32_t>(room_id)) {
            continue;
          }
          ASSIGN_OR_RETURN(const auto peer_runtime,
                           ResolveRuntimePotItemStream(scratch.get(),
                                                       static_cast<int>(peer)));
          if (peer_runtime.stream_pc != context.record->data_pc ||
              !peer_runtime.entries.empty()) {
            return absl::DataLossError(
                "Pot-item append disturbed an aliased peer room");
          }
        }
      }
    }
    return absl::OkStatus();
  };

  formatter.BeginObject("Append Pot Item");
  formatter.AddHexField("room_id", room_id, 3);
  formatter.AddField("x", tile_x);
  formatter.AddField("y", tile_y);
  formatter.AddHexField("position", *encoded_position, 4);
  formatter.AddHexField("item", item, 2);
  formatter.AddField("expect_count", expect_count);
  formatter.AddField("entries_after", expect_count + 1);
  formatter.AddField("source_stream_sha256", actual_stream_sha256);
  formatter.AddHexField("source_stream_pc", context.record->data_pc, 6);
  formatter.AddHexField("planned_stream_pc", planned_pc, 6);
  formatter.AddHexField("pointer_slot_pc", context.runtime.pointer_slot_pc, 6);
  formatter.AddField("stream_alias_status",
                     context.aliased ? "exact_alias" : "unique");
  formatter.AddField("alias_room_count",
                     static_cast<int>(context.alias_room_count));
  formatter.AddField("storage_strategy", "copy_on_write");
  formatter.AddField("planned_stream_bytes", static_cast<int>(encoded.size()));
  formatter.AddField("manifest", *parser.GetString("manifest"));
  formatter.AddField("manifest_write_policy", "block");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("allocator_capability", "copy_on_write");

  if (IsNativeDungeonLayout(*rom)) {
    const auto status =
        CommitNativeDungeonCandidate(rom, baseline, std::move(candidate),
                                     ranges, &context.manifest_context.manifest,
                                     do_write, formatter, verify_readback);
    formatter.AddField("layout", "native");
    formatter.AddField("status", status.ok() ? "success" : "error");
    formatter.EndObject();
    return status;
  }

  formatter.AddField("layout", "legacy");
  const absl::Status preview = verify_readback(candidate);
  if (!preview.ok()) {
    formatter.AddField("preflight_status", "failed");
    formatter.AddField("preflight_error", std::string(preview.message()));
    formatter.AddField("status", "error");
    formatter.EndObject();
    return preview;
  }
  formatter.AddField("preflight_status", "passed");
  formatter.BeginArray("write_ranges");
  for (const auto& [begin, end] : ranges) {
    formatter.BeginObject();
    formatter.AddHexField("begin", begin, 6);
    formatter.AddHexField("end", end, 6);
    formatter.EndObject();
  }
  formatter.EndArray();
  if (!do_write) {
    formatter.AddField("write_status", "not_requested");
    formatter.AddField("save_status", "not_requested");
    formatter.AddField("status", "success");
    formatter.EndObject();
    return absl::OkStatus();
  }

  const absl::Status write_status =
      MutateAndSaveRomWithBackup(rom, formatter, [&]() {
        RETURN_IF_ERROR(zelda3::ApplyDungeonStreamWritePlan(rom, plan));
        return verify_readback(rom->vector());
      });
  if (!write_status.ok()) {
    formatter.AddField("status", "error");
    formatter.EndObject();
    return write_status;
  }
  Rom disk;
  RETURN_IF_ERROR(disk.LoadFromFile(rom->filename()));
  RETURN_IF_ERROR(verify_readback(disk.vector()));
  formatter.AddField("verified_reload", true);
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

// ---------------------------------------------------------------------------
// dungeon-set-collision-tile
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

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
