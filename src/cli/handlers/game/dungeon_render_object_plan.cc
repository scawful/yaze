#include "cli/handlers/game/dungeon_render_object_plan.h"

#include "zelda3/dungeon/room_pattern.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "cli/handlers/game/dungeon_expanded_commands.h"
#include "cli/service/resources/command_context.h"
#include "core/dungeon_stream_layout_adapter.h"
#include "core/hack_manifest.h"
#include "core/source_artifact_publisher.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::cli::handlers {
namespace {

using Json = nlohmann::json;
// (id, x, y, size, list, expanded_id, expanded_flags). The expanded fields are
// zero for ordinary objects, so $F7 records compare by catalog id and flags.
using ObjectKey = std::tuple<int, int, int, int, int, int, int>;
using CatalogProvider =
    std::function<absl::StatusOr<const zelda3::ExpandedEntityCatalog*>()>;

std::string HashBytes(const std::vector<uint8_t>& bytes) {
  return core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

absl::Status CheckKeys(const Json& value,
                       std::initializer_list<const char*> required,
                       std::initializer_list<const char*> optional = {}) {
  if (!value.is_object()) {
    return absl::InvalidArgumentError(
        "Object plan entries must be JSON objects");
  }
  for (const char* key : required) {
    if (!value.contains(key)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Object plan is missing '%s'", key));
    }
  }
  for (const auto& item : value.items()) {
    const std::string& key = item.key();
    if (std::none_of(required.begin(), required.end(),
                     [&key](const char* name) { return key == name; }) &&
        std::none_of(optional.begin(), optional.end(),
                     [&key](const char* name) { return key == name; })) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Unknown object-plan field '%s'", key));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<int> Integer(const Json& object, const char* key, int maximum) {
  const auto& value = object.at(key);
  if (!value.is_number_integer()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Object-plan '%s' must be a JSON integer", key));
  }
  if (value.is_number_unsigned() &&
      value.get<uint64_t>() > static_cast<uint64_t>(maximum)) {
    return absl::OutOfRangeError(
        absl::StrFormat("Object-plan '%s' out of range", key));
  }
  const int64_t number = value.get<int64_t>();
  if (number < 0 || number > maximum) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Object-plan '%s' must be between 0 and %d", key, maximum));
  }
  return static_cast<int>(number);
}

ObjectKey Key(const zelda3::RoomObject& object) {
  return {object.id_,
          object.x(),
          object.y(),
          object.size(),
          object.GetLayerValue(),
          object.is_expanded_ ? object.expanded_id_ : 0,
          object.is_expanded_ ? object.expanded_flags_ : 0};
}

// A JSON id may be a hex/slug string or a plain integer.
absl::StatusOr<std::string> TokenText(const Json& value, const char* key) {
  if (value.is_string()) {
    return value.get<std::string>();
  }
  if (value.is_number_unsigned() || value.is_number_integer()) {
    return absl::StrFormat("0x%X", value.get<int64_t>());
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "Object-plan '%s' must be a string or JSON integer", key));
}

// {"expanded": <slug|hex>, "x", "y", "list", optional "param" (name|int
// 0..15) and "flags" (0..15)}: one 5-byte $F7 record. The id must be compiled
// into the ROM's OOSO table.
absl::StatusOr<zelda3::RoomObject> ParseExpandedObject(
    const Json& value, const CatalogProvider& catalog_provider,
    bool require_compiled_in_rom = true) {
  RETURN_IF_ERROR(
      CheckKeys(value, {"expanded", "x", "y", "list"}, {"param", "flags"}));
  ASSIGN_OR_RETURN(const int x, Integer(value, "x", 62));
  ASSIGN_OR_RETURN(const int y, Integer(value, "y", 63));
  ASSIGN_OR_RETURN(const int list, Integer(value, "list", 2));
  ASSIGN_OR_RETURN(const std::string token,
                   TokenText(value.at("expanded"), "expanded"));
  ASSIGN_OR_RETURN(const auto* catalog, catalog_provider());
  ASSIGN_OR_RETURN(
      const uint16_t expanded_id,
      ResolveExpandedObjectId(*catalog, token, require_compiled_in_rom));
  const zelda3::ExpandedObjectDef* def = catalog->FindObject(expanded_id);
  int param = def->default_param;
  if (value.contains("param")) {
    ASSIGN_OR_RETURN(const std::string param_text,
                     TokenText(value.at("param"), "param"));
    ASSIGN_OR_RETURN(const uint8_t resolved,
                     ResolveExpandedParam(*def, param_text));
    param = resolved;
  }
  int flags = 0;
  if (value.contains("flags")) {
    ASSIGN_OR_RETURN(flags, Integer(value, "flags", 15));
  }
  auto object = zelda3::RoomObject::MakeExpanded(
      expanded_id, static_cast<uint8_t>(x), static_cast<uint8_t>(y),
      static_cast<uint8_t>(param), static_cast<uint8_t>(flags),
      static_cast<uint8_t>(list));
  RETURN_IF_ERROR(zelda3::ValidateRoomObjectStreamEntryForSave(object));
  return object;
}

absl::StatusOr<zelda3::RoomObject> ParseObject(
    const Json& value, const CatalogProvider& catalog_provider,
    bool require_compiled_in_rom = true) {
  if (value.is_object() && value.contains("expanded")) {
    return ParseExpandedObject(value, catalog_provider,
                               require_compiled_in_rom);
  }
  RETURN_IF_ERROR(CheckKeys(value, {"id", "x", "y", "size", "list"}));
  ASSIGN_OR_RETURN(const int id, Integer(value, "id", 0xFFF));
  ASSIGN_OR_RETURN(const int x, Integer(value, "x", 63));
  ASSIGN_OR_RETURN(const int y, Integer(value, "y", 63));
  ASSIGN_OR_RETURN(const int size, Integer(value, "size", 255));
  ASSIGN_OR_RETURN(const int list, Integer(value, "list", 2));
  zelda3::RoomObject object(id, x, y, size, list);
  RETURN_IF_ERROR(zelda3::ValidateRoomObjectStreamEntryForSave(object));
  return object;
}

auto Lists(const zelda3::Room& room) {
  std::array<std::vector<ObjectKey>, 3> lists;
  for (const auto& object : room.GetTileObjects()) {
    lists.at(object.GetLayerValue()).push_back(Key(object));
  }
  return lists;
}

auto Doors(const zelda3::Room& room) {
  std::vector<std::pair<uint8_t, uint8_t>> doors;
  for (const auto& door : room.GetDoors()) {
    doors.emplace_back(door.byte1, door.byte2);
  }
  return doors;
}

absl::StatusOr<std::unique_ptr<Rom>> DetachedRom(
    const std::vector<uint8_t>& image) {
  auto rom = std::make_unique<Rom>();
  Rom::LoadOptions options;
  options.strip_header = false;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(rom->LoadFromData(image, options));
  return rom;
}

}  // namespace

