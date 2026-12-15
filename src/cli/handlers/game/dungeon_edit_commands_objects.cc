#include "cli/handlers/game/dungeon_edit_commands_internal.h"

namespace yaze {
namespace cli {
namespace handlers {

using namespace dungeon_edit_internal;

namespace {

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
  // ApplyChestSavePlan clears chests_dirty on the rooms returned by lookup.
  // Preflight against independent move-only scratch rooms (copying chest
  // records and dirty state) so legacy in-place writes still see dirty rooms.
  std::map<int, zelda3::Room> scratch_rooms;
  for (const auto& [id, room] : rooms) {
    zelda3::Room scratch_room(id, scratch->get());
    scratch_room.GetChests() = room.GetChests();
    if (room.chests_dirty()) {
      scratch_room.MarkChestsDirty();
    }
    scratch_rooms.emplace(id, std::move(scratch_room));
  }
  const auto scratch_lookup = [&scratch_rooms](int id) -> const zelda3::Room* {
    const auto it = scratch_rooms.find(id);
    return it == scratch_rooms.end() ? nullptr : &it->second;
  };
  if (const absl::Status applied =
          zelda3::ApplyChestSavePlan(scratch->get(), *plan, scratch_lookup);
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

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