absl::StatusOr<Json> LoadDungeonObjectPlanFile(
    const std::filesystem::path& path) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (error) {
    return absl::InvalidArgumentError("Cannot read --object-plan file");
  }
  if (size > 1024 * 1024) {
    return absl::ResourceExhaustedError("--object-plan exceeds one MiB");
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::InvalidArgumentError("Cannot open --object-plan file");
  }
  const std::string bytes{std::istreambuf_iterator<char>(input), {}};
  auto plan = Json::parse(bytes, nullptr, false);
  if (input.bad() || plan.is_discarded()) {
    return absl::InvalidArgumentError("--object-plan is not valid JSON");
  }
  return plan;
}

namespace {

absl::StatusOr<DungeonRenderObjectPreview> StageDungeonRenderObjectPlanImpl(
    const Rom& source, int room_id, const Json& plan,
    const core::HackManifest* manifest, bool allow_compiled_preview) {
  const int room_count = source.is_loaded()
                             ? zelda3::ResolveRoomCount(source.vector())
                             : zelda3::kNumberOfRooms;
  if (!source.is_loaded() || room_id < 0 || room_id >= room_count) {
    return absl::InvalidArgumentError(
        "Object plan requires a loaded ROM and valid room");
  }
  RETURN_IF_ERROR(CheckKeys(plan, {"version", "room", "rom_sha256", "edits"},
                            {"object_stream_sha256"}));
  ASSIGN_OR_RETURN(const int version, Integer(plan, "version", 1));
  ASSIGN_OR_RETURN(const int plan_room, Integer(plan, "room", room_count - 1));
  if (version != 1 || plan_room != room_id) {
    return absl::FailedPreconditionError(
        "Object-plan version or room does not match invocation");
  }
  if (!plan["rom_sha256"].is_string() ||
      plan["rom_sha256"].get<std::string>() != HashBytes(source.vector())) {
    return absl::FailedPreconditionError(
        "Object-plan ROM SHA-256 preimage differs");
  }
  if (!plan["edits"].is_array() || plan["edits"].size() > 4096) {
    return absl::InvalidArgumentError(
        "Object-plan edits must be an array of at most 4096 entries");
  }
  // The editable project may supply the five-byte $F7 catalog before the
  // compiled table exists. Keep that interpretation across both reads.
  const auto* active_catalog = zelda3::ExpandedEntityCatalog::ActiveCatalog();
  const bool expanded_records =
      zelda3::RomHasExpandedObjectTable(source.vector()) ||
      (active_catalog != nullptr && !active_catalog->objects().empty());
  bool compiled_read_only = false;
  zelda3::DungeonStreamRecord stream;
  if (allow_compiled_preview) {
    auto editable =
        zelda3::ReadDungeonObjectStream(source, room_id, expanded_records);
    if (editable.ok()) {
      stream = std::move(*editable);
    } else if (zelda3::HasCompiledRoomObjectHook(source.vector())) {
      ASSIGN_OR_RETURN(stream, zelda3::InspectDungeonObjectStream(
                                   source, room_id, expanded_records));
      compiled_read_only = true;
    } else {
      return editable.status();
    }
  } else {
    auto editable =
        zelda3::ReadDungeonObjectStream(source, room_id, expanded_records);
    if (editable.ok()) {
      stream = std::move(*editable);
    } else if (room_id >= zelda3::kMaxOosrV1DungeonRooms &&
               room_id < zelda3::ResolveRoomCount(&source)) {
      stream.room_id = static_cast<uint32_t>(room_id);
      stream.encoded_stream = {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
      stream.valid = true;
    } else {
      return editable.status();
    }
  }
  const auto stream_hash = HashBytes(stream.encoded_stream);
  if (plan.contains("object_stream_sha256") &&
      (!plan["object_stream_sha256"].is_string() ||
       plan["object_stream_sha256"].get<std::string>() != stream_hash)) {
    return absl::FailedPreconditionError(
        "Object-plan stream SHA-256 preimage differs");
  }
  // $F7 plan entries resolve against the active catalog (callers install one
  // with a JSON overlay) or, failing that, the tables compiled into the ROM.
  std::optional<zelda3::ExpandedEntityCatalog> rom_catalog;
  const CatalogProvider catalog_provider =
      [&]() -> absl::StatusOr<const zelda3::ExpandedEntityCatalog*> {
    if (const auto* active = zelda3::ExpandedEntityCatalog::ActiveCatalog()) {
      return active;
    }
    if (!rom_catalog.has_value()) {
      zelda3::ExpandedEntityCatalog loaded;
      RETURN_IF_ERROR(loaded.LoadFromRom(source, manifest));
      rom_catalog = std::move(loaded);
    }
    return &*rom_catalog;
  };
  ASSIGN_OR_RETURN(auto scratch, DetachedRom(source.vector()));
  auto room = std::make_unique<zelda3::Room>(
      zelda3::LoadRoomFromRom(scratch.get(), room_id, active_catalog));
  // Stream indices exclude pot-table/special objects, exactly as describe-room.
  room->LoadObjects();
  const auto original_objects = room->GetTileObjects();
  const auto original_doors = Doors(*room);
  const bool original_marker = room->door_marker();
  std::map<int, std::optional<zelda3::RoomObject>, std::greater<int>> indexed;
  std::vector<zelda3::RoomObject> appended;
  auto check_floor = [&](const Json& edit,
                         const zelda3::RoomObject& object) -> absl::Status {
    if (edit.contains("layout_intent")) {
      const auto& reason = edit["layout_intent"];
      if (!reason.is_string() ||
          reason.get_ref<const std::string&>().find_first_not_of(" \t\r\n") ==
              std::string::npos)
        return absl::InvalidArgumentError(
            "layout_intent needs a written reason");
      return absl::OkStatus();
    }
    return zelda3::CheckFloorLayout(*scratch, room_id, room->layout_id(),
                                    object);
  };
  for (const auto& edit : plan["edits"]) {
    if (!edit.is_object() || !edit.contains("op") || !edit["op"].is_string()) {
      return absl::InvalidArgumentError("Object edit requires a string 'op'");
    }
    const std::string op = edit["op"].get<std::string>();
    if (op == "append") {
      RETURN_IF_ERROR(CheckKeys(edit, {"op", "object"}, {"layout_intent"}));
      ASSIGN_OR_RETURN(auto object,
                       ParseObject(edit["object"], catalog_provider));
      RETURN_IF_ERROR(check_floor(edit, object));
      appended.push_back(std::move(object));
      continue;
    }
    if (op != "replace" && op != "remove") {
      return absl::InvalidArgumentError(
          "Object-plan op must be append, replace or remove");
    }
    if (op == "replace") {
      RETURN_IF_ERROR(CheckKeys(edit, {"op", "index", "before", "object"},
                                {"layout_intent"}));
    } else {
      RETURN_IF_ERROR(CheckKeys(edit, {"op", "index", "before"}));
    }
    ASSIGN_OR_RETURN(const int index,
                     Integer(edit, "index", std::numeric_limits<int>::max()));
    ASSIGN_OR_RETURN(const auto expected,
                     ParseObject(edit["before"], catalog_provider));
    if (index >= static_cast<int>(original_objects.size()) ||
        Key(original_objects[index]) != Key(expected)) {
      return absl::FailedPreconditionError(
          "Object-plan index/before preimage differs");
    }
    if (indexed.contains(index)) {
      return absl::InvalidArgumentError(
          "Object-plan edits repeat an original stream index");
    }
    if (op == "replace") {
      ASSIGN_OR_RETURN(auto object,
                       ParseObject(edit["object"], catalog_provider));
      RETURN_IF_ERROR(check_floor(edit, object));
      indexed.emplace(index, std::move(object));
    } else {
      indexed.emplace(index, std::nullopt);
    }
  }
  for (const auto& [index, object] : indexed) {
    if (object.has_value()) {
      RETURN_IF_ERROR(room->UpdateObject(index, *object));
    } else {
      RETURN_IF_ERROR(room->RemoveObject(index));
    }
  }
  for (const auto& object : appended) {
    RETURN_IF_ERROR(room->AddObject(object));
  }
  const auto expected_lists = Lists(*room);

  std::unique_ptr<zelda3::Room> reopened;
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  std::optional<std::vector<uint8_t>> encoded_object_stream;
  if (compiled_read_only) {
    std::vector<uint8_t> encoded_stream;
    const auto encoded_objects = room->EncodeObjects();
    encoded_stream.reserve(2 + encoded_objects.size());
    encoded_stream.push_back(stream.encoded_stream[0]);
    encoded_stream.push_back(stream.encoded_stream[1]);
    encoded_stream.insert(encoded_stream.end(), encoded_objects.begin(),
                          encoded_objects.end());
    ASSIGN_OR_RETURN(const auto extent, zelda3::InspectDungeonObjectBytes(
                                            encoded_stream, expanded_records));
    if (extent.size != encoded_stream.size()) {
      return absl::FailedPreconditionError(
          "Object preview encoded stream has trailing bytes");
    }
    room.reset();
    reopened = std::make_unique<zelda3::Room>(
        zelda3::LoadRoomHeaderFromRom(scratch.get(), room_id));
    reopened->SetExpandedEntityCatalog(active_catalog);
    reopened->LoadObjectsFromEncodedStream(encoded_stream);
    if (Lists(*reopened) != expected_lists ||
        Doors(*reopened) != original_doors ||
        reopened->door_marker() != original_marker ||
        encoded_stream[0] != stream.encoded_stream[0] ||
        encoded_stream[1] != stream.encoded_stream[1]) {
      return absl::FailedPreconditionError(
          "Object preview does not preserve object/header/door readback");
    }
    encoded_object_stream = std::move(encoded_stream);
  } else {
    std::optional<zelda3::DungeonStreamLayout> layout;
    if (manifest != nullptr) {
      if (const auto* declared = manifest->GetDungeonStreamLayout(
              core::DungeonStreamType::kObjects)) {
        if (declared->strategy != core::DungeonWriteStrategy::kCopyOnWrite) {
          return absl::FailedPreconditionError(
              "Object preview requires copy_on_write stream planning");
        }
        ASSIGN_OR_RETURN(layout,
                         core::ToDungeonStreamAllocatorLayout(
                             core::DungeonStreamType::kObjects, *declared));
      }
    }
    auto candidate = source.vector();
    ASSIGN_OR_RETURN(
        ranges, room->StageObjectSave(layout ? &*layout : nullptr, candidate));
    if (manifest != nullptr &&
        !manifest->AnalyzePcWriteRanges(ranges).empty()) {
      return absl::PermissionDeniedError(
          "Object preview conflicts with Hack Manifest");
    }
    room.reset();
    if (rom::IsNativeSpecialOverworldLayout(scratch->InspectLyraLayout())) {
      RETURN_IF_ERROR(scratch->CommitNativeNonOverworldImage(
          source.vector(), std::move(candidate), ranges));
    } else {
      ASSIGN_OR_RETURN(scratch, DetachedRom(candidate));
    }
    reopened = std::make_unique<zelda3::Room>(
        zelda3::LoadRoomFromRom(scratch.get(), room_id, active_catalog));
    reopened->LoadObjects();
    ASSIGN_OR_RETURN(
        const auto saved,
        zelda3::ReadDungeonObjectStream(*scratch, room_id, expanded_records));
    if (Lists(*reopened) != expected_lists ||
        Doors(*reopened) != original_doors ||
        reopened->door_marker() != original_marker ||
        saved.encoded_stream[0] != stream.encoded_stream[0] ||
        saved.encoded_stream[1] != stream.encoded_stream[1]) {
      return absl::FailedPreconditionError(
          "Object preview does not preserve object/header/door readback");
    }
  }
  DungeonRenderObjectPreview result;
  const auto& saved_objects = reopened->GetTileObjects();
  ASSIGN_OR_RETURN(const auto erasures, zelda3::FindNewPitMaskFloorErasures(
                                            original_objects, saved_objects));
  for (const auto& erasure : erasures) {
    const auto& mask = saved_objects[erasure.mask_index];
    const auto& floor = saved_objects[erasure.floor_index];
    result.pit_mask_warnings.push_back(
        {erasure.mask_index, erasure.floor_index, mask.id_, mask.x(), mask.y(),
         mask.size(), mask.GetLayerValue(), floor.id_, floor.x(), floor.y(),
         floor.size(), erasure.overlap.x, erasure.overlap.y,
         erasure.overlap.width, erasure.overlap.height});
  }
  if (compiled_read_only) {
    result.encoded_object_stream = std::move(encoded_object_stream);
  } else {
    result.rom = std::move(scratch);
  }
  result.source_stream_sha256 = stream_hash;
  result.write_ranges = ranges;
  result.objects_before = static_cast<int>(original_objects.size());
  result.objects_after = static_cast<int>(reopened->GetTileObjects().size());
  result.edit_count = static_cast<int>(plan["edits"].size());
  return result;
}

}  // namespace

absl::StatusOr<DungeonRenderObjectPreview> StageDungeonRenderObjectPlan(
    const Rom& source, int room_id, const Json& plan,
    const core::HackManifest* manifest) {
  return StageDungeonRenderObjectPlanImpl(source, room_id, plan, manifest,
                                          /*allow_compiled_preview=*/false);
}

absl::StatusOr<DungeonRenderObjectPreview> PreviewDungeonRenderObjectPlan(
    const Rom& source, int room_id, const Json& plan,
    const core::HackManifest* manifest) {
  return StageDungeonRenderObjectPlanImpl(source, room_id, plan, manifest,
                                          /*allow_compiled_preview=*/true);
}

absl::StatusOr<DungeonRenderObjectPreview> StageDungeonObjectStreamPlan(
    int room_id, const Json& plan,
    const DungeonObjectStreamPlanOptions& options) {
  const bool has_rom =
      options.source_rom != nullptr && options.source_rom->is_loaded();
  const int room_count =
      has_rom ? zelda3::ResolveRoomCount(options.source_rom->vector())
              : zelda3::kMaxExpandedDungeonRooms;
  if (room_id < 0 || room_id >= room_count) {
    return absl::InvalidArgumentError(
        "Object stream plan requires a valid room id");
  }
  RETURN_IF_ERROR(CheckKeys(plan, {"version", "room", "edits"},
                            {"rom_sha256", "object_stream_sha256"}));
  ASSIGN_OR_RETURN(const int version, Integer(plan, "version", 1));
  ASSIGN_OR_RETURN(const int plan_room, Integer(plan, "room", room_count - 1));
  if (version != 1 || plan_room != room_id) {
    return absl::FailedPreconditionError(
        "Object-plan version or room does not match invocation");
  }
  if (plan.contains("rom_sha256")) {
    if (!has_rom) {
      return absl::FailedPreconditionError(
          "Object-plan specifies 'rom_sha256' but no ROM is loaded");
    }
    if (!plan["rom_sha256"].is_string() ||
        plan["rom_sha256"].get<std::string>() !=
            HashBytes(options.source_rom->vector())) {
      return absl::FailedPreconditionError(
          "Object-plan ROM SHA-256 preimage differs");
    }
  }
  if (!plan["edits"].is_array() || plan["edits"].size() > 4096) {
    return absl::InvalidArgumentError(
        "Object-plan edits must be an array of at most 4096 entries");
  }

  std::vector<uint8_t> initial_stream;
  if (options.encoded_stream.has_value()) {
    if (options.encoded_stream->empty()) {
      return absl::InvalidArgumentError(
          "Object stream is empty (0 bytes); refusing empty bin without ROM "
          "fallback");
    }
    initial_stream = *options.encoded_stream;
  } else if (has_rom) {
    ASSIGN_OR_RETURN(const auto record, zelda3::ReadDungeonObjectStream(
                                            *options.source_rom, room_id));
    initial_stream = record.encoded_stream;
  } else {
    return absl::InvalidArgumentError(
        "Object stream plan requires encoded stream bytes or a loaded ROM");
  }
  if (initial_stream.size() < 2) {
    return absl::InvalidArgumentError(
        "Object stream must contain at least a 2-byte room header");
  }

  const auto* active_catalog = zelda3::ExpandedEntityCatalog::ActiveCatalog();
  const bool expanded_records =
      !has_rom ||
      zelda3::RomHasExpandedObjectTable(options.source_rom->vector()) ||
      (active_catalog != nullptr && !active_catalog->objects().empty()) ||
      options.allow_uncompiled_catalog;
  ASSIGN_OR_RETURN(
      const auto initial_extent,
      zelda3::InspectDungeonObjectBytes(initial_stream, expanded_records));
  if (initial_extent.size != initial_stream.size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Object stream has trailing bytes (decoded %zu of %zu bytes)",
        initial_extent.size, initial_stream.size()));
  }

  const std::string stream_hash = HashBytes(initial_stream);
  if (options.require_object_stream_sha256) {
    if (!plan.contains("object_stream_sha256") ||
        !plan["object_stream_sha256"].is_string() ||
        plan["object_stream_sha256"].get<std::string>().empty()) {
      return absl::FailedPreconditionError(
          "Object-plan requires 'object_stream_sha256' matching the target "
          "object stream");
    }
  }
  if (plan.contains("object_stream_sha256") &&
      (!plan["object_stream_sha256"].is_string() ||
       plan["object_stream_sha256"].get<std::string>() != stream_hash)) {
    return absl::FailedPreconditionError(
        "Object-plan stream SHA-256 preimage differs");
  }

  std::optional<zelda3::ExpandedEntityCatalog> rom_catalog;
  const CatalogProvider catalog_provider =
      [&]() -> absl::StatusOr<const zelda3::ExpandedEntityCatalog*> {
    if (const auto* active = zelda3::ExpandedEntityCatalog::ActiveCatalog()) {
      return active;
    }
    if (!has_rom) {
      return absl::FailedPreconditionError(
          "Expanded $F7 object plan entries require --objects-json, "
          "--project-context, or a loaded ROM");
    }
    if (!rom_catalog.has_value()) {
      zelda3::ExpandedEntityCatalog loaded;
      RETURN_IF_ERROR(
          loaded.LoadFromRom(*options.source_rom, options.manifest));
      rom_catalog = std::move(loaded);
    }
    return &*rom_catalog;
  };
  const bool require_compiled_in_rom = !options.allow_uncompiled_catalog;

  std::unique_ptr<Rom> scratch;
  std::unique_ptr<zelda3::Room> room;
  if (has_rom) {
    ASSIGN_OR_RETURN(scratch, DetachedRom(options.source_rom->vector()));
    room = std::make_unique<zelda3::Room>(
        zelda3::LoadRoomHeaderFromRom(scratch.get(), room_id));
  } else {
    room = std::make_unique<zelda3::Room>(room_id, nullptr);
  }
  room->SetExpandedEntityCatalog(active_catalog);
  room->LoadObjectsFromEncodedStream(initial_stream);

  const auto original_objects = room->GetTileObjects();
  const auto original_doors = Doors(*room);
  const bool original_marker = room->door_marker();
  std::map<int, std::optional<zelda3::RoomObject>, std::greater<int>> indexed;
  std::vector<zelda3::RoomObject> appended;
  auto check_floor = [&](const Json& edit,
                         const zelda3::RoomObject& object) -> absl::Status {
    if (edit.contains("layout_intent")) {
      const auto& reason = edit["layout_intent"];
      if (!reason.is_string() ||
          reason.get_ref<const std::string&>().find_first_not_of(" \t\r\n") ==
              std::string::npos) {
        return absl::InvalidArgumentError(
            "layout_intent needs a written reason");
      }
      return absl::OkStatus();
    }
    if (has_rom) {
      return zelda3::CheckFloorLayout(*scratch, room_id, room->layout_id(),
                                      object);
    }
    return absl::OkStatus();
  };

  for (const auto& edit : plan["edits"]) {
    if (!edit.is_object() || !edit.contains("op") || !edit["op"].is_string()) {
      return absl::InvalidArgumentError("Object edit requires a string 'op'");
    }
    const std::string op = edit["op"].get<std::string>();
    if (op == "append") {
      RETURN_IF_ERROR(CheckKeys(edit, {"op", "object"}, {"layout_intent"}));
      ASSIGN_OR_RETURN(auto object,
                       ParseObject(edit["object"], catalog_provider,
                                   require_compiled_in_rom));
      RETURN_IF_ERROR(check_floor(edit, object));
      appended.push_back(std::move(object));
      continue;
    }
    if (op != "replace" && op != "remove") {
      return absl::InvalidArgumentError(
          "Object-plan op must be append, replace or remove");
    }
    if (op == "replace") {
      RETURN_IF_ERROR(CheckKeys(edit, {"op", "index", "before", "object"},
                                {"layout_intent"}));
    } else {
      RETURN_IF_ERROR(CheckKeys(edit, {"op", "index", "before"}));
    }
    ASSIGN_OR_RETURN(const int index,
                     Integer(edit, "index", std::numeric_limits<int>::max()));
    ASSIGN_OR_RETURN(
        const auto expected,
        ParseObject(edit["before"], catalog_provider, require_compiled_in_rom));
    if (index >= static_cast<int>(original_objects.size()) ||
        Key(original_objects[index]) != Key(expected)) {
      return absl::FailedPreconditionError(
          "Object-plan index/before preimage differs");
    }
    if (indexed.contains(index)) {
      return absl::InvalidArgumentError(
          "Object-plan edits repeat an original stream index");
    }
    if (op == "replace") {
      ASSIGN_OR_RETURN(auto object,
                       ParseObject(edit["object"], catalog_provider,
                                   require_compiled_in_rom));
      RETURN_IF_ERROR(check_floor(edit, object));
      indexed.emplace(index, std::move(object));
    } else {
      indexed.emplace(index, std::nullopt);
    }
  }
  for (const auto& [index, object] : indexed) {
    if (object.has_value()) {
      RETURN_IF_ERROR(room->UpdateObject(index, *object));
    } else {
      RETURN_IF_ERROR(room->RemoveObject(index));
    }
  }
  for (const auto& object : appended) {
    RETURN_IF_ERROR(room->AddObject(object));
  }
  const auto expected_lists = Lists(*room);

  std::vector<uint8_t> encoded_stream;
  const auto encoded_objects = room->EncodeObjects();
  encoded_stream.reserve(2 + encoded_objects.size());
  encoded_stream.push_back(initial_stream[0]);
  encoded_stream.push_back(initial_stream[1]);
  encoded_stream.insert(encoded_stream.end(), encoded_objects.begin(),
                        encoded_objects.end());
  ASSIGN_OR_RETURN(
      const auto encoded_extent,
      zelda3::InspectDungeonObjectBytes(encoded_stream, expanded_records));
  if (encoded_extent.size != encoded_stream.size()) {
    return absl::FailedPreconditionError(
        "Object stream plan encoded stream has trailing bytes");
  }
  room.reset();

  std::unique_ptr<zelda3::Room> reopened;
  if (has_rom) {
    reopened = std::make_unique<zelda3::Room>(
        zelda3::LoadRoomHeaderFromRom(scratch.get(), room_id));
  } else {
    reopened = std::make_unique<zelda3::Room>(room_id, nullptr);
  }
  reopened->SetExpandedEntityCatalog(active_catalog);
  reopened->LoadObjectsFromEncodedStream(encoded_stream);
  if (Lists(*reopened) != expected_lists ||
      Doors(*reopened) != original_doors ||
      reopened->door_marker() != original_marker ||
      encoded_stream[0] != initial_stream[0] ||
      encoded_stream[1] != initial_stream[1]) {
    return absl::FailedPreconditionError(
        "Object stream plan does not preserve object/header/door readback");
  }

  DungeonRenderObjectPreview result;
  const auto& saved_objects = reopened->GetTileObjects();
  ASSIGN_OR_RETURN(const auto erasures, zelda3::FindNewPitMaskFloorErasures(
                                            original_objects, saved_objects));
  for (const auto& erasure : erasures) {
    const auto& mask = saved_objects[erasure.mask_index];
    const auto& floor = saved_objects[erasure.floor_index];
    result.pit_mask_warnings.push_back(
        {erasure.mask_index, erasure.floor_index, mask.id_, mask.x(), mask.y(),
         mask.size(), mask.GetLayerValue(), floor.id_, floor.x(), floor.y(),
         floor.size(), erasure.overlap.x, erasure.overlap.y,
         erasure.overlap.width, erasure.overlap.height});
  }
  result.encoded_object_stream = std::move(encoded_stream);
  result.source_stream_sha256 = stream_hash;
  result.objects_before = static_cast<int>(original_objects.size());
  result.objects_after = static_cast<int>(reopened->GetTileObjects().size());
  result.edit_count = static_cast<int>(plan["edits"].size());
  return result;
}

void AddPitMaskWarnings(
    const std::vector<DungeonObjectPlanPitMaskWarning>& warnings,
    resources::OutputFormatter& formatter) {
  formatter.AddField("pit_mask_warning_count",
                     static_cast<int>(warnings.size()));
  if (warnings.empty()) {
    return;
  }
  formatter.BeginArray("pit_mask_warnings");
  for (const auto& warning : warnings) {
    formatter.BeginObject();
    formatter.AddField(
        "message",
        absl::StrFormat(
            "Pit mask $%03X at (%d,%d) index %d erases floor $%03X at (%d,%d) "
            "index %d over Tile8 (%d,%d) %dx%d; move the mask ahead of the "
            "floor in list %d to keep that floor",
            warning.mask_id, warning.mask_x, warning.mask_y, warning.mask_index,
            warning.floor_id, warning.floor_x, warning.floor_y,
            warning.floor_index, warning.x, warning.y, warning.width,
            warning.height, warning.list));
    formatter.AddField("mask_index", warning.mask_index);
    formatter.AddHexField("mask_id", warning.mask_id, 3);
    formatter.AddField("mask_x", warning.mask_x);
    formatter.AddField("mask_y", warning.mask_y);
    formatter.AddField("mask_size", warning.mask_size);
    formatter.AddField("list", warning.list);
    formatter.AddField("floor_index", warning.floor_index);
    formatter.AddHexField("floor_id", warning.floor_id, 3);
    formatter.AddField("floor_x", warning.floor_x);
    formatter.AddField("floor_y", warning.floor_y);
    formatter.AddField("floor_size", warning.floor_size);
    formatter.AddField("x", warning.x);
    formatter.AddField("y", warning.y);
    formatter.AddField("width", warning.width);
    formatter.AddField("height", warning.height);
    formatter.EndObject();
  }
  formatter.EndArray();
}

}  // namespace yaze::cli::handlers
